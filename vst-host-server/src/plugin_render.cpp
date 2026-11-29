#include "plugin_render.h"
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace humming
{
PluginRender::PluginRender(juce::AudioProcessor& processor) : processor_(processor)
{
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) throw std::runtime_error("cannot create render stop event");
    // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION is supported on recent Windows 10.
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, 2, TIMER_ALL_ACCESS);
    if (!timer_) timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (!timer_)
    {
        CloseHandle(static_cast<HANDLE>(stopEvent_));
        throw std::runtime_error("cannot create render timer");
    }
}
PluginRender::~PluginRender()
{
    stop();
    CloseHandle(static_cast<HANDLE>(timer_));
    CloseHandle(static_cast<HANDLE>(stopEvent_));
}
void PluginRender::start()
{
    if (thread_.joinable()) throw std::logic_error("render already started");
    ResetEvent(static_cast<HANDLE>(stopEvent_));
    stopping_ = false;
    failed_ = false;
    state_ = 0;
    thread_ = std::thread(&PluginRender::run, this);
}
void PluginRender::stop()
{
    stopping_ = true;
    SetEvent(static_cast<HANDLE>(stopEvent_));
    if (thread_.joinable()) thread_.join();
}
void PluginRender::requestSuspend() noexcept
{
    int running = 0;
    state_.compare_exchange_strong(running, 1);
}
bool PluginRender::suspended() const noexcept { return state_.load() == 2; }
void PluginRender::resume() noexcept { state_ = 0; }

void PluginRender::run() noexcept
{
    const HANDLE handles[]{static_cast<HANDLE>(stopEvent_), static_cast<HANDLE>(timer_)};
    juce::AudioBuffer<float> audio(std::max(2, std::max(processor_.getTotalNumInputChannels(),
                                                        processor_.getTotalNumOutputChannels())), blockSize);
    juce::MidiBuffer midi;
    using clock = std::chrono::steady_clock;
    const auto period = std::chrono::duration_cast<clock::duration>(
        std::chrono::duration<double>(blockSize / sampleRate));
    auto next = clock::now();
    while (!stopping_)
    {
        int requested = 1;
        state_.compare_exchange_strong(requested, 2);
        if (state_.load() == 0)
        {
            audio.clear();
            midi.clear();
            processor_.processBlock(audio, midi);
            ++blocks_;
        }
        next += period;
        const auto now = clock::now();
        if (next < now) next = now + period;
        auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(next - now).count() / 100;
        LARGE_INTEGER due;
        due.QuadPart = -std::max<std::int64_t>(1, ticks);
        if (!SetWaitableTimer(static_cast<HANDLE>(timer_), &due, 0, nullptr, nullptr, FALSE))
        { failed_ = true; break; }
        const auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0) break;
        if (result != WAIT_OBJECT_0 + 1) { failed_ = true; break; }
    }
}
}
