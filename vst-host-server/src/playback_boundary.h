#pragma once

#include "score_commands.h"
#include "score_playback_control.h"

#include <array>
#include <atomic>
#include <mutex>

namespace humming
{
struct PlaybackNotice
{
    PlaybackState state;
    bool endNotes;
    bool restoreNotes;
};

// Command-thread producer, render-thread consumer. Position acknowledgements
// must be made off-thread at a host-established render-block fence.
class ScorePlaybackBoundary : public PlaybackBoundary
{
public:
    explicit ScorePlaybackBoundary(ScoreStream& stream);
    std::unique_ptr<PlaybackLease> acquireEditLease() override;
    PlaybackStatus status() override;
    void start(const ScorePosition&) override;
    void pause() override;
    void resume() override;
    void stop() override;
    void skip(SkipDirection, std::size_t) override;
    ScorePosition nextUnrenderedPosition() override;
    void scoreChanged() noexcept override;

    void acknowledgeNextUnrendered(const ScorePosition& position);
    void reachedEnd();
    bool notifyAppended(const ScorePosition& firstNewPosition);
    bool takeNotice(PlaybackNotice& notice) noexcept;
    bool takeScoreChange() noexcept { return changed_.exchange(false, std::memory_order_acq_rel); }

private:
    bool room() const noexcept;
    void publish(PlaybackEffects effects) noexcept;
    ScorePlaybackControl control_;
    std::mutex mutex_;
    static constexpr std::uint32_t capacity = 32;
    std::array<PlaybackNotice, capacity> notices_{};
    std::atomic<std::uint32_t> write_{0}, read_{0};
    std::atomic<bool> changed_{false};
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);
};
}
