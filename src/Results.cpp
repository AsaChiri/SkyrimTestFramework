// SPDX-License-Identifier: MIT
#include "Internal.h"

#include <catch2/catch_test_case_info.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include <catch2/reporters/catch_reporter_streaming_base.hpp>

#include <fstream>

// The results file lists every test of the plugin with its status and its checks. It is written again as each test starts and ends, so that it
// shows how far a run got that crashed; the last has "finished".
namespace SkyrimTestFramework::detail
{
	namespace
	{
		using Json = nlohmann::ordered_json;

		struct Check
		{
			bool passed = false;
			std::string what;
			std::string value;
			std::string message;
			std::vector<std::string> context;
			std::string source;
		};

		struct Test
		{
			PlannedTest planned;
			std::string status;
			Clock::time_point started;
			double seconds = 0.0;
			bool failedOffThread = false;
			std::vector<Check> checks;
		};

		std::mutex lock;
		std::vector<Test> tests;  // under lock
		bool final = false;       // under lock
		std::atomic<std::thread::id> testThread;

		std::string Source(const Catch::SourceLineInfo& a_line)
		{
			return std::format("{}:{}", std::filesystem::path(a_line.file).filename().string(), a_line.line);
		}

		Test* Find(std::string_view a_name)  // under lock
		{
			const auto it = std::ranges::find_if(tests, [a_name](const Test& a_test) { return a_test.planned.name == a_name; });
			return it == tests.end() ? nullptr : &*it;
		}

		Json ToJson(const Check& a_check)
		{
			Json check{ { "passed", a_check.passed }, { "check", a_check.what } };
			if (!a_check.value.empty()) {
				check["value"] = a_check.value;
			}
			if (!a_check.message.empty()) {
				check["message"] = a_check.message;
			}
			if (!a_check.context.empty()) {
				check["context"] = a_check.context;
			}
			check["source"] = a_check.source;
			return check;
		}

		void Write(const std::string* a_stoppedBecause)  // under lock
		{
			if (final) {
				return;
			}
			final = a_stoppedBecause != nullptr;
			std::size_t passed = 0, failed = 0, skipped = 0, checksPassed = 0, checksFailed = 0;
			Json list = Json::array();
			for (const auto& test : tests) {
				passed += test.status == "passed" ? 1 : 0;
				failed += test.status == "failed" ? 1 : 0;
				skipped += test.status == "skipped" ? 1 : 0;
				Json checks = Json::array();
				for (const auto& check : test.checks) {
					(check.passed ? checksPassed : checksFailed) += 1;
					checks.push_back(ToJson(check));
				}
				list.push_back({ { "name", test.planned.name }, { "tags", test.planned.tags }, { "source", test.planned.source }, { "status", test.status },
					{ "seconds", test.seconds }, { "checks", std::move(checks) } });
			}
			const Json results{ { "finished", final }, { "stopped", a_stoppedBecause ? *a_stoppedBecause : "" }, { "passed", passed }, { "failed", failed },
				{ "skipped", skipped }, { "notRun", tests.size() - passed - failed - skipped }, { "checksPassed", checksPassed },
				{ "checksFailed", checksFailed }, { "tests", std::move(list) } };

			const auto path = LogDirectory() / std::format("{}.results.json", PluginName());
			auto temporary = path;
			temporary += ".tmp";
			{
				std::ofstream file(temporary, std::ios::trunc);
				file << results.dump(2);
			}
			// Windows doesn't replace the file while the launcher, which reads it every 2 s, has it open.
			std::error_code error;
			for (int tries = 0; tries < 50; ++tries) {
				std::filesystem::rename(temporary, path, error);
				if (!error) {
					break;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
			if (error) {
				logger::error("the results weren't written to {}: {}", path.string(), error.message());
			}
			if (final) {
				logger::info("results: {} tests passed, {} failed, {} skipped; {} checks passed, {} failed{}", passed, failed, skipped, checksPassed,
					checksFailed, a_stoppedBecause->empty() ? "" : std::format(" (stopped: {})", *a_stoppedBecause));
			}
		}

		// Catch2's events, on the test thread.
		class Reporter : public Catch::StreamingReporterBase
		{
		public:
			explicit Reporter(Catch::ReporterConfig&& a_config) :
				StreamingReporterBase(std::move(a_config))
			{
				m_preferences.shouldReportAllAssertions = true;
			}

			static std::string getDescription() { return "Writes the Skyrim Test Framework's results file."; }

			void testRunStarting(const Catch::TestRunInfo& a_info) override
			{
				StreamingReporterBase::testRunStarting(a_info);
				testThread = std::this_thread::get_id();
			}

			void testCaseStarting(const Catch::TestCaseInfo& a_test) override
			{
				StreamingReporterBase::testCaseStarting(a_test);
				logger::info("test {}", a_test.name);
				{
					const std::lock_guard guard(lock);
					if (auto* test = Find(a_test.name)) {
						test->status = "running";
						test->started = Clock::now();
					}
					Write(nullptr);
				}
				try {
					WaitUntilPlaying(1min);
				} catch (const std::exception& e) {
					Stop(std::format("before the test {}, the game doesn't play: {}", a_test.name, e.what()));
				}
			}

			void assertionStarting(const Catch::AssertionInfo& a_info) override
			{
				if (std::this_thread::get_id() == testThread.load()) {
					return;
				}
				const std::lock_guard guard(lock);
				if (auto* test = currentTestCaseInfo ? Find(currentTestCaseInfo->name) : nullptr) {
					test->failedOffThread = true;
					test->checks.push_back({ .what = std::format("{} on a thread other than the test thread", std::string(a_info.macroName)), .source = Source(a_info.lineInfo) });
				}
			}

			void assertionEnded(const Catch::AssertionStats& a_stats) override
			{
				const auto& result = a_stats.assertionResult;
				Check check{ .passed = result.isOk(), .source = Source(result.getSourceInfo()) };
				if (result.getResultType() == Catch::ResultWas::ThrewException && result.getTestMacroName().empty()) {
					check.what = "an exception the test didn't catch";
				} else if (result.hasExpression()) {
					check.what = result.getExpressionInMacro();
				} else {
					check.what = std::string(result.getTestMacroName());
				}
				if (result.hasExpandedExpression()) {
					check.value = result.getExpandedExpression();
				}
				check.message = std::string(result.getMessage());
				for (const auto& info : a_stats.infoMessages) {
					if (!info.message.empty()) {
						check.context.push_back(info.message);
					}
				}
				if (!check.passed) {
					logger::info("FAIL {} {}{}", check.source, check.what, check.message.empty() ? "" : ": " + check.message);
				}
				const std::lock_guard guard(lock);
				if (auto* test = currentTestCaseInfo ? Find(currentTestCaseInfo->name) : nullptr) {
					test->checks.push_back(std::move(check));
				}
			}

			void testCaseEnded(const Catch::TestCaseStats& a_stats) override
			{
				{
					const auto& counts = a_stats.totals.testCases;
					const std::lock_guard guard(lock);
					if (auto* test = Find(a_stats.testInfo->name)) {
						test->status = counts.failed > 0 || test->failedOffThread ? "failed" : counts.skipped > 0 ? "skipped"
																												  : "passed";
						test->seconds = std::chrono::duration<double>(Clock::now() - test->started).count();
						logger::info("{} {} in {:.0f} s", test->status, test->planned.name, test->seconds);
					}
					Write(nullptr);
				}
				StreamingReporterBase::testCaseEnded(a_stats);
			}
		};
	}

	void Plan(std::vector<PlannedTest> a_tests)
	{
		const std::lock_guard guard(lock);
		tests.clear();
		for (auto& planned : a_tests) {
			const auto status = planned.selected ? "pending" : planned.hidden ? "disabled"
																			  : "not selected";
			tests.push_back({ .planned = std::move(planned), .status = status });
		}
		Write(nullptr);
	}

	bool WriteFinalResults(const std::string& a_stoppedBecause)
	{
		const std::lock_guard guard(lock);
		if (final) {
			return false;
		}
		Write(&a_stoppedBecause);
		return true;
	}

	bool ResultsFinal()
	{
		const std::lock_guard guard(lock);
		return final;
	}
}

CATCH_REGISTER_REPORTER("SkyrimTestFramework", SkyrimTestFramework::detail::Reporter)
