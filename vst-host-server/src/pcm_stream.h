#pragma once

#include "render_observer.h"
#include <array>
#include <atomic>
#include <cstdint>

namespace humming
{
class PcmQueue final : public RenderObserver
{
public:
    static_assert(std::atomic<unsigned>::is_always_lock_free &&
                  std::atomic<std::uint64_t>::is_always_lock_free);
    static constexpr std::size_t capacity = 16;
    static constexpr std::size_t frames = 512;
    static constexpr std::size_t bytes = 8 + frames * 2 * sizeof(float);
    struct Block
    {
        std::uint64_t position = 0, generation = 0;
        std::array<float, frames * 2> samples{};
    };
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override;
    void subscribe(std::uint64_t generation) noexcept { generation_.store(generation); }
    bool pop(Block& block) noexcept;
    std::uint32_t sequence() const noexcept { return sequence_.load(); }
    void waitForBlock(std::uint32_t seen, unsigned timeoutMs) noexcept;
    std::uint64_t dropped() const noexcept { return dropped_.load(); }
    static std::array<char, bytes> encode(const Block& block) noexcept;
private:
    enum : unsigned { free, writing, ready, reading };
    struct Slot
    {
        std::atomic<unsigned> state{free};
        std::atomic<std::uint64_t> position{0};
        Block block;
    };
    std::array<Slot, capacity> slots_{};
    std::atomic<std::uint64_t> generation_{0}, dropped_{0};
    std::atomic<std::uint32_t> sequence_{0};
    std::uint64_t position_ = 0;
};
}
