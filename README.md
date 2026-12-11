# Skyrim Test Framework

Runs [Catch2](https://github.com/catchorg/Catch2) test cases inside Skyrim from an SKSE plugin built on CommonLibSSE-NG, and writes their results
to a file. `launcher/Invoke-SkyrimTests.ps1` starts such a run through Mod Organizer 2 and prints the results; it stops a game that commits more memory
than `-MemoryLimitGB` (24 GB).

## Setting up

- Add this repository to the plugin's, for example as a git submodule, and in CMake, after CommonLibSSE-NG:
  `add_subdirectory(<this folder>)` and `target_link_libraries(<plugin> PRIVATE SkyrimTestFramework)`.
- Catch2 3 and nlohmann-json, with Catch2 built with `CATCH_CONFIG_NO_WINDOWS_SEH`, which the framework requires: in a vcpkg triplet,
  `if(PORT STREQUAL "catch2") list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS -DCATCH_CONFIG_NO_WINDOWS_SEH=ON) endif()`.
- The plugin registers `SkyrimTestFramework::OnMessage` with SKSE's messaging interface.

## Tests

A test is a `TEST_CASE` in any source file of the plugin, with `SkyrimTestFramework/SkyrimTestFramework.h`. Tags select tests; a tag that begins with a dot, such as
`[.]`, disables a test: it runs only when a test spec names it or one of its tags. `SKIP()` skips a test while it runs.

A test runs on the test thread and touches the game only in `OnMain` steps, which return what they compute; Catch2's assertions belong on the test
thread. Each test begins with the game playing, as the test before left it, so it sets up what it needs itself. `SaveAndLoad()` saves and loads the
test save in the middle of a test. `ReturnToStart()` brings the player back to where the run began, facing as they did then.

The header also has the steps that tests share: Papyrus calls that wait for what they return, references placed in front of the player and taken
out, the player's gold, items, statistics and quest stages, and a conversation driven as the player would. From the game's start on, the framework
records the notifications that reach the HUD and the lines NPCs begin to say; a test reads those after a mark it takes.

## A run

A run begins when the game starts and the SKSE log folder holds `<plugin>.request.json`, named after the plugin's DLL; the plugin deletes the
request. It starts a new game from the main menu, or loads the request's save, turns saving off, runs the selected tests, writes
`<plugin>.results.json` there and quits the game. From the main menu on, it closes each message box as it opens, as the player would, and answers
one that doesn't close with its last button, which declines, as "No" does: mods open them at any time, and they pause the game. While it loads a
save, it answers with the first button, which goes on, as when the game asks whether to load a save with mods. Until the run
ends, it keeps the display on and the computer awake, as the game draws a frame only every few seconds while the display is off, and turns
`bAlwaysActive` on, as the game otherwise stops while another window is active. The request's
fields, all optional:

| Field | |
| --- | --- |
| `tests` | Catch2's test specs, as on its command line. None: every test that isn't disabled |
| `save` | a save to start from; without it, a new game in `cell` |
| `cell` | where the new game starts; `QASmoke` |
| `quit` | whether the game quits after the run; `true` |
| `minutes` | how long the run may take before the plugin stops it; 30 |

The results list every test with its status (`passed`, `failed`, `skipped`; `pending` or `running` in a run that stopped; `not selected`,
`disabled`) and the checks it made. The file is written again as each test starts and ends; `finished` is true in the last, and `stopped` says why
a run ended early.

## License

MIT ([LICENSE](LICENSE)).
