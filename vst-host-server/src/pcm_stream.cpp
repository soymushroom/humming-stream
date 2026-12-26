#include "pcm_stream.h"
#include <bit>
#include <limits>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#pragma comment(lib, "Synchronization.lib")
namespace humming
{
void PcmQueue::rendered(const juce::AudioBuffer<float>& audio) noexcept
{
    const auto position = position_;
    position_ += frames;
    const auto generation = generation_.load();
    if (!generation) return;

    Slot* selected = nullptr;
    for (std::size_t attempt = 0; attempt <= capacity && !selected; ++attempt)
    {
        for (auto& slot : slots_)
        {
            unsigned expected = free;
            if (slot.state.compare_exchange_strong(expected, writing))
            { selected = &slot; break; }
        }
        if (selected) break;
        std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
        Slot* candidate = nullptr;
        for (auto& slot : slots_)
        {
            if (slot.state.load() != ready) continue;
            const auto position = slot.position.load();
            if (position < oldest) { oldest = position; candidate = &slot; }
        }
        if (!candidate) continue;
        unsigned expected = ready;
        if (candidate->state.compare_exchange_strong(expected, writing))
        { selected = candidate; ++dropped_; }
    }
    if (!selected) { ++dropped_; return; }
    selected->block.position = position;
    selected->block.generation = generation;
    for (std::size_t i = 0; i < frames; ++i)
    {
        selected->block.samples[2 * i] = audio.getSample(0, static_cast<int>(i));
        selected->block.samples[2 * i + 1] = audio.getSample(1, static_cast<int>(i));
    }
    selected->position.store(position);
    selected->state.store(ready);
    sequence_.fetch_add(1);
    WakeByAddressSingle(&sequence_);
}

void PcmQueue::waitForBlock(std::uint32_t seen, unsigned timeoutMs) noexcept
{
    WaitOnAddress(&sequence_, &seen, sizeof(seen), timeoutMs);
}

bool PcmQueue::pop(Block& block) noexcept
{
    for (;;)
    {
        std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
        Slot* candidate = nullptr;
        for (auto& slot : slots_)
        {
            if (slot.state.load() != ready) continue;
            const auto position = slot.position.load();
            if (position < oldest) { oldest = position; candidate = &slot; }
        }
        if (!candidate) return false;
        unsigned expected = ready;
        if (!candidate->state.compare_exchange_strong(expected, reading)) continue;
        if (candidate->position.load() != oldest)
        { candidate->state.store(ready); continue; }
        // The producer may publish an older slot after the initial scan passed
        // it, then publish this candidate before the scan reached it.
        bool earlierReady = false;
        for (auto& slot : slots_)
            if (&slot != candidate && slot.state.load() == ready && slot.position.load() < oldest)
            { earlierReady = true; break; }
        if (earlierReady) { candidate->state.store(ready); continue; }
        block = candidate->block;
        candidate->state.store(free);
        return true;
    }
}

std::array<char, PcmQueue::bytes> PcmQueue::encode(const Block& block) noexcept
{
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    std::array<char, bytes> result{};
    for (unsigned i = 0; i < 8; ++i)
        result[i] = static_cast<char>((block.position >> (8 * i)) & 0xff);
    for (std::size_t i = 0; i < block.samples.size(); ++i)
    {
        const auto bits = std::bit_cast<std::uint32_t>(block.samples[i]);
        for (unsigned j = 0; j < 4; ++j)
            result[8 + 4 * i + j] = static_cast<char>((bits >> (8 * j)) & 0xff);
    }
    return result;
}
}
