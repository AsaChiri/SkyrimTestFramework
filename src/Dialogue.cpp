// SPDX-License-Identifier: MIT
// The player's conversation with an NPC, read in the game's dialogue menu and driven as the player would.
#include "Internal.h"

namespace SkyrimTestFramework
{
	namespace
	{
		bool MenuOpen()
		{
			auto* ui = RE::UI::GetSingleton();
			return ui && ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME);
		}

		// Its index in the list the menu shows, or -1.
		int IndexOf(RE::FormID a_topic)
		{
			const auto* topics = RE::MenuTopicManager::GetSingleton();
			if (!topics || !topics->dialogueList) {
				return -1;
			}
			int index = 0;
			for (const auto* dialogue : *topics->dialogueList) {
				if (dialogue && dialogue->parentTopic && dialogue->parentTopic->GetFormID() == a_topic) {
					return index;
				}
				++index;
			}
			return -1;
		}

		// What the menu's script sends the game when the player clicks a line: the line's index in the list. FxDelegate::Callback passes the
		// handler the arguments after the first, the call's response ID.
		bool Click(int a_index)
		{
			const auto menu = RE::UI::GetSingleton()->GetMenu(RE::DialogueMenu::MENU_NAME);
			if (!menu || !menu->fxDelegate || !menu->uiMovie) {
				return false;
			}
			const std::array<RE::GFxValue, 2> args{ RE::GFxValue(), RE::GFxValue(static_cast<double>(a_index)) };
			menu->fxDelegate->Callback(menu->uiMovie.get(), "TopicClicked", args.data(), static_cast<std::uint32_t>(args.size()));
			return true;
		}

		RE::FormID Chosen()
		{
			const auto* topics = RE::MenuTopicManager::GetSingleton();
			const auto* chosen = topics ? topics->lastSelectedDialogue : nullptr;
			return chosen && chosen->parentTopic ? chosen->parentTopic->GetFormID() : 0;
		}
	}

	Conversation ReadConversation()
	{
		Conversation conversation{ .open = MenuOpen() };
		const auto* topics = RE::MenuTopicManager::GetSingleton();
		if (!topics) {
			return conversation;
		}
		const auto speaker = topics->speaker.get();
		conversation.speaker = speaker ? speaker->GetFormID() : 0;
		const auto* line = topics->currentTopicInfo ? topics->currentTopicInfo : topics->lastTopicInfo;
		conversation.line = line ? line->GetFormID() : 0;
		conversation.chosen = Chosen();
		if (topics->dialogueList) {
			for (const auto* dialogue : *topics->dialogueList) {
				if (dialogue && dialogue->parentTopic) {
					conversation.topics.push_back(dialogue->parentTopic->GetFormID());
				}
			}
		}
		return conversation;
	}

	std::string Text(const Conversation& a_conversation)
	{
		std::string topics;
		for (const auto topic : a_conversation.topics) {
			topics += std::format("{}{:X}", topics.empty() ? "" : ", ", topic);
		}
		return std::format("the dialogue menu {}, speaker {:X}, line {:X}, chosen {:X}, topics offered: {}", a_conversation.open ? "open" : "closed",
			a_conversation.speaker, a_conversation.line, a_conversation.chosen, topics.empty() ? "none" : topics);
	}

	bool TalkTo(RE::ObjectRefHandle a_npc, Clock::duration a_wait)
	{
		const auto id = OnMain([a_npc] {
			const auto npc = a_npc.get();
			if (!npc) {
				throw Failure("the NPC to talk to isn't in the game");
			}
			if (!npc->ActivateRef(Player(), 0, nullptr, 0, false)) {
				throw Failure(std::format("{:X} refused the player's activation", npc->GetFormID()));
			}
			return npc->GetFormID();
		});
		return WaitOnMain(
			[id] {
				const auto conversation = ReadConversation();
				return conversation.open && conversation.speaker == id;
			},
			a_wait);
	}

	bool Choose(RE::FormID a_topic, Clock::duration a_wait)
	{
		// The menu takes a click once the NPC has finished speaking; one it didn't take is sent again.
		auto clicked = Clock::time_point{};
		return WaitFor(
			[&] {
				return OnMain([&] {
					auto* topics = RE::MenuTopicManager::GetSingleton();
					if (clicked != Clock::time_point{} && Chosen() == a_topic) {
						return true;
					}
					const int index = IndexOf(a_topic);
					if (!MenuOpen() || !topics || topics->currentTopicInfo || index < 0 || Clock::now() - clicked < 2s) {
						return false;
					}
					clicked = Clock::now();
					Click(index);
					return false;
				});
			},
			a_wait);
	}

	void EndConversation()
	{
		OnMain([] {
			if (MenuOpen()) {
				RE::UIMessageQueue::GetSingleton()->AddMessage(RE::DialogueMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
			}
			return true;
		});
		if (!WaitOnMain([] { return !MenuOpen(); }, 10s)) {
			throw Failure("the dialogue menu didn't close");
		}
	}
}
