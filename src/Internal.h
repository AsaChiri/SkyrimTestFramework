// SPDX-License-Identifier: MIT
#pragma once

namespace SkyrimTestFramework::detail
{
	// The file name of the plugin's DLL, which names its request, its results and its test save.
	const std::string& PluginName();

	// Ends the run before its tests have: OnMain refuses from then on, the results say why, and the game quits if the request asks.
	void Stop(const std::string& a_why);

	// ---- The game ----

	// Until the results are final, closes each message box as it opens, as the player would: mods open them at any time, and they pause the game.
	void CloseMessageBoxes();
	// On the main thread, once the game's data has loaded: the records of HUDMark and SaidMark begin.
	void StartRecording();
	void NewGameFromMainMenu(const std::string& a_cell);
	void LoadGame(const std::string& a_saveWithoutExtension);
	// Marks where the player is once the game has started, for ReturnToStart.
	void MarkStart();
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
