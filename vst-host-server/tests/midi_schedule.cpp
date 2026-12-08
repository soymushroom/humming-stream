#include "midi_schedule.h"
#include "midi_schedule_handoff.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace humming;
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

template<typename F> void rejects(F f, const char* message)
{
    try { f(); } catch (const std::invalid_argument&) { return; }
    require(false, message);
}

int main()
{
    // Synthetic assignments only, not a verified Kontakt configuration.
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}}, {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}});
    require(maximumMidiLeadSamples(converter, 48000) == 96,
            "profile-wide lead includes the longest chord action");
    const ScoreNote chord{"3/1", "5/1", "chord", "C", "strumDown"};
    const ScoreNote single{"0/1", "1/1", "singleNote", "E1", "normal"};
    const std::array notes{TimedScoreNote{chord, 96, 700}, TimedScoreNote{single, 400, 900}};
    const MidiSchedule schedule(converter, notes, 48000, 10);
    auto events = schedule.events();
    require(events.size() == 10, "event count");
    require(events[0].sample == 0 && events[0].number == 18, "pre-roll selection");
    require(events[1].sample == 48 && events[1].message == MidiMessage::noteOff &&
            events[2].sample == 48 && events[2].role == MidiRole::shape, "shape ordering");
    require(events[3].sample == 96 && events[3].role == MidiRole::shape &&
            events[4].sample == 96 && events[4].role == MidiRole::trigger, "trigger ordering");
    require(events[5].sample == 352 && events[6].sample == 400 && events[7].sample == 400,
            "single selection and trigger");
    require(events[8].sample == 700 && events[8].number == 25 &&
            events[9].sample == 900 && events[9].number == 40, "independent held note ends");
    require(schedule.safeSelectionCut(96) == 0 &&
            schedule.safeSelectionCut(97) == 97 &&
            schedule.safeSelectionCut(352) == 352 &&
            schedule.safeSelectionCut(376) == 352 &&
            schedule.safeSelectionCut(400) == 352 &&
            schedule.safeSelectionCut(401) == 401,
            "safe cuts keep the whole selection and trigger on one side");
    const std::array shortWindows{TimedScoreNote{single, 144, 168}};
    const MidiSchedule shortSchedule(converter, shortWindows, 48000, 4);
    require(shortSchedule.safeSelectionCut(120) == 96 &&
            shortSchedule.safeSelectionCut(144) == 96 &&
            shortSchedule.safeSelectionCut(145) == 145,
            "selection spanning short windows moves the cut back to its first event");

    auto accentedChord = chord;
    accentedChord.velocity = 42;
    auto accentedSingle = single;
    accentedSingle.velocity = 73;
    const std::array accentedNotes{
        TimedScoreNote{accentedChord, 96, 700}, TimedScoreNote{accentedSingle, 400, 900}
    };
    const MidiSchedule accentedSchedule(converter, accentedNotes, 48000, 10);
    const auto accentedEvents = accentedSchedule.events();
    const auto chordTrigger = std::find_if(accentedEvents.begin(), accentedEvents.end(),
        [](const ScheduledMidi& event) {
            return event.sample == 96 && event.message == MidiMessage::noteOn &&
                   event.role == MidiRole::trigger;
        });
    const auto singleTrigger = std::find_if(accentedEvents.begin(), accentedEvents.end(),
        [](const ScheduledMidi& event) {
            return event.sample == 400 && event.message == MidiMessage::noteOn &&
                   event.role == MidiRole::trigger;
        });
    require(chordTrigger != accentedEvents.end() && chordTrigger->value == 42 &&
            singleTrigger != accentedEvents.end() && singleTrigger->value == 73 &&
            accentedEvents.front().value == 96,
            "scheduled MIDI uses per-event velocity only on playback triggers");

    MidiScheduleCursor cursor(schedule);
    std::array<ScheduledMidi, 10> out{};
    std::size_t written = 999;
    require(!cursor.render(0, 100, std::span(out).first(4), written) && written == 0,
            "capacity failure is atomic");
    require(cursor.render(0, 96, out, written) && written == 3, "half-open first block");
    require(cursor.render(96, 304, out, written) && written == 3, "next block");
    require(!cursor.render(399, 10, out, written), "reject discontinuous blocks");
    require(cursor.render(400, 500, out, written) && written == 3, "end at boundary excluded");
    require(cursor.render(900, 1, out, written) && written == 1 && out[0].number == 40,
            "boundary event emitted once");

    rejects([&] { MidiSchedule bad(converter, notes, 48000, 9); }, "bounded capacity");
    rejects([&] { MidiSchedule bad(converter, notes, 1, 10); }, "unrepresentable gaps");
    auto invalid = notes;
    invalid[0].onsetSample = 95;
    rejects([&] { MidiSchedule bad(converter, invalid, 48000, 10); }, "pre-roll required");
    invalid = notes;
    invalid[1].onsetSample = 140;
    rejects([&] { MidiSchedule bad(converter, invalid, 48000, 10); }, "selection collision");
    invalid = notes;
    invalid[1] = {single, 400, 900};
    invalid[0] = {single, 96, 700};
    rejects([&] { MidiSchedule bad(converter, invalid, 48000, 10); }, "overlapping trigger key");

    MidiScheduleHandoff handoff(10);
    auto first = std::make_unique<MidiSchedule>(converter, notes, 48000, 10);
    auto second = std::make_unique<MidiSchedule>(converter, notes, 48000, 10);
    auto third = std::make_unique<MidiSchedule>(converter, notes, 48000, 10);
    require(handoff.publish(first) && !first, "publish transfers ownership");
    require(!handoff.publish(second) && second, "only one queued snapshot");
    auto a = handoff.take();
    require(a.schedule && a.schedule->events().size() == 10, "consumer receives snapshot");
    require(handoff.publish(second), "publish while first is in use");
    auto b = handoff.take();
    require(b.schedule && a.schedule != b.schedule, "two distinct immutable slots");
    require(!handoff.publish(third) && third, "owned slots cannot be overwritten");
    handoff.release(a);
    require(handoff.publish(third) && !third, "released slot is reusable");
    handoff.release(b);
    auto c = handoff.take();
    require(c.schedule, "reused slot is available");
    handoff.release(c);
    MidiScheduleHandoff small(9);
    auto oversized = std::make_unique<MidiSchedule>(converter, notes, 48000, 10);
    require(!small.publish(oversized) && oversized, "handoff independently enforces bound");
}
