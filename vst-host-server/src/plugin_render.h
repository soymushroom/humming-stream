#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <thread>
#include "playback_runtime.h"
#include "failure_quit_gate.h"
#include "render_observer.h"

namespace humming
{
// The message thread owns the processor and may access its state only while
// the render thread has acknowledged suspension.
class PluginRender
{
public:
    static constexpr int blockSize = 512;
    static constexpr double sampleRate = 48000.0;
    explicit PluginRender(juce::AudioProcessor& processor, PlaybackRuntime* playback = nullptr,
                          RenderObserver* observer = nullptr);
    ~PluginRender();
    void start();
    void stop();
    void requestSuspend() noexcept;
    bool suspended() const noexcept;
    bool failed() const noexcept { return quitGate_.failureReported(); }
    bool usesPlayback(const PlaybackRuntime* playback) const noexcept { return playback_ == playback; }
    FailureQuitGate& failureQuitGate() noexcept { return quitGate_; }
    void resume() noexcept;
    std::uint64_t blocks() const noexcept { return blocks_.load(); }
    std::uint64_t refusedBlocks() const noexcept { return refused_.load(); }

private:
    void run() noexcept;
    void runImpl();
    void reportFailure() noexcept;
    juce::AudioProcessor& processor_;
    PlaybackRuntime* playback_;
    RenderObserver* observer_;
    juce::AudioBuffer<float> segment_;
    std::vector<MidiAction> initialization_;
    std::atomic<int> state_{0};
    std::atomic<bool> stopping_{false};
    FailureQuitGate localQuitGate_;
    FailureQuitGate& quitGate_;
    std::atomic<std::uint64_t> blocks_{0};
    std::atomic<std::uint64_t> refused_{0};
    std::thread thread_;
    void* stopEvent_ = nullptr;
    void* timer_ = nullptr;
};
}
