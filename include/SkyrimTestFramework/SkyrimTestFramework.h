// SPDX-License-Identifier: MIT
#pragma once

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

// Catch2's test cases run on a thread of their own, the test thread, so that they can wait. They touch the game only in OnMain steps, which the
// game's main thread runs, and make Catch2's assertions on the test thread.
namespace SkyrimTestFramework
{
	using Clock = std::chrono::steady_clock;
	using namespace std::chrono_literals;

	// What the framework's steps throw when the game doesn't do what they wait for.
	struct Failure : std::runtime_error
	{
		using std::runtime_error::runtime_error;
	};

	// For SKSE's messaging interface. When the plugins have loaded, a run begins if the SKSE log folder holds the plugin's request.
	void OnMessage(SKSE::MessagingInterface::Message* a_message);

	// The SKSE log folder, which also holds the request, the results and the plugins' logs.
	const std::filesystem::path& LogDirectory();
	std::string ReadLog(std::string_view a_file);

	namespace detail
	{
		void ThrowIfStopped();
	}

	template <class F>
	auto OnMain(F a_function) -> decltype(a_function())
	{
		detail::ThrowIfStopped();
		using Result = decltype(a_function());
		auto task = std::make_shared<std::packaged_task<Result()>>(std::move(a_function));
		auto future = task->get_future();
		SKSE::GetTaskInterface()->AddTask([task] { (*task)(); });
		if (future.wait_for(3min) != std::future_status::ready) {
			throw Failure("the game's main thread didn't run a step within 3 minutes");
		}
		return future.get();
	}

	template <class F>
	bool WaitFor(F a_condition, Clock::duration a_timeout)
	{
		const auto end = Clock::now() + a_timeout;
		while (!a_condition()) {
			if (Clock::now() >= end) {
				return false;
			}
			std::this_thread::sleep_for(250ms);
		}
		return true;
	}

	template <class F>
	bool WaitOnMain(F a_condition, Clock::duration a_timeout)
	{
		return WaitFor([&] { return OnMain(a_condition); }, a_timeout);
	}

	// ---- On the main thread ----

	RE::PlayerCharacter* Player();
	void Console(const std::string& a_command, RE::TESObjectREFR* a_target = nullptr);
	bool IsPluginLoaded(std::string_view a_file);

	// Papyrus runs these calls at the VM's next update.
	template <class... Args>
	void CallPapyrus(RE::TESForm* a_form, const char* a_class, const char* a_function, Args... a_args)
	{
		auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || !a_form) {
			throw Failure(std::format("can't call {}.{}", a_class, a_function));
		}
		auto* policy = vm->GetObjectHandlePolicy();
		const auto handle = policy->GetHandleForObject(static_cast<RE::VMTypeID>(a_form->GetFormType()), a_form);
		RE::BSTSmartPointer<RE::BSScript::Object> object;
		if (handle != policy->EmptyHandle() && !vm->FindBoundObject(handle, a_class, object) && vm->CreateObject(a_class, object) && object) {
			vm->GetObjectBindPolicy()->BindObject(object, handle);
		}
		if (!object) {
			throw Failure(std::format("no {} object for {:X}", a_class, a_form->GetFormID()));
		}
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> result;
		vm->DispatchMethodCall(object, a_function, RE::MakeFunctionArguments(std::move(a_args)...), result);
	}

	template <class... Args>
	void CallPapyrusGlobal(const char* a_class, const char* a_function, Args... a_args)
	{
		auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> result;
		if (!vm || !vm->DispatchStaticCall(a_class, a_function, RE::MakeFunctionArguments(std::move(a_args)...), result)) {
			throw Failure(std::format("can't call {}.{}", a_class, a_function));
		}
	}

	// ---- On the test thread ----

	// Closes the message boxes that mods open at any time, which pause the game and block saving. Each test begins with it.
	void WaitUntilPlaying(Clock::duration a_timeout);
	// Saves the test save and loads it: what the test does next begins from the save.
	void SaveAndLoad();
	void GodMode();
}
