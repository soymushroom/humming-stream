#include "realtime_midi.h"
#include "render_plan_handoff.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <vector>

std::atomic<std::size_t> allocations{0};
void* operator new(std::size_t size)
{
    ++allocations;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace humming;
using namespace std::chrono_literals;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
struct MockVst
{
    std::vector<RenderMidiEvent> events;
    void processBlock(std::span<const RenderMidiEvent> block)
    {
        events.insert(events.end(), block.begin(), block.end());
    }
};

int main()
{
    // Synthetic profile; none of these keys or controller values are verified.
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}}, {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}});
    const ScoreNote chord{"0/1", "1/1", "chord", "C", "strumDown"};
    const std::array chordNotes{TimedScoreNote{chord, 96, 1120}};
    MidiSchedule chordSchedule(converter, chordNotes, 48000, 6);
    auto chordOwner = std::make_unique<MidiRenderPlan>(chordSchedule);
    RenderPlanHandoff handoff(6);
    require(handoff.publish(chordOwner) && !chordOwner, "producer publishes immutable plan");
    const auto chordView = handoff.take();
    require(chordView.plan, "render receives plan");
    RealtimeMidi render;
    MockVst vst;
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    require(render.attach(*chordView.plan), "attach chord plan");
    require(!render.render(PlaybackState::Playing, 128, std::span(output).first(4), written),
            "insufficient output fails atomically");
    const auto beforeRender = allocations.load();
    const auto rendered = render.render(PlaybackState::Playing, 128, output, written);
    require(allocations.load() == beforeRender, "render does not allocate");
    require(rendered && written == 5,
            "ordered chord block");
    vst.processBlock(std::span(output).first(written));
    require(vst.events[0].number == 18 && vst.events[0].sampleOffset == 0 &&
            vst.events[1].number == 18 && vst.events[1].sampleOffset == 48 &&
            vst.events[2].number == 19 && vst.events[2].sampleOffset == 48 &&
            vst.events[3].number == 19 && vst.events[3].sampleOffset == 96 &&
            vst.events[4].number == 25 && vst.events[4].sampleOffset == 96,
            "selection, shape and trigger reach mock VST in order");
    require(render.drained(), "all starts emitted while note remains active");
    require(render.render(PlaybackState::WaitingForData, 512, output, written) && written == 0,
            "held chord continues through waiting");
    require(render.render(PlaybackState::Paused, 512, output, written) && written == 0,
            "pause freezes held duration");
    const std::array retimes{VoiceRetime{5, 25, 240}};
    require(render.retime(retimes), "tempo retime applies at block boundary");

    const ScoreNote single{"0/1", "1/1", "singleNote", "F1", "normal"};
    const std::array singleNotes{TimedScoreNote{single, 96, 608}};
    MidiSchedule singleSchedule(converter, singleNotes, 48000, 4);
    auto singleOwner = std::make_unique<MidiRenderPlan>(singleSchedule);
    require(handoff.publish(singleOwner), "producer publishes appended plan");
    const auto singleView = handoff.take();
    require(singleView.plan && render.attach(*singleView.plan), "attach appended plan without losing held chord");
    require(render.render(PlaybackState::Playing, 128, output, written) && written == 3 &&
            output[0].number == 17 && output[1].number == 17 && output[2].number == 41,
            "single selection precedes normal key");
    require(render.render(PlaybackState::WaitingForData, 128, output, written) && written == 1 &&
            output[0].number == 25 && output[0].sampleOffset == 112 &&
            output[0].message == MidiMessage::noteOff, "retimed prior chord ends");
    require(render.render(PlaybackState::WaitingForData, 512, output, written) && written == 1 &&
            output[0].number == 41 && output[0].sampleOffset == 352 &&
            output[0].message == MidiMessage::noteOff, "appended note ends while waiting");

    require(render.attach(*singleView.plan), "reattach");
    require(render.render(PlaybackState::Playing, 64, output, written) && written == 1 &&
            output[0].number == 17 && output[0].message == MidiMessage::noteOn, "pre-roll begins");
    require(!render.attach(*chordView.plan), "cannot replace an unfinished setup sequence");
    require(render.render(PlaybackState::Stopped, 64, output, written) && written == 1 &&
            output[0].number == 17 && output[0].message == MidiMessage::noteOff,
            "stop releases in-flight selection");
    require(render.attach(*chordView.plan), "stop permits new plan");
    require(render.render(PlaybackState::Stopped, 64, output, written), "detach plan before release");
    handoff.release(singleView);
    handoff.release(chordView);

    bool rejectedChordCut = false;
    try { MidiRenderPlan invalid(chordSchedule, 0, 96); }
    catch (const std::invalid_argument&) { rejectedChordCut = true; }
    require(rejectedChordCut, "same-sample shape release and trigger cannot be split");
    const MidiRenderPlan chordSegment(chordSchedule, 0, 97);
    RealtimeMidi segmentedChord;
    require(segmentedChord.attach(chordSegment) &&
            segmentedChord.render(PlaybackState::Playing, 97, output, written) && written == 5 &&
            output[3].role == MidiRole::shape && output[4].role == MidiRole::trigger &&
            output[3].sampleOffset == 96 && output[4].sampleOffset == 96,
            "same-sample shape release precedes trigger in the segment");

    const ScoreNote firstNote{"0/1", "1/1", "singleNote", "E1", "normal"};
    const std::array wholeNotes{TimedScoreNote{firstNote, 48, 300},
                                TimedScoreNote{single, 240, 288}};
    const MidiSchedule whole(converter, wholeNotes, 48000, 8);
    const auto cut = whole.safeSelectionCut(240);
    require(cut == 192, "cut before the next selection, including its trigger");
    bool rejectedCut = false;
    try { MidiRenderPlan invalid(whole, 0, 240); }
    catch (const std::invalid_argument&) { rejectedCut = true; }
    require(rejectedCut, "reject cut separating selection from its trigger");
    const MidiRenderPlan firstPlan(whole, 0, cut), nextPlan(whole, cut, 301);
    RealtimeMidi segmented;
    const auto beforeSegmentRender = allocations.load();
    require(segmented.attach(firstPlan) &&
            segmented.render(PlaybackState::Playing, static_cast<std::uint32_t>(cut), output, written) &&
            written == 3 && segmented.drained(), "first segment drains while its voice remains active");
    require(segmented.detach() && segmented.attach(nextPlan), "safe cut permits plan handoff");
    require(segmented.render(PlaybackState::Playing, 24, output, written) && written == 1 &&
            output[0].number == 17 && output[0].message == MidiMessage::noteOn &&
            output[0].sampleOffset == 0, "next selection starts exactly once");
    require(segmented.render(PlaybackState::Paused, 100, output, written) && written == 0,
            "pause freezes a partially emitted selection");
    require(segmented.render(PlaybackState::Playing, 85, output, written) && written == 4 &&
            output[0].number == 17 && output[0].message == MidiMessage::noteOff &&
            output[0].sampleOffset == 24 &&
            output[1].number == 41 && output[1].message == MidiMessage::noteOn &&
            output[1].sampleOffset == 24 &&
            output[2].number == 41 && output[2].message == MidiMessage::noteOff &&
            output[2].sampleOffset == 72 &&
            output[3].number == 40 && output[3].message == MidiMessage::noteOff &&
            output[3].sampleOffset == 84,
            "resume and segment handoff preserve selections and both voice endings");
    require(allocations.load() == beforeSegmentRender, "segment render and handoff do not allocate");

    RealtimeMidi transaction;
    const std::array segments{RealtimeMidi::Segment{&firstPlan, static_cast<std::uint32_t>(cut)},
                              RealtimeMidi::Segment{&nextPlan, 109}};
    require(!transaction.renderSegments(segments, std::span(output).first(3), written) && written == 0,
            "a later segment capacity failure rolls back the entire block");
    const auto beforeTransaction = allocations.load();
    require(transaction.renderSegments(segments, output, written) && written == 8 &&
            output[3].role == MidiRole::selection && output[3].sampleOffset == 192 &&
            output[4].role == MidiRole::selection && output[4].sampleOffset == 240 &&
            output[5].role == MidiRole::trigger && output[5].sampleOffset == 240 &&
            output[6].role == MidiRole::trigger && output[6].sampleOffset == 288 &&
            output[7].role == MidiRole::trigger && output[7].sampleOffset == 300,
            "one transaction joins segments and rebases all MIDI offsets");
    require(allocations.load() == beforeTransaction, "segmented transaction does not allocate");

    const std::array edgeNotes{TimedScoreNote{firstNote, 48, 192},
                               TimedScoreNote{single, 240, 288}};
    const MidiSchedule edgeSchedule(converter, edgeNotes, 48000, 8);
    const MidiRenderPlan edgeFirst(edgeSchedule, 0, 192), edgeNext(edgeSchedule, 192, 241);
    RealtimeMidi edgeRender;
    require(edgeRender.attach(edgeFirst) && edgeRender.render(PlaybackState::Playing, 192, output, written) &&
            edgeRender.detach() && edgeRender.attach(edgeNext), "handoff at held voice end");
    require(edgeRender.render(PlaybackState::Playing, 1, output, written) && written == 2 &&
            output[0].role == MidiRole::trigger && output[0].message == MidiMessage::noteOff &&
            output[0].number == 40 && output[0].sampleOffset == 0 &&
            output[1].role == MidiRole::selection && output[1].message == MidiMessage::noteOn &&
            output[1].number == 17 && output[1].sampleOffset == 0,
            "held voice ends before the new selection at the same sample");
}
