#pragma once

#include <atomic>
#include <cstdint>

namespace humming
{
class FailureQuitGate
{
public:
    bool reportFailure() noexcept
    {
        return (state_.fetch_or(failed) & committed) == 0;
    }

    bool commitNormalQuit() noexcept
    {
        std::uint32_t expected = 0;
        return state_.compare_exchange_strong(expected, committed);
    }

    bool commitConfirmedFailureQuit() noexcept
    {
        std::uint32_t expected = failed;
        return state_.compare_exchange_strong(expected, failed | committed);
    }

    bool failureReported() const noexcept { return (state_.load() & failed) != 0; }
    bool quitCommitted() const noexcept { return (state_.load() & committed) != 0; }

private:
    static constexpr std::uint32_t failed = 1, committed = 2;
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
    std::atomic<std::uint32_t> state_{0};
};
}
