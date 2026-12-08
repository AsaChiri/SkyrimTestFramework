// SPDX-License-Identifier: MIT
#include "Internal.h"

namespace SkyrimTestFramework
{
	namespace
	{
		std::atomic<std::uint32_t> gamesLoaded = 0;
		std::atomic_bool lastLoadSucceeded = false;

		void AllowSaving(bool a_allowed)
		{
			OnMain([a_allowed] {
				CallPapyrusGlobal("Game", "SetInChargen", !a_allowed, !a_allowed, false);  // abDisableSaving, abDisableWaiting, abShowControlsDisabledMessage
				return true;
			});
			const bool done = WaitOnMain(
				[a_allowed] {
					return Player()->GetGameStatsData().byCharGenFlag.all(RE::PlayerCharacter::ByCharGenFlag::kDisableSaving) != a_allowed;
				},
				10s);
			if (!done) {
				throw Failure(std::format("saving didn't turn {} (Game.SetInChargen)", a_allowed ? "on" : "off"));
			}
		}

		// A save the request names is the player's own, and a mod's script in it could save into their saves folder.
		void PlayingWithoutSaving(Clock::duration a_timeout)
		{
			WaitUntilPlaying(a_timeout);
			AllowSaving(false);
		}

		std::filesystem::path TestSaveFile(std::string_view a_extension)
		{
			const auto* folder = RE::GetINISetting("sLocalSavePath:General");
			const std::string relative = folder && folder->GetType() == RE::Setting::Type::kString ? folder->GetString() : "Saves\\";
			return LogDirectory().parent_path() / relative / std::format("{}.{}", detail::PluginName(), a_extension);
		}

		std::string MessageBoxText()
		{
			const auto menu = RE::UI::GetSingleton()->GetMenu(RE::MessageBoxMenu::MENU_NAME);
			if (!menu || !menu->uiMovie) {
				return "none";
			}
			RE::GFxValue text;
			if (menu->uiMovie->GetVariable(&text, "_root.MessageMenu.MessageText.text") && text.IsString()) {
				return std::format("'{}'", text.GetString());
			}
			RE::GFxValue root;
			std::string names;
			if (menu->uiMovie->GetVariable(&root, "_root")) {
				root.VisitMembers([&](const char* a_name, const RE::GFxValue&) { names += std::format(" {}", a_name); });
			}
			return std::format("(no _root.MessageMenu.MessageText; _root has{})", names);
		}

		// As a click on it does: the box's movie calls the menu's buttonPress with the button's index.
		bool PressFirstButton()
		{
			const auto menu = RE::UI::GetSingleton()->GetMenu(RE::MessageBoxMenu::MENU_NAME);
			if (!menu) {
				return false;
			}
			struct Find : RE::FxDelegateHandler::CallbackProcessor
			{
				RE::FxDelegateHandler::CallbackFn* buttonPress = nullptr;

				void Process(const RE::GString& a_methodName, RE::FxDelegateHandler::CallbackFn* a_method) override
				{
					if (std::string_view(a_methodName.c_str()) == "buttonPress") {
						buttonPress = a_method;
					}
				}
			} find;
			menu->Accept(&find);
			if (!find.buttonPress) {
				return false;
			}
			const RE::GFxValue index(0.0);
			find.buttonPress(RE::FxDelegateArgs(RE::GFxValue(), menu.get(), menu->uiMovie.get(), &index, 1));
			return true;
		}

		std::string GameState()
		{
			std::string menus;
			auto* ui = RE::UI::GetSingleton();
			for (const auto& [name, entry] : ui->menuMap) {
				if (ui->IsMenuOpen(name)) {
					menus += std::format("{}{}", menus.empty() ? "" : ", ", name.c_str());
				}
			}
			std::size_t fighting = 0;
			RE::ProcessLists::GetSingleton()->ForEachHighActor([&](RE::Actor* a_actor) {
				fighting += a_actor->IsInCombat() ? 1 : 0;
				return RE::BSContainer::ForEachResult::kContinue;
			});
			return std::format("menus open: {}; message box: {}; the player {} in combat, {} actors near are", menus.empty() ? "none" : menus,
				MessageBoxText(), Player()->IsInCombat() ? "is" : "isn't", fighting);
		}

		void DeleteTestSave()
		{
			std::error_code error;
			std::filesystem::remove(TestSaveFile("ess"), error);
			std::filesystem::remove(TestSaveFile("skse"), error);
		}

		// The game writes the file on a thread of its own.
		bool Written(const std::filesystem::path& a_file, Clock::duration a_timeout)
		{
			std::uintmax_t size = 0;
			auto changed = Clock::now();
			return WaitFor(
				[&] {
					std::error_code error;
					const auto now = std::filesystem::file_size(a_file, error);
					if (error || now != size) {
						size = error ? 0 : now;
						changed = Clock::now();
						return false;
					}
					return size > 0 && Clock::now() - changed > 3s;
				},
				a_timeout);
		}
	}

	RE::PlayerCharacter* Player() { return RE::PlayerCharacter::GetSingleton(); }

	void Console(const std::string& a_command, RE::TESObjectREFR* a_target)
	{
		const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
		auto* script = factory ? factory->Create() : nullptr;
		if (!script) {
			throw Failure("no console script for " + a_command);
		}
		script->SetCommand(a_command);
		script->CompileAndRun(a_target);
		delete script;
	}

	bool IsPluginLoaded(std::string_view a_file)
	{
		auto* handler = RE::TESDataHandler::GetSingleton();
		return handler && (handler->LookupLoadedModByName(a_file) || handler->LookupLoadedLightModByName(a_file));
	}

	void WaitUntilPlaying(Clock::duration a_timeout)
	{
		auto closed = std::make_shared<int>(0);
		auto answered = std::make_shared<int>(0);
		auto texts = std::make_shared<std::set<std::string>>();
		const bool playing = WaitOnMain(
			[closed, answered, texts] {
				auto* ui = RE::UI::GetSingleton();
				if (ui->IsMenuOpen(RE::MessageBoxMenu::MENU_NAME)) {
					// A box that hiding didn't close waits for an answer.
					if (!texts->insert(MessageBoxText()).second && PressFirstButton()) {
						++*answered;
					} else {
						RE::UIMessageQueue::GetSingleton()->AddMessage(RE::MessageBoxMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
						++*closed;
					}
					return false;
				}
				const auto* player = Player();
				return !ui->GameIsPaused() && !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) && player && player->Is3DLoaded();
			},
			a_timeout);
		if (*closed || *answered) {
			std::string shown;
			for (const auto& text : *texts) {
				shown += std::format("{}{}", shown.empty() ? "" : " | ", text);
			}
			logger::info("closed {} message boxes and answered {} with their first button: {}", *closed, *answered, shown);
		}
		if (!playing) {
			throw Failure(std::format("the game didn't start playing ({})", OnMain([] { return GameState(); })));
		}
	}

	void SaveAndLoad()
	{
		DeleteTestSave();
		logger::info("saving into {}", TestSaveFile("ess").string());
		WaitUntilPlaying(1min);  // the game doesn't save while a message box, which a mod can open at any time, is open
		AllowSaving(true);
		const auto state = OnMain([] {
			auto* saves = RE::BGSSaveLoadManager::GetSingleton();
			if (saves->currentCharacterID == 0) {  // a new game from the main menu skips character creation, which generates it
				saves->GenerateCharacterID();
			}
			Console(std::format("save {}", detail::PluginName()));
			return GameState();
		});
		const bool written = Written(TestSaveFile("ess"), 1min);
		AllowSaving(false);
		if (!written) {
			throw Failure(std::format("the game didn't write the save {} ({})", detail::PluginName(), state));
		}
		try {
			detail::LoadGame(detail::PluginName());
		} catch (...) {
			DeleteTestSave();
			throw;
		}
		DeleteTestSave();
	}

	void GodMode()
	{
		OnMain([] {
			if (!RE::PlayerCharacter::IsGodMode()) {
				Console("tgm");
			}
			return true;
		});
	}

	namespace detail
	{
		void NewGameFromMainMenu(const std::string& a_cell)
		{
			logger::info("a new game in {}", a_cell);
			OnMain([a_cell] { Console(std::format("coc {}", a_cell)); return true; });
			std::this_thread::sleep_for(5s);
			PlayingWithoutSaving(10min);
			const auto cell = OnMain([] {
				const auto* cell = Player()->GetParentCell();
				return std::string(cell ? cell->GetFormEditorID() : "");
			});
			if (_stricmp(cell.c_str(), a_cell.c_str()) != 0) {
				throw Failure(std::format("the player isn't in {}: '{}'", a_cell, cell));
			}
			std::this_thread::sleep_for(10s);  // the new game's scripts start
		}

		void LoadGame(const std::string& a_saveWithoutExtension)
		{
			logger::info("loading the save {}", a_saveWithoutExtension);
			const auto before = gamesLoaded.load();
			OnMain([a_saveWithoutExtension] {
				RE::BGSSaveLoadManager::GetSingleton()->Load(a_saveWithoutExtension.c_str(), false);  // false: no question about missing plugins
				return true;
			});
			if (!WaitFor([before] { return gamesLoaded > before; }, 5min) || !lastLoadSucceeded) {
				throw Failure(std::format("the save {} didn't load", a_saveWithoutExtension));
			}
			std::this_thread::sleep_for(5s);
			PlayingWithoutSaving(10min);
		}

		void OnGameLoaded(bool a_loaded)
		{
			lastLoadSucceeded = a_loaded;
			++gamesLoaded;
		}
	}
}
