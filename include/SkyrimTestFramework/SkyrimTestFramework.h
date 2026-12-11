// SPDX-License-Identifier: MIT
#pragma once

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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

	// How long a step waits for Papyrus: the scripts of a new game of a large load order keep the virtual machine busy for minutes.
	inline constexpr auto kScriptsCatchUp = 3min;

	namespace detail
	{
		void ThrowIfStopped();

		// Receives what a Papyrus call returns.
		class PapyrusResult final : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			void operator()(RE::BSScript::Variable a_result) override { value.set_value(std::move(a_result)); }
			bool CanSave() const override { return false; }
			void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

			std::promise<RE::BSScript::Variable> value;
		};

		// On the main thread: the form's script object of the class, bound to it now if it has none.
		RE::BSTSmartPointer<RE::BSScript::Object> ScriptObject(RE::TESForm* a_form, const char* a_class);
		// On the test thread: the value a call returns, within kScriptsCatchUp.
		RE::BSScript::Variable Returned(std::future<RE::BSScript::Variable> a_value, const char* a_class, const char* a_function);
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

	namespace detail
	{
		// On the test thread: what a Papyrus call returns, once the virtual machine has run it. a_dispatch makes the call on the main thread, with
		// the callback that gets the value.
		template <class F>
		RE::BSScript::Variable CallAndWait(const char* a_class, const char* a_function, F a_dispatch)
		{
			auto callback = RE::make_smart<PapyrusResult>();
			auto value = callback->value.get_future();
			OnMain([&] {
				RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> functor{ callback };
				if (!a_dispatch(functor)) {
					throw Failure(std::format("can't call {}.{}", a_class, a_function));
				}
				return true;
			});
			return Returned(std::move(value), a_class, a_function);
		}
	}

	// The player's conversation with an NPC, read in the game's dialogue menu.
	struct Conversation
	{
		bool open = false;
		RE::FormID speaker = 0;
		RE::FormID line = 0;             // the response the NPC says now, or said last
		RE::FormID chosen = 0;           // the topic the player chose last
		std::vector<RE::FormID> topics;  // those the player can choose now
	};

	// A line an NPC began to say: the speaker, the line's topic, and the editor ID of the topic's quest.
	struct Said
	{
		RE::FormID speaker = 0;
		RE::FormID topic = 0;
		std::string quest;
	};

	// ---- On any thread ----

	// A form of a plugin, by its ID in the plugin; a failure if the plugin has none.
	template <class T = RE::TESForm>
	T* PluginForm(RE::FormID a_localId, std::string_view a_plugin)
	{
		auto* handler = RE::TESDataHandler::GetSingleton();
		auto* found = handler ? handler->LookupForm(a_localId, a_plugin) : nullptr;
		auto* form = found ? found->As<T>() : nullptr;
		if (!form) {
			throw Failure(std::format("{} has no form {:X}", a_plugin, a_localId));
		}
		return form;
	}

	// From the game's start on, the framework records the notifications that reach the HUD, whatever shows them, and the lines NPCs begin to say.
	// A test marks where it begins to read them.
	std::size_t HudMark();
	std::vector<std::string> HudLinesSince(std::size_t a_mark);
	std::size_t SaidMark();
	std::vector<Said> SaidSince(std::size_t a_mark);

	// For a test's messages.
	std::string Text(const Conversation& a_conversation);
	std::string Text(const std::vector<Said>& a_lines);

	// ---- On the main thread ----

	RE::PlayerCharacter* Player();
	void Console(const std::string& a_command, RE::TESObjectREFR* a_target = nullptr);
	bool IsPluginLoaded(std::string_view a_file);
	// A game setting; a failure if the game has none.
	RE::Setting* GameSetting(const char* a_name);

	// Papyrus runs these calls at the virtual machine's next update.
	template <class... Args>
	void CallPapyrus(RE::TESForm* a_form, const char* a_class, const char* a_function, Args... a_args)
	{
		auto object = detail::ScriptObject(a_form, a_class);
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> result;
		RE::BSScript::Internal::VirtualMachine::GetSingleton()->DispatchMethodCall(object, a_function, RE::MakeFunctionArguments(std::move(a_args)...), result);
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

	// The object placed persistent, a_distanceInFront in front of the player and a_sideToTheRight to their right, facing them, so that Remove
	// takes it out also once its cell isn't loaded.
	RE::ObjectRefHandle Place(RE::TESBoundObject* a_base, float a_distanceInFront, float a_sideToTheRight);
	RE::Actor* ActorOf(RE::ObjectRefHandle a_handle);
	// The level at which the actor detects the player; -1 without an actor.
	std::int32_t Detection(RE::Actor* a_actor);
	// What an NPC does and how it sees the player, for a test's messages.
	std::string Sight(RE::ObjectRefHandle a_npc);
	// How many of an item a reference holds.
	std::int32_t ItemCount(RE::TESObjectREFR* a_ref, RE::FormID a_item);
	// The gold the player carries, which a test sets.
	std::int32_t PlayerGold();
	void SetPlayerGold(std::int32_t a_gold);
	// A move of the player to another place is over: their 3D is loaded, and no loading screen shows.
	bool Moved();
	Conversation ReadConversation();

	// ---- On the test thread ----

	// What a Papyrus function returns, once the virtual machine has run it.
	template <class... Args>
	RE::BSScript::Variable CallPapyrusAndWait(RE::TESForm* a_form, const char* a_class, const char* a_function, Args... a_args)
	{
		return detail::CallAndWait(a_class, a_function, [&](RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>& a_result) {
			auto object = detail::ScriptObject(a_form, a_class);
			return RE::BSScript::Internal::VirtualMachine::GetSingleton()->DispatchMethodCall(object, a_function, RE::MakeFunctionArguments(Args(a_args)...), a_result);
		});
	}

	template <class... Args>
	RE::BSScript::Variable CallPapyrusGlobalAndWait(const char* a_class, const char* a_function, Args... a_args)
	{
		return detail::CallAndWait(a_class, a_function, [&](RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>& a_result) {
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			return vm && vm->DispatchStaticCall(a_class, a_function, RE::MakeFunctionArguments(Args(a_args)...), a_result);
		});
	}

	// Takes a reference out of the game.
	void Remove(RE::ObjectRefHandle a_handle);
	// Whether the NPC is in combat.
	bool Fighting(RE::ObjectRefHandle a_npc);
	// One of the game's statistics, such as "Fines Paid".
	std::int32_t Stat(const char* a_name);
	bool StageDone(RE::FormID a_quest, std::uint16_t a_stage);

	// The player talks to the NPC, as activating it does. False if the dialogue menu doesn't open with it in time; a failure if the NPC refuses.
	bool TalkTo(RE::ObjectRefHandle a_npc, Clock::duration a_wait = 10s);
	// Waits until the player can choose the topic and chooses it, as clicking its line in the menu does. False if it isn't offered in time.
	bool Choose(RE::FormID a_topic, Clock::duration a_wait = 30s);
	// Closes the dialogue menu, if open, and waits until it is closed.
	void EndConversation();

	// The player carries an iron dagger, put away, while it lives.
	class Armed
	{
	public:
		Armed();
		Armed(const Armed&) = delete;
		Armed& operator=(const Armed&) = delete;
		~Armed();

		// The player draws their weapon, or puts it away; false if it isn't out, or put away, in time.
		static bool Draw(bool a_out);
	};

	// Waits until the game plays: no menu pauses it, no loading screen is open, and the player's 3D is loaded. Each test begins with it.
	void WaitUntilPlaying(Clock::duration a_timeout);
	// Saves the test save and loads it: what the test does next begins from the save.
	void SaveAndLoad();
	// Brings the player back to where the run began, facing as they did then: the cell it starts in, or the save it loads.
	void ReturnToStart();
	void GodMode();
}
