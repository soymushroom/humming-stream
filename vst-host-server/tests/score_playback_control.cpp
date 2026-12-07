#include "score_playback_control.h"
#include "hummingbird_midi.h"
#include "midi_schedule_handoff.h"
#include "restoration_schedule.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>

using namespace humming;
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
template<typename F> void expect(const char* code, F action)
{
    try { action(); }
    catch (const ScoreError& e) { require(e.code == code, "unexpected error"); return; }
    require(false, "expected error");
}

int main()
{
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}}, {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}});
    const MeasureData bar{"4/4", {{"3/1", "5/1", "singleNote", "E1", "normal"}}};
    ScoreStream stream(":memory:", converter.capabilities());
    ScorePlaybackControl control(stream);
    require(!stream.firstPosition().position && control.state() == PlaybackState::WaitingForData, "empty startup");
    auto seed = stream.applyScoreBatch({AppendMeasures{std::vector<MeasureData>(12, bar)}}, 0);
    require(control.state() == PlaybackState::WaitingForData && !control.position(), "existing score not replayed");
    const auto& bars = seed.inserted;
    expect("InvalidPosition", [&] { control.start({bars[2].id, "4/1"}); });
    expect("MeasureNotFound", [&] { control.start({"missing", "0/1"}); });
    auto effects = control.start({bars[2].id, "1/2"});
    require(effects.endNotes && !effects.restoreNotes && control.editGuard().currentMeasureId == bars[2].id,
            "seek validates position and requests restoration");
    effects = control.skip(SkipDirection::next, 4);
    require(control.position()->measureId == bars[6].id && effects.endNotes && !effects.restoreNotes, "next four");
    control.skip(SkipDirection::previous, 8);
    require(control.position()->measureId == bars[0].id, "previous clamps at first");
    control.skip(SkipDirection::next, 8);
    require(control.position()->measureId == bars[8].id, "next eight");
    control.skip(SkipDirection::next, 8);
    require(control.position()->measureId == bars[11].id, "next clamps at last");
    expect("InvalidArgument", [&] { control.skip(SkipDirection::next, 2); });
    control.skip(SkipDirection::previous, 1);
    require(control.position()->measureId == bars[10].id, "previous one");
    control.pause();
    effects = control.skip(SkipDirection::previous, 4);
    require(control.state() == PlaybackState::Paused && control.position()->measureId == bars[6].id &&
            effects.endNotes && !effects.restoreNotes, "paused skip");
    expect("PlaybackConflict", [&] {
        control.applyScoreBatch({ReplaceMeasureRange{bars[10].id, 1, {bar}}}, 1);
    });
    control.stop();
    control.start({bars[6].id, "0/1"});
    control.pause();
    effects = control.skip(SkipDirection::previous, 1);
    require(control.state() == PlaybackState::Paused, "second paused skip");
    expect("PlaybackConflict", [&] {
        control.applyScoreBatch({ReplaceMeasureRange{bars[6].id, 1, {bar}}}, 1);
    });
    expect("PlaybackConflict", [&] {
        control.applyScoreBatch({InsertMeasuresBefore{bars[6].id, {bar}}}, 1);
    });
    auto future = control.applyScoreBatch({InsertMeasuresBefore{bars[8].id, {bar}}}, 1);
    require(future.revision == 2, "future insertion allowed");
    control.resume(effects);
    require(!effects.restoreNotes, "paused skip resumes without restoring earlier notes");
    control.acknowledgeNextUnrendered({bars[7].id, "1/2"});
    expect("RevisionConflict", [&] { control.setPlaybackTempo(90, 1); });
    require(control.setPlaybackTempo(90, 2) == 3, "tempo uses acknowledged unrendered position");
    const auto map = stream.getTempoMap();
    require(map.points.size() == 1 && map.points[0].position.measureId == bars[7].id &&
            map.points[0].position.beatOffset == "1/2" && map.points[0].bpm == 90, "tempo persisted");
    auto ahead = control.readAhead(2);
    require(ahead->revision == 3 && ahead->measures[0].id == bars[7].id &&
            ahead->measures[1].id == future.inserted[0].id &&
            ahead->tempoPoints[0].position.beatOffset == "1/2", "bounded snapshot includes edits and tempo");
    require(converter.convert(ahead->measures[0].data.notes[0]).back().anchor == MidiAnchor::end,
            "cross-bar note conversion retains end anchor");
    expect("ReadAheadLimitReached", [&] { control.readAhead(129); });
    control.reachedEnd();
    require(control.state() == PlaybackState::WaitingForData, "wait on end");
    auto add = control.applyScoreBatch({AppendMeasures{{bar}}}, 3);
    require(control.state() == PlaybackState::Playing && control.position()->measureId == add.inserted[0].id,
            "appended data resumes");
    effects = control.stop();
    require(effects.endNotes && control.state() == PlaybackState::Stopped &&
            control.position()->measureId == bars[0].id && !control.editGuard().playbackActive, "stop resets");
    control.skip(SkipDirection::next, 1);
    require(control.state() == PlaybackState::Stopped && control.position()->measureId == bars[1].id,
            "stopped skip");
    control.applyScoreBatch({AppendMeasures{{bar}}}, 4);
    require(control.state() == PlaybackState::Stopped, "stopped append does not start");

    ScoreStream heldStream(":memory:", converter.capabilities());
    ScorePlaybackControl heldControl(heldStream);
    const MeasureData a{"4/4", {{"3/1", "5/1", "singleNote", "E1", "normal"}}};
    const MeasureData b{"3/4", {{"1/1", "10/1", "singleNote", "F1", "normal"}}};
    const MeasureData c{"5/8", {}};
    auto score = heldStream.applyScoreBatch({AppendMeasures{{a, b, c}}}, 0);
    heldControl.start({score.inserted[1].id, "1/1"});
    auto held = heldControl.heldNotes(10);
    require(held.revision == 1 && held.notes.size() == 1 &&
            held.notes[0].start.measureId == score.inserted[0].id &&
            held.notes[0].remainingDuration == "3/1", "strictly earlier notes resume");
    // At 120 BPM and 48 kHz, the three remaining beats take 72,000 samples.
    const std::array<std::int64_t, 1> endSamples{72096};
    expect("RevisionConflict", [&] {
        prepareRestorationSchedule(held, 0, converter, 96, endSamples, 48000, 4);
    });
    expect("InvalidArgument", [&] {
        prepareRestorationSchedule(held, 1, converter, 96, {}, 48000, 4);
    });
    TempoTimeline timeline(*heldControl.readAhead(2), 48000);
    auto restoredSchedule = prepareRestorationFromTempo(
        held, timeline, {score.inserted[1].id, "1/1"}, converter, 96, 4);
    MidiScheduleHandoff exchange(4);
    require(exchange.publish(restoredSchedule), "restored plan published");
    auto view = exchange.take();
    require(view.schedule, "render receives restored plan");
    MidiScheduleCursor render(*view.schedule);
    std::array<ScheduledMidi, 4> output{};
    std::size_t written = 0, triggerOns = 0, triggerOffs = 0;
    for (std::int64_t sample = 0; sample < 72192; sample += 512)
    {
        require(render.render(sample, 512, output, written), "render block");
        for (std::size_t i = 0; i < written; ++i)
            if (output[i].role == MidiRole::trigger)
            {
                if (output[i].message == MidiMessage::noteOn)
                {
                    ++triggerOns;
                    require(output[i].sample == 96, "restored onset");
                }
                else
                {
                    ++triggerOffs;
                    require(output[i].sample == 72096, "restored end");
                }
            }
    }
    require(triggerOns == 1 && triggerOffs == 1, "no retrigger across rendered bars");
    exchange.release(view);
    heldControl.start({score.inserted[2].id, "1/2"});
    held = heldControl.heldNotes(10);
    require(held.notes.size() == 2 && held.notes[0].remainingDuration == "1/2" &&
            held.notes[1].remainingDuration == "15/2", "cross-bar exact remaining beats");
    require(converter.convert(held.notes[0].note).back().anchor == MidiAnchor::end,
            "restored note retains end anchor");
    expect("PlaybackLimitReached", [&] { heldControl.heldNotes(1); });
    heldControl.start({score.inserted[2].id, "1/1"});
    held = heldControl.heldNotes(10);
    require(held.notes.size() == 1 && held.notes[0].note.notation == "F1" &&
            held.notes[0].remainingDuration == "7/1", "note ending exactly at seek is not restored");

    ScoreStream fractional(":memory:", converter.capabilities());
    const MeasureData small{"1/4", {{"1/3", "7/3", "singleNote", "E1", "normal"}}};
    auto fractionalScore = fractional.applyScoreBatch({AppendMeasures{{small, {"4/4", {}}}}}, 0);
    auto fractionalHeld = findHeldNotes(fractional, {fractionalScore.inserted[1].id, "1/3"}, 1);
    require(fractionalHeld.notes.size() == 1 && fractionalHeld.notes[0].remainingDuration == "4/3",
            "fractional beat arithmetic is exact");

    ScoreStream mixed(":memory:", converter.capabilities());
    auto old = mixed.applyScoreBatch({AppendMeasures{{bar}}}, 0);
    ScorePlaybackControl waiting(mixed);
    auto mixedResult = waiting.applyScoreBatch({
        InsertMeasuresBefore{old.inserted[0].id, {bar}}, AppendMeasures{{bar}}
    }, 1);
    require(waiting.state() == PlaybackState::Playing &&
            waiting.position()->measureId == mixedResult.inserted[1].id,
            "waiting resumes at appended rather than inserted measure");
}
