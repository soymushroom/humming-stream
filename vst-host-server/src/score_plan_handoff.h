#pragma once

#include "score_playback_plan.h"

#include <atomic>

namespace humming
{
// One worker producer, one render consumer. Release a view only after its
// plan is detached or replaced. Destruction occurs on the worker.
class ScorePlanHandoff
{
public:
    explicit ScorePlanHandoff(std::size_t maxEvents) : maxEvents_(maxEvents) {}
    ScorePlanHandoff(const ScorePlanHandoff&) = delete;
    ScorePlanHandoff& operator=(const ScorePlanHandoff&) = delete;
    bool publish(std::unique_ptr<PreparedScorePlan>& plan) noexcept
    {
        if (!plan || !plan->plan || plan->plan->eventCount() > maxEvents_ ||
            plan->retimes.size() > RealtimeVoices::capacity) return false;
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
    struct View { const PreparedScorePlan* plan = nullptr; unsigned slot = 0; };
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
    bool release(View view) noexcept
    {
        if (!view.plan || view.slot >= slots_.size() ||
            slots_[view.slot].state.load(std::memory_order_acquire) != owned ||
            slots_[view.slot].plan.get() != view.plan) return false;
        slots_[view.slot].state.store(free, std::memory_order_release);
        return true;
    }
private:
    static constexpr unsigned free = 0, ready = 1, owned = 2;
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    struct Slot { std::atomic<unsigned> state{free}; std::unique_ptr<PreparedScorePlan> plan; };
    std::array<Slot, 2> slots_;
    std::size_t maxEvents_;
};
}
