// SPDX-License-Identifier: MIT
// What the game shows and says, recorded for the tests: the notifications that reach the HUD, as the HUD menu receives them, and the lines NPCs
// begin to say, as the game's topic info events give them.
#include "Internal.h"

namespace SkyrimTestFramework
{
	namespace
	{
		template <class T>
		class Record
		{
		public:
			void Add(T a_entry)
			{
				const std::lock_guard guard(_lock);
				_entries.push_back(std::move(a_entry));
			}

			std::size_t Mark() const
			{
				const std::lock_guard guard(_lock);
				return _entries.size();
			}

			std::vector<T> Since(std::size_t a_mark) const
			{
				const std::lock_guard guard(_lock);
				return a_mark < _entries.size() ? std::vector<T>(_entries.begin() + static_cast<std::ptrdiff_t>(a_mark), _entries.end()) : std::vector<T>{};
			}

		private:
			mutable std::mutex _lock;
			std::vector<T> _entries;
		};

		Record<std::string> hudLines;
		Record<Said> said;

		struct ProcessMessage
		{
			static constexpr std::size_t kSlot = 0x4;

			static RE::UI_MESSAGE_RESULTS Thunk(RE::HUDMenu* a_menu, RE::UIMessage& a_message)
			{
				const auto* data = a_message.type == RE::UI_MESSAGE_TYPE::kUpdate ? skyrim_cast<RE::HUDData*>(a_message.data) : nullptr;
				if (data && data->type == RE::HUD_MESSAGE_TYPE::kNotification) {
					hudLines.Add(data->text.c_str());
				}
				return func(a_menu, a_message);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		class Lines final : public RE::BSTEventSink<RE::TESTopicInfoEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESTopicInfoEvent* a_event, RE::BSTEventSource<RE::TESTopicInfoEvent>*) override
			{
				const auto* line = a_event && a_event->type.get() == RE::TESTopicInfoEvent::TopicInfoEventType::kTopicBegin ? RE::TESForm::LookupByID<RE::TESTopicInfo>(a_event->topicInfoFormID) : nullptr;
				if (line && line->parentTopic && a_event->speakerRef) {
					const auto* quest = line->parentTopic->ownerQuest;
					said.Add({ a_event->speakerRef->GetFormID(), line->parentTopic->GetFormID(), quest ? quest->GetFormEditorID() : "" });
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	std::size_t HudMark() { return hudLines.Mark(); }
	std::vector<std::string> HudLinesSince(std::size_t a_mark) { return hudLines.Since(a_mark); }
	std::size_t SaidMark() { return said.Mark(); }
	std::vector<Said> SaidSince(std::size_t a_mark) { return said.Since(a_mark); }

	std::string Text(const std::vector<Said>& a_lines)
	{
		std::string text;
		for (const auto& line : a_lines) {
			text += std::format("{}{:X} said a line of {:X} ({})", text.empty() ? "" : "; ", line.speaker, line.topic, line.quest);
		}
		return text.empty() ? "no lines" : text;
	}

	namespace detail
	{
		void StartRecording()
		{
			REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_HUDMenu[0] };
			ProcessMessage::func = vtable.write_vfunc(ProcessMessage::kSlot, ProcessMessage::Thunk);
			static Lines lines;
			RE::ScriptEventSourceHolder::GetSingleton()->AddEventSink<RE::TESTopicInfoEvent>(&lines);
		}
	}
}
