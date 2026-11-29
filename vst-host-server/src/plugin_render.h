#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <thread>

namespace humming
{
// The message thread owns the processor and may access its state only while
// the render thread has acknowledged suspension.
class PluginRender
{
public:
    static constexpr int blockSize = 512;
    static constexpr double sampleRate = 48000.0;
    explicit PluginRender(juce::AudioProcessor& processor);
    ~PluginRender();
    void start();
    void stop();
    void requestSuspend() noexcept;
    bool suspended() const noexcept;
    bool failed() const noexcept { return failed_.load(); }
    void resume() noexcept;
    std::uint64_t blocks() const noexcept { return blocks_.load(); }

private:
    void run() noexcept;
    juce::AudioProcessor& processor_;
    std::atomic<int> state_{0};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> failed_{false};
    std::atomic<std::uint64_t> blocks_{0};
    std::thread thread_;
    void* stopEvent_ = nullptr;
    void* timer_ = nullptr;
};
}
