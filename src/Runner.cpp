// SPDX-License-Identifier: MIT
#include "Internal.h"

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_spec.hpp>
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>
#include <catch2/internal/catch_startup_exception_registry.hpp>

#include <fstream>
#include <sstream>

#include <Windows.h>

#ifdef CATCH_CONFIG_WINDOWS_SEH
#	error "Build Catch2 with CATCH_CONFIG_NO_WINDOWS_SEH: its SEH handling replaces the process's exception filter while a test runs."
#endif

namespace SkyrimTestFramework
{
	namespace
	{
		using Json = nlohmann::json;

		constexpr auto kDefaultCell = "QASmoke";
		constexpr int kDefaultMinutes = 30;

		std::filesystem::path logDirectory;
		std::string pluginName;
		Json request = Json::object();
		std::atomic_bool dataLoaded = false;
		std::atomic_bool stopped = false;

		std::string ModuleName()
		{
			static const int anchor = 0;
			HMODULE module = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&anchor),
				&module);
			std::wstring path(MAX_PATH, L'\0');
			path.resize(GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
			return std::filesystem::path(path).stem().string();
		}

		const Json* RequestField(const char* a_field, bool (Json::*a_isType)() const noexcept, std::string_view a_type)
		{
			const auto it = request.find(a_field);
			if (it == request.end()) {
				return nullptr;
			}
			if (!((*it).*a_isType)()) {
				throw Failure(std::format("the request's \"{}\" isn't {}", a_field, a_type));
			}
			return &*it;
		}

		std::string RequestText(const char* a_field, std::string_view a_default)
		{
			const auto* text = RequestField(a_field, &Json::is_string, "a text");
			return text ? text->get<std::string>() : std::string(a_default);
		}

		// Catch2's test specs, as on its command line.
		std::vector<std::string> RequestedTests()
		{
			std::vector<std::string> specs;
			if (const auto* tests = RequestField("tests", &Json::is_array, "a list")) {
				for (const auto& spec : *tests) {
					if (!spec.is_string()) {
						throw Failure("the request's \"tests\" holds something other than a text");
					}
					specs.push_back(spec.get<std::string>());
				}
			}
			return specs;
		}

		int RequestedMinutes()
		{
			const auto* minutes = RequestField("minutes", &Json::is_number_integer, "a whole number");
			return minutes ? minutes->get<int>() : kDefaultMinutes;
		}

		std::string Join(const std::vector<std::string>& a_texts, std::string_view a_separator)
		{
			std::string joined;
			for (const auto& text : a_texts) {
				joined += std::format("{}{}", joined.empty() ? "" : a_separator, text);
			}
			return joined;
		}

		void ThrowStartupErrors()
		{
			std::vector<std::string> errors;
			for (const auto& exception : Catch::getRegistryHub().getStartupExceptionRegistry().getExceptions()) {
				try {
					std::rethrow_exception(exception);
				} catch (const std::exception& e) {
					errors.push_back(e.what());
				} catch (...) {
					errors.push_back("an exception of an unknown type");
				}
			}
			if (!errors.empty()) {
				throw Failure(std::format("Catch2 can't register the tests: {}", Join(errors, "; ")));
			}
		}

		// The tests that the request selects, as Catch2's run will (Catch::TestGroup), before the game starts.
		std::size_t Plan(Catch::Session& a_session)
		{
			auto& config = a_session.config();
			const auto& spec = config.testSpec();
			if (!spec.getInvalidSpecs().empty()) {
				throw Failure(std::format("Catch2 can't read the test specs {}", Join(spec.getInvalidSpecs(), ", ")));
			}
			const auto& all = Catch::getRegistryHub().getTestCaseRegistry().getAllTestsSorted(config);
			std::set<const Catch::TestCaseInfo*> selected;
			if (!spec.hasFilters()) {
				for (const auto& test : all) {
					if (!test.getTestCaseInfo().isHidden()) {
						selected.insert(&test.getTestCaseInfo());
					}
				}
			}
			for (const auto& match : spec.hasFilters() ? spec.matchesByFilter(all, config) : Catch::TestSpec::Matches{}) {
				if (match.tests.empty()) {
					std::vector<std::string> names;
					for (const auto& test : all) {
						names.push_back(test.getTestCaseInfo().name);
					}
					throw Failure(std::format("no test matches {} (the tests: {})", match.name, Join(names, ", ")));
				}
				for (const auto* test : match.tests) {
					selected.insert(&test->getTestCaseInfo());
				}
			}
			std::vector<detail::PlannedTest> planned;
			for (const auto& test : all) {
				const auto& info = test.getTestCaseInfo();
				std::vector<std::string> tags;
				for (const auto& tag : info.tags) {
					tags.emplace_back(tag.original);
				}
				planned.push_back({ .name = info.name,
					.tags = std::move(tags),
					.source = std::format("{}:{}", std::filesystem::path(info.lineInfo.file).filename().string(), info.lineInfo.line),
					.selected = selected.contains(&info),
					.hidden = info.isHidden() });
			}
			detail::Plan(std::move(planned));
			return selected.size();
		}

		void StartGame()
		{
			const auto save = RequestText("save", "");
			const auto cell = RequestText("cell", kDefaultCell);
			// SKSE's tasks, and so OnMain, run only from kDataLoaded on.
			if (!WaitFor([] { return dataLoaded.load(); }, 20min)) {
				throw Failure("the game's data didn't load");
			}
			OnMain([] {
				detail::StartRecording();
				return true;
			});
			if (!WaitOnMain([] { auto* ui = RE::UI::GetSingleton(); return ui && ui->IsMenuOpen(RE::MainMenu::MENU_NAME); }, 15min)) {
				throw Failure("the main menu didn't open");
			}
			detail::CloseMessageBoxes();
			std::this_thread::sleep_for(5s);
			if (!save.empty()) {
				detail::LoadGame(save);
			} else {
				detail::NewGameFromMainMenu(cell);
			}
			detail::MarkStart();
		}

		void Finish(const std::string& a_stoppedBecause)
		{
			if (!detail::WriteFinalResults(a_stoppedBecause)) {
				return;
			}
			const auto quit = request.find("quit");
			if (quit == request.end() || !quit->is_boolean() || quit->get<bool>()) {
				SKSE::GetTaskInterface()->AddTask([] { Console("qqq"); });
			}
		}

		void Run()
		{
			// The display stays on and the computer awake while this thread runs: with the display off, the game draws a frame every few
			// seconds, and its time nearly stops.
			SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
			// The game runs while its window isn't active: otherwise, once another window is activated, its main loop only waits.
			if (auto* alwaysActive = RE::GetINISetting("bAlwaysActive:General")) {
				alwaysActive->SetBool(true);
			} else {
				logger::warn("the game has no setting bAlwaysActive: it stops while its window isn't active");
			}
			try {
				Catch::Session session;
				ThrowStartupErrors();
				std::vector<std::string> arguments{ pluginName, "--reporter", "SkyrimTestFramework", "--order", "decl" };
				for (auto& spec : RequestedTests()) {
					arguments.push_back(std::move(spec));
				}
				std::vector<const char*> argv;
				for (const auto& argument : arguments) {
					argv.push_back(argument.c_str());
				}
				if (session.applyCommandLine(static_cast<int>(argv.size()), argv.data()) != 0) {
					throw Failure(std::format("Catch2 doesn't take the command line {}", Join(arguments, " ")));
				}
				if (Plan(session) == 0) {
					Finish("the request selects no test");
					return;
				}
				StartGame();
				session.run();
				Finish({});
			} catch (const std::exception& e) {
				Finish(e.what());
			}
		}

		void Watchdog(int a_minutes)
		{
			const auto end = Clock::now() + std::chrono::minutes(a_minutes);
			while (!detail::ResultsFinal() && Clock::now() < end) {
				std::this_thread::sleep_for(1s);
			}
			if (detail::WriteFinalResults(std::format("timed out after {} minutes", a_minutes))) {
				TerminateProcess(GetCurrentProcess(), 1);
			}
		}

		void Begin()
		{
			const auto directory = SKSE::log::log_directory();
			if (!directory) {
				return;
			}
			logDirectory = *directory;
			pluginName = ModuleName();
			const auto path = logDirectory / std::format("{}.request.json", pluginName);
			{
				std::ifstream file(path);
				if (!file) {
					logger::info("no {}: the tests don't run", path.filename().string());
					return;
				}
				request = Json::parse(file, nullptr, false);
			}
			// Taken, so that the next start of the game doesn't run the tests again.
			std::error_code error;
			std::filesystem::remove(path, error);
			if (!request.is_object()) {
				request = Json::object();
			}
			logger::info("tests requested: {}", request.dump());

			int minutes = kDefaultMinutes;
			try {
				minutes = RequestedMinutes();
			} catch (const std::exception& e) {
				detail::WriteFinalResults(e.what());
				return;
			}
			std::thread(Run).detach();
			std::thread(Watchdog, minutes).detach();
		}
	}

	namespace detail
	{
		const std::string& PluginName() { return pluginName; }

		void Stop(const std::string& a_why)
		{
			stopped = true;
			Finish(a_why);
		}

		void ThrowIfStopped()
		{
			if (stopped) {
				throw Failure("the run has stopped");
			}
		}
	}

	const std::filesystem::path& LogDirectory() { return logDirectory; }

	std::string ReadLog(std::string_view a_file)
	{
		std::ifstream file(logDirectory / a_file, std::ios::binary);
		std::stringstream text;
		text << file.rdbuf();
		return text.str();
	}

	void OnMessage(SKSE::MessagingInterface::Message* a_message)
	{
		if (!a_message) {
			return;
		}
		switch (a_message->type) {
		case SKSE::MessagingInterface::kPostLoad:
			Begin();
			break;
		case SKSE::MessagingInterface::kDataLoaded:
			dataLoaded = true;
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
			detail::OnGameLoaded(a_message->data != nullptr);  // SKSE passes whether the save loaded as the data pointer
			break;
		default:
			break;
		}
	}
}
