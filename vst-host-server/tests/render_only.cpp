#include "score_plan_handoff.h"
#include "render_fence.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <thread>

thread_local bool insideRender = false;
std::atomic<int> forbiddenAllocations{0};
void* operator new(std::size_t size)
{
    if (insideRender) ++forbiddenAllocations;
    if (auto* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace humming;
using namespace std::chrono_literals;
int main()
{
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
    const ScoreNote note{"0/1", "1/1", "singleNote", "E1", "normal"};
    const std::array notes{TimedScoreNote{note, 96, 1024}};
    MidiSchedule schedule(converter, notes, 48000, 4);
    auto prepared = std::make_unique<PreparedScorePlan>();
    prepared->revision = 1;
    prepared->mode = PlanMode::startOrSeek;
    prepared->plan = std::make_unique<MidiRenderPlan>(schedule);
    ScorePlanHandoff handoff(4);
    if (!handoff.publish(prepared)) return 1;
    RealtimeMidi renderer;
    RenderFence fence;
    fence.acquire();
    fence.resume();
    fence.release();
    bool ok = false;
    std::thread renderThread([&] {
        insideRender = true;
        const auto view = handoff.take();
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        const bool maintenance = fence.tryBeginMaintenance();
        ok = view.plan && maintenance && installScorePlan(renderer, *view.plan, 1, output, written);
        if (maintenance) fence.finishMaintenance();
        const bool block = ok && fence.tryBeginBlock(128);
        ok = block && renderer.render(PlaybackState::Playing, 128, output, written) &&
             written == 3 && output[2].number == 40;
        if (block) fence.finishBlock(ok);
        std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
        std::size_t count = 0;
        const bool snapshot = ok && fence.tryBeginMaintenance();
        ok = snapshot && renderer.snapshotVoices(voices, count) && count == 1 &&
             renderer.retime(std::span(voices).first(count));
        if (snapshot) fence.finishMaintenance();
        ok = ok && renderer.render(PlaybackState::Stopped, 128, output, written);
        handoff.release(view);
        insideRender = false;
    });
    renderThread.join();
    if (!ok || forbiddenAllocations != 0)
    {
        std::cerr << "render-only path failed or allocated\n";
        return 1;
    }

    // Failed replacement must not consume the pending trigger or its selection.
    RealtimeMidi unchanged;
    MidiRenderPlan oldPlan(schedule);
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    if (!unchanged.attach(oldPlan) ||
        !unchanged.render(PlaybackState::Playing, 64, output, written) || written != 1)
        return 1;
    auto replacement = std::make_unique<PreparedScorePlan>();
    replacement->revision = 2;
    replacement->mode = PlanMode::startOrSeek;
    replacement->plan = std::make_unique<MidiRenderPlan>(schedule);
    if (installScorePlan(unchanged, *replacement, 2, {}, written) ||
        !unchanged.render(PlaybackState::Playing, 64, output, written) || written != 2 ||
        output[1].number != 40 || output[1].sampleOffset != 32)
        return 1;
    replacement->mode = PlanMode::continuation;
    replacement->retimes = {{5, 41, 20}};
    if (installScorePlan(unchanged, *replacement, 2, output, written) ||
        !unchanged.render(PlaybackState::Playing, 900, output, written) || written != 1 ||
        output[0].number != 40 || output[0].sampleOffset != 896) return 1;

    // A tempo replacement cancels an in-flight selection, without a trigger.
    RealtimeMidi cancelling;
    if (!cancelling.attach(oldPlan) ||
        !cancelling.render(PlaybackState::Playing, 64, output, written)) return 1;
    replacement->mode = PlanMode::tempoChange;
    replacement->retimes.clear();
    if (!installScorePlan(cancelling, *replacement, 2, output, written) ||
        written != 1 || output[0].message != MidiMessage::noteOff ||
        output[0].number != 17 || output[0].sampleOffset != 0) return 1;

    RealtimeMidi held;
    if (!held.attach(oldPlan) || !held.render(PlaybackState::Playing, 128, output, written) ||
        written != 3 || !held.drained() ||
        !held.render(PlaybackState::WaitingForData, 100, output, written) || written != 0)
        return 1;
    MidiSchedule emptySchedule(converter, {}, 48000, 4);
    PreparedScorePlan continuation{3, PlanMode::continuation,
                                   std::make_unique<MidiRenderPlan>(emptySchedule), {}};
    if (!installScorePlan(held, continuation, 3, output, written) || written != 0 ||
        !held.render(PlaybackState::Playing, 797, output, written) || written != 1 ||
        output[0].message != MidiMessage::noteOff || output[0].number != 40 ||
        output[0].sampleOffset != 796) return 1;
    RealtimeMidi pending;
    if (!pending.attach(oldPlan) || !pending.render(PlaybackState::Playing, 64, output, written) ||
        pending.drained() || installScorePlan(pending, continuation, 3, output, written) ||
        !pending.render(PlaybackState::Playing, 64, output, written) || written != 2 ||
        output[1].message != MidiMessage::noteOn || output[1].number != 40) return 1;
}
