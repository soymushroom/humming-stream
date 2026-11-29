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
}
