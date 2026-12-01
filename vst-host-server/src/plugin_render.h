#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <thread>
#include "playback_runtime.h"
#include "plugin_silence.h"
#include "failure_quit_gate.h"

namespace humming
{
// Invoked on the render thread; implementations must never block or retain audio.
class RenderObserver
{
public:
    virtual ~RenderObserver() = default;
    virtual void rendered(const juce::AudioBuffer<float>& audio) noexcept = 0;
};

// The message thread owns the processor and may access its state only while
// the render thread has acknowledged suspension.
class PluginRender : private juce::AudioProcessorListener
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
    // Audio observation only; save acceptance also needs transport, queued
    // MIDI, mutation and render-fence checks.
    bool observedSilent() const noexcept { return !failed() && silence_.silent(); }
    void invalidateSilence() noexcept { silence_.invalidate(); }

private:
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override { invalidateSilence(); }
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails&) override { invalidateSilence(); }
    void run() noexcept;
    void runImpl();
    void reportFailure() noexcept;
    juce::AudioProcessor& processor_;
    PlaybackRuntime* playback_;
    RenderObserver* observer_;
    std::vector<MidiAction> initialization_;
    std::atomic<int> state_{0};
    std::atomic<bool> stopping_{false};
    FailureQuitGate localQuitGate_;
    FailureQuitGate& quitGate_;
    std::atomic<std::uint64_t> blocks_{0};
    std::atomic<std::uint64_t> refused_{0};
    PluginSilence silence_;
    std::thread thread_;
    void* stopEvent_ = nullptr;
    void* timer_ = nullptr;
};
}
