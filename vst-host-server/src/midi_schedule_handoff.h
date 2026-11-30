#pragma once

#include "midi_schedule.h"

#include <array>
#include <atomic>
#include <memory>

namespace humming
{
// One control-thread producer and one render-thread consumer. Destruction and
// replacement of schedules happen only on the producer or after both stop.
class MidiScheduleHandoff
{
public:
    explicit MidiScheduleHandoff(std::size_t maxEvents) : maxEvents_(maxEvents) {}
    MidiScheduleHandoff(const MidiScheduleHandoff&) = delete;
    MidiScheduleHandoff& operator=(const MidiScheduleHandoff&) = delete;

    // On failure ownership remains with the producer. At most one is queued.
    bool publish(std::unique_ptr<MidiSchedule>& schedule) noexcept
    {
        if (!schedule || schedule->events().size() > maxEvents_) return false;
        for (auto& slot : slots_)
            if (slot.state.load(std::memory_order_acquire) == ready) return false;
        for (auto& slot : slots_)
            if (slot.state.load(std::memory_order_acquire) == free)
            {
                slot.schedule = std::move(schedule);
                slot.state.store(ready, std::memory_order_release);
                return true;
            }
        return false;
    }

    struct View { const MidiSchedule* schedule = nullptr; unsigned slot = 0; };

    View take() noexcept
    {
        for (unsigned i = 0; i < slots_.size(); ++i)
            if (slots_[i].state.load(std::memory_order_acquire) == ready)
            {
                slots_[i].state.store(owned, std::memory_order_release);
                return {slots_[i].schedule.get(), i};
            }
        return {};
    }

    // The consumer must stop using the view before release; it must release
    // exactly once and only views obtained from this handoff.
    void release(View view) noexcept
    {
        slots_[view.slot].state.store(free, std::memory_order_release);
    }

private:
    static constexpr unsigned free = 0, ready = 1, owned = 2;
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    struct Slot
    {
        std::atomic<unsigned> state{free};
        std::unique_ptr<MidiSchedule> schedule;
    };
    std::array<Slot, 2> slots_;
    std::size_t maxEvents_;
};
}
