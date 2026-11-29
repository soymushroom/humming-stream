#include "render_fence.h"
#include "realtime_midi.h"
#include "tempo_timeline.h"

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

int main()
{
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
    const ScoreNote note{"0/1", "1/1", "singleNote", "E1", "normal"};
    const std::array notes{TimedScoreNote{note, 96, 2096}};
    MidiSchedule schedule(converter, notes, 48000, 4);
    MidiRenderPlan plan(schedule);
    RealtimeMidi renderer;
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    require(renderer.attach(plan) && renderer.render(PlaybackState::Playing, 512, output, written) &&
            renderer.render(PlaybackState::WaitingForData, 512, output, written), "voice enters wait");

    RenderFence fence;
    fence.acquire();
    fence.suspend();
    fence.release();
    std::array<VoiceRetime, RealtimeVoices::capacity> snapshot{};
    std::size_t count = 0;
    require(fence.tryBeginMaintenance() && renderer.snapshotVoices(snapshot, count), "snapshot fenced voices");
    fence.finishMaintenance();
    require(count == 1 && snapshot[0].remainingSamples == 1072, "waiting advances remaining duration");
    const auto retimes = prepareWaitingRetimes(std::span(snapshot).first(count), 120, 60);
    require(retimes[0].remainingSamples == 2144, "remaining time tracks new tempo");
    require(fence.tryBeginMaintenance() && renderer.retime(retimes), "install fenced retiming");
    fence.finishMaintenance();
    require(renderer.render(PlaybackState::WaitingForData, 2200, output, written) &&
            written == 1 && output[0].message == MidiMessage::noteOff &&
            output[0].number == 40 && output[0].sampleOffset == 2144, "held note ends at retimed offset");

    RealtimeVoices voices;
    const std::array starts{VoiceStart{0, 1, 5, 40, 96}};
    std::array<VoiceEvent, 4> events{};
    require(voices.render(PlaybackState::Playing, 1, starts, events, written) &&
            voices.snapshot(snapshot, count) && count == 1 && snapshot[0].remainingSamples == 0,
            "note ending at block boundary stays pending");
    const auto zero = prepareWaitingRetimes(std::span(snapshot).first(count), 120, 60);
    require(voices.retime(zero) && voices.render(PlaybackState::WaitingForData, 1, {}, events, written) &&
            written == 1 && events[0].sampleOffset == 0 && events[0].message == MidiMessage::noteOff,
            "retime never resurrects a due note");
}
