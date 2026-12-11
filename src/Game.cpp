// SPDX-License-Identifier: MIT
#include "Internal.h"

namespace SkyrimTestFramework
{
	namespace
	{
		std::atomic<std::uint32_t> gamesLoaded = 0;
		std::atomic_bool lastLoadSucceeded = false;
		// Whether a save the framework loads is loading: the game may ask first whether to go on, as about mods and achievements.
		std::atomic_bool loadingSave = false;
		// A marker where the player was once the game had started, facing as they did. The game keeps it in its saves, the test save too.
		std::atomic<RE::FormID> startMarker = 0;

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

		// The labels of the open box's buttons, in order; a label the movie doesn't hold is empty.
		std::vector<std::string> ButtonLabels()
		{
			const auto menu = RE::UI::GetSingleton()->GetMenu(RE::MessageBoxMenu::MENU_NAME);
			RE::GFxValue buttons;
			if (!menu || !menu->uiMovie || !menu->uiMovie->GetVariable(&buttons, "_root.MessageMenu.MessageButtons") || !buttons.IsArray()) {
				return {};
			}
			std::vector<std::string> labels;
			for (std::uint32_t i = 0; i < buttons.GetArraySize(); ++i) {
				RE::GFxValue button, field, label;
				const bool found = buttons.GetElement(i, &button) && button.IsObject() && button.GetMember("ButtonText", &field) && field.IsObject() &&
								   field.GetMember("text", &label) && label.IsString();
				labels.emplace_back(found ? label.GetString() : "");
			}
			return labels;
		}

		// As a click on it does: the box's movie calls the menu's buttonPress with the button's index.
		bool PressButton(std::uint32_t a_index)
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
			const RE::GFxValue index(static_cast<double>(a_index));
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
		const bool playing = WaitOnMain(
			[] {
				auto* ui = RE::UI::GetSingleton();
				const auto* player = Player();
				return !ui->GameIsPaused() && !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) && player && player->Is3DLoaded();
			},
			a_timeout);
		if (!playing) {
			throw Failure(std::format("the game didn't start playing ({})", OnMain([] { return GameState(); })));
		}
	}

	void SaveAndLoad()
	{
		DeleteTestSave();
		logger::info("saving into {}", TestSaveFile("ess").string());
		WaitUntilPlaying(1min);  // the game doesn't save while a menu pauses it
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

	void ReturnToStart()
	{
		WaitUntilPlaying(1min);
		const auto marker = startMarker.load();
		const bool found = OnMain([marker] {
			auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(marker);
			if (ref) {
				Player()->MoveTo(ref);
			}
			return ref != nullptr;
		});
		if (!found) {
			throw Failure(std::format("the start of the run, marked by {:X}, is gone", marker));
		}
		const bool back = WaitOnMain(
			[marker] {
				const auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(marker);
				const auto* player = Player();
				auto* ui = RE::UI::GetSingleton();
				return ref && player->Is3DLoaded() && !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) && player->GetParentCell() == ref->GetParentCell() &&
					   player->GetPosition().GetDistance(ref->GetPosition()) < 10.0f;
			},
			1min);
		if (!back) {
			throw Failure("the player didn't get back to the start of the run");
		}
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
		void CloseMessageBoxes()
		{
			std::thread([] {
				while (!ResultsFinal()) {
					SKSE::GetTaskInterface()->AddTask([] {
						// The texts of the boxes hidden, on the main thread: a box that hiding didn't close waits for an answer. Its last button declines,
						// as "No" does in the game's boxes; while the framework loads a save, its first goes on.
						static std::set<std::string> hidden;
						if (!RE::UI::GetSingleton()->IsMenuOpen(RE::MessageBoxMenu::MENU_NAME)) {
							return;
						}
						const auto text = MessageBoxText();
						if (loadingSave) {
							const auto labels = ButtonLabels();
							if (PressButton(0)) {
								logger::info("answered a message box with its first button, 0 '{}', loading a save: {}", labels.empty() ? "" : labels.front(), text);
							}
							return;
						}
						if (hidden.insert(text).second) {
							RE::UIMessageQueue::GetSingleton()->AddMessage(RE::MessageBoxMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
							logger::info("hid a message box: {}", text);
							return;
						}
						const auto labels = ButtonLabels();
						const auto last = labels.empty() ? 0 : static_cast<std::uint32_t>(labels.size() - 1);
						if (PressButton(last)) {
							logger::info("answered a message box with its last button, {} '{}': {}", last, labels.empty() ? "" : labels.back(), text);
						}
					});
					std::this_thread::sleep_for(250ms);
				}
			}).detach();
		}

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
			loadingSave = true;
			OnMain([a_saveWithoutExtension] {
				RE::BGSSaveLoadManager::GetSingleton()->Load(a_saveWithoutExtension.c_str(), false);  // false: no question about missing plugins
				return true;
			});
			const bool loaded = WaitFor([before] { return gamesLoaded > before; }, 5min);
			loadingSave = false;
			if (!loaded || !lastLoadSucceeded) {
				throw Failure(std::format("the save {} didn't load", a_saveWithoutExtension));
			}
			std::this_thread::sleep_for(5s);
			PlayingWithoutSaving(10min);
		}

		void MarkStart()
		{
			constexpr RE::FormID kXMarker = 0x3B;
			startMarker = OnMain([] {
				auto* player = Player();
				const auto marker = player->PlaceObjectAtMe(RE::TESForm::LookupByID<RE::TESBoundObject>(kXMarker), true);
				if (!marker) {
					return RE::FormID{ 0 };
				}
				marker->data.angle = player->data.angle;
				return marker->GetFormID();
			});
			if (!startMarker) {
				throw Failure("the start of the run couldn't be marked");
			}
		}

		void OnGameLoaded(bool a_loaded)
		{
			lastLoadSucceeded = a_loaded;
			++gamesLoaded;
		}
	}
}
