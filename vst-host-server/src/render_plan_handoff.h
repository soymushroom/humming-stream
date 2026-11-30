#pragma once

#include "realtime_midi.h"

#include <atomic>
#include <memory>

namespace humming
{
// One control-thread producer and one render-thread consumer. Release only
// after RealtimeMidi has detached or replaced the plan. Destruction stays on the producer.
class RenderPlanHandoff
{
public:
    explicit RenderPlanHandoff(std::size_t maxEvents) : maxEvents_(maxEvents) {}
    RenderPlanHandoff(const RenderPlanHandoff&) = delete;
    RenderPlanHandoff& operator=(const RenderPlanHandoff&) = delete;

    bool publish(std::unique_ptr<MidiRenderPlan>& plan) noexcept
    {
        if (!plan || plan->eventCount() > maxEvents_) return false;
        for (auto& slot : slots_)
            if (slot.state.load(std::memory_order_acquire) == ready) return false;
        for (auto& slot : slots_)
            if (slot.state.load(std::memory_order_acquire) == free)
            {
                slot.plan = std::move(plan);
                slot.state.store(ready, std::memory_order_release);
                return true;
            }
        return false;
    }
    struct View { const MidiRenderPlan* plan = nullptr; unsigned slot = 0; };
    View take() noexcept
    {
        for (unsigned i = 0; i < slots_.size(); ++i)
            if (slots_[i].state.load(std::memory_order_acquire) == ready)
            {
                slots_[i].state.store(owned, std::memory_order_release);
                return {slots_[i].plan.get(), i};
            }
        return {};
    }
    void release(View view) noexcept { slots_[view.slot].state.store(free, std::memory_order_release); }

private:
    static constexpr unsigned free = 0, ready = 1, owned = 2;
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    struct Slot { std::atomic<unsigned> state{free}; std::unique_ptr<MidiRenderPlan> plan; };
    std::array<Slot, 2> slots_;
    std::size_t maxEvents_;
};
}
