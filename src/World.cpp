// SPDX-License-Identifier: MIT
// Steps that tests share: Papyrus calls, references and actors, and the player's belongings, statistics and quests.
#include "Internal.h"

#include <numbers>

namespace SkyrimTestFramework
{
	namespace
	{
		constexpr RE::FormID kGold = 0xF;            // Gold001, Skyrim.esm
		constexpr RE::FormID kIronDagger = 0x1397E;  // IronDagger, Skyrim.esm
	}

	namespace detail
	{
		RE::BSTSmartPointer<RE::BSScript::Object> ScriptObject(RE::TESForm* a_form, const char* a_class)
		{
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm || !a_form) {
				throw Failure(std::format("no {} object to call", a_class));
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
			return object;
		}

		RE::BSScript::Variable Returned(std::future<RE::BSScript::Variable> a_value, const char* a_class, const char* a_function)
		{
			if (a_value.wait_for(kScriptsCatchUp) != std::future_status::ready) {
				throw Failure(std::format("{}.{} returned nothing", a_class, a_function));
			}
			return a_value.get();
		}
	}

	RE::Setting* GameSetting(const char* a_name)
	{
		auto* settings = RE::GameSettingCollection::GetSingleton();
		auto* setting = settings ? settings->GetSetting(a_name) : nullptr;
		if (!setting) {
			throw Failure(std::format("the game has no setting {}", a_name));
		}
		return setting;
	}

	RE::ObjectRefHandle Place(RE::TESBoundObject* a_base, float a_distanceInFront, float a_sideToTheRight)
	{
		auto* player = Player();
		const auto placed = a_base ? player->PlaceObjectAtMe(a_base, true) : nullptr;
		if (!placed) {
			return {};
		}
		const float angle = player->GetAngleZ();
		const RE::NiPoint3 forward{ std::sin(angle), std::cos(angle), 0.0f };
		const RE::NiPoint3 right{ std::cos(angle), -std::sin(angle), 0.0f };
		placed->SetPosition(player->GetPosition() + forward * a_distanceInFront + right * a_sideToTheRight);
		placed->SetAngle({ 0.0f, 0.0f, angle + std::numbers::pi_v<float> });
		return placed->CreateRefHandle();
	}

	RE::Actor* ActorOf(RE::ObjectRefHandle a_handle)
	{
		const auto ref = a_handle.get();
		return ref ? ref->As<RE::Actor>() : nullptr;
	}

	std::int32_t Detection(RE::Actor* a_actor) { return a_actor ? a_actor->RequestDetectionLevel(Player(), RE::DETECTION_PRIORITY::kCritical) : -1; }

	std::string Sight(RE::ObjectRefHandle a_npc)
	{
		auto* actor = ActorOf(a_npc);
		auto* player = Player();
		if (!actor) {
			return "the NPC is gone";
		}
		bool unused = false;
		const auto* process = actor->GetActorRuntimeData().currentProcess;
		return std::format("{} {:X}: {}{}health {:.0f}, {:.0f} units away, facing {:.0f} degrees off the player, AI {}, {} process, line of sight {}, in combat {}, "
						   "detects the player at {}, alarmed {}, running the package {:X}",
			actor->GetName(), actor->GetFormID(), actor->IsDead() ? "dead, " : "", actor->Is3DLoaded() ? "" : "no 3D, ",
			actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth), actor->GetPosition().GetDistance(player->GetPosition()),
			actor->GetHeadingAngle(player->GetPosition(), true), actor->IsAIEnabled() ? "on" : "off", process && process->InHighProcess() ? "high" : "not high",
			actor->HasLineOfSight(player, unused) ? "yes" : "no", actor->IsInCombat() ? "yes" : "no", Detection(actor), actor->IsAlarmed() ? "yes" : "no",
			actor->GetCurrentPackage() ? actor->GetCurrentPackage()->GetFormID() : 0);
	}

	std::int32_t ItemCount(RE::TESObjectREFR* a_ref, RE::FormID a_item)
	{
		const auto counts = a_ref->GetInventoryCounts([a_item](RE::TESBoundObject& a_object) { return a_object.GetFormID() == a_item; });
		return counts.empty() ? 0 : counts.begin()->second;
	}

	std::int32_t PlayerGold() { return Player()->GetGoldAmount(); }

	void SetPlayerGold(std::int32_t a_gold)
	{
		auto* player = Player();
		auto* gold = RE::TESForm::LookupByID<RE::TESBoundObject>(kGold);
		const auto carried = player->GetGoldAmount();
		if (carried < a_gold) {
			player->AddObjectToContainer(gold, nullptr, a_gold - carried, nullptr);
		} else if (carried > a_gold) {
			player->RemoveItem(gold, carried - a_gold, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
		}
	}

	bool Moved()
	{
		auto* ui = RE::UI::GetSingleton();
		return Player()->Is3DLoaded() && !(ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME));
	}

	// The game frees a deleted reference once a script object bound to it is released after the deletion, as an argument's object is when its
	// function returns: one object makes both calls, and is released after them, on the main thread.
	void Remove(RE::ObjectRefHandle a_handle)
	{
		struct Held
		{
			RE::BSTSmartPointer<RE::BSScript::Object> object;

			~Held()
			{
				try {
					OnMain([this] {
						object.reset();
						return true;
					});
				} catch (const std::exception& e) {
					logger::error("a removed reference's script object wasn't released: {}", e.what());
				}
			}
		} held;
		held.object = OnMain([a_handle] {
			const auto ref = a_handle.get();
			return ref ? detail::ScriptObject(ref.get(), "ObjectReference") : RE::BSTSmartPointer<RE::BSScript::Object>{};
		});
		if (!held.object) {
			return;
		}
		const auto call = [&](const char* a_function, auto... a_args) {
			detail::CallAndWait("ObjectReference", a_function, [&](RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>& a_result) {
				return RE::BSScript::Internal::VirtualMachine::GetSingleton()->DispatchMethodCall(held.object, a_function,
					RE::MakeFunctionArguments(std::move(a_args)...), a_result);
			});
		};
		// Disable returns once the game has disabled the reference, which it does later on its task queue; deleting it before then crashes the game.
		call("Disable", false);
		call("Delete");
	}

	bool Fighting(RE::ObjectRefHandle a_npc)
	{
		return OnMain([a_npc] {
			const auto* actor = ActorOf(a_npc);
			return actor && actor->IsInCombat();
		});
	}

	std::int32_t Stat(const char* a_name)
	{
		const auto value = CallPapyrusGlobalAndWait("Game", "QueryStat", RE::BSFixedString(a_name));
		if (!value.IsInt()) {
			throw Failure(std::format("the game has no statistic \"{}\"", a_name));
		}
		return value.GetSInt();
	}

	bool StageDone(RE::FormID a_quest, std::uint16_t a_stage)
	{
		auto* quest = OnMain([a_quest] { return RE::TESForm::LookupByID<RE::TESQuest>(a_quest); });
		if (!quest) {
			throw Failure(std::format("no quest {:X}", a_quest));
		}
		return CallPapyrusAndWait(quest, "Quest", "GetStageDone", static_cast<std::int32_t>(a_stage)).GetBool();
	}

	Armed::Armed()
	{
		OnMain([] {
			CallPapyrus(Player(), "Actor", "EquipItem", RE::TESForm::LookupByID(kIronDagger), false, true);
			return true;
		});
	}

	Armed::~Armed()
	{
		try {
			Draw(false);
			OnMain([] {
				CallPapyrus(Player(), "ObjectReference", "RemoveItem", RE::TESForm::LookupByID(kIronDagger), 1, true, static_cast<RE::TESObjectREFR*>(nullptr));
				return true;
			});
		} catch (const std::exception& e) {
			logger::error("the dagger wasn't taken back: {}", e.what());
		}
	}

	// The animation drops a request while it ends another, so the request is made again until the weapon is there.
	bool Armed::Draw(bool a_out)
	{
		const auto wanted = a_out ? RE::WEAPON_STATE::kDrawn : RE::WEAPON_STATE::kSheathed;
		return WaitOnMain(
			[a_out, wanted] {
				auto* player = Player();
				if (player->AsActorState()->GetWeaponState() == wanted) {
					return true;
				}
				player->DrawWeaponMagicHands(a_out);
				return false;
			},
			10s);
	}
}
