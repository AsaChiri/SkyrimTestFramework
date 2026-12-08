// SPDX-License-Identifier: MIT
#pragma once

namespace SkyrimTestFramework::detail
{
	// The file name of the plugin's DLL, which names its request, its results and its test save.
	const std::string& PluginName();

	// Ends the run before its tests have: OnMain refuses from then on, the results say why, and the game quits if the request asks.
	void Stop(const std::string& a_why);

	// ---- The game ----

	void NewGameFromMainMenu(const std::string& a_cell);
	void LoadGame(const std::string& a_saveWithoutExtension);
	void OnGameLoaded(bool a_loaded);

	// ---- The results file ----

	struct PlannedTest
	{
		std::string name;
		std::vector<std::string> tags;
		std::string source;
		bool selected;
		bool hidden;
	};

	void Plan(std::vector<PlannedTest> a_tests);
	// The last write; false if it was written already.
	bool WriteFinalResults(const std::string& a_stoppedBecause);
	bool ResultsFinal();
}
