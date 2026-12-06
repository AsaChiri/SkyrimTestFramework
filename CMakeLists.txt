# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)
project(GameTest LANGUAGES CXX)

if(NOT TARGET CommonLibSSE::CommonLibSSE)
	message(FATAL_ERROR "GameTest is added with add_subdirectory after CommonLibSSE-NG, whose CommonLibSSE::CommonLibSSE target it builds on.")
endif()
find_package(Catch2 3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

# Objects rather than a static library, so that the linker keeps the results reporter, which only Catch2's registry refers to.
add_library(GameTest OBJECT
	include/GameTest/GameTest.h
	src/Game.cpp
	src/Internal.h
	src/Results.cpp
	src/Runner.cpp
)
target_include_directories(GameTest PUBLIC include)
target_link_libraries(GameTest PUBLIC CommonLibSSE::CommonLibSSE Catch2::Catch2 PRIVATE nlohmann_json::nlohmann_json)
target_precompile_headers(GameTest PRIVATE src/PCH.h)
target_compile_options(GameTest PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
