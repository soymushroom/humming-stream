#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>
#include <cmath>
#include <cstdint>

namespace humming
{
class PluginSilence
{
public:
    static constexpr std::uint64_t requiredBlocks = 94;

    void invalidate() noexcept
    {
        auto current = state_.load(std::memory_order_relaxed);
        while (!state_.compare_exchange_weak(current, nextGeneration(current),
                                              std::memory_order_release, std::memory_order_relaxed)) {}
    }

    std::uint64_t beginBlock() const noexcept { return state_.load(std::memory_order_acquire); }

    void observe(const juce::AudioBuffer<float>& audio, int outputChannels, bool hasMidi,
                 std::uint64_t current) noexcept
    {
        bool silent = !hasMidi && outputChannels > 0 && outputChannels <= audio.getNumChannels() &&
                      audio.getNumSamples() == 512;
        for (int channel = 0; silent && channel < outputChannels; ++channel)
        {
            const auto* samples = audio.getReadPointer(channel);
            for (int i = 0; i < audio.getNumSamples(); ++i)
                if (!std::isfinite(samples[i]) || samples[i] != 0.0f) { silent = false; break; }
        }
        // An invalidation during processing or observation discards this block.
        const auto count = current & countMask;
        const auto next = silent ? (count < requiredBlocks ? current + 1 : current)
                                 : nextGeneration(current);
        state_.compare_exchange_strong(current, next, std::memory_order_release, std::memory_order_relaxed);
    }

    bool silent() const noexcept
    {
        return (state_.load(std::memory_order_acquire) & countMask) >= requiredBlocks;
    }

private:
    static constexpr std::uint64_t countMask = 255;
    static constexpr std::uint64_t nextGeneration(std::uint64_t value) noexcept
    {
        return (value & ~countMask) + countMask + 1;
    }
    std::atomic<std::uint64_t> state_{0};
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
};
}
