#pragma once

#include "score_commands.h"
#include "score_playback_control.h"
#include "render_fence.h"
#include "tempo_timeline.h"
#include "failure_quit_gate.h"
#include "capture_gate.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <tuple>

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
    ScorePlaybackBoundary(ScoreStream& stream, RenderFence& fence);
    std::unique_ptr<PlaybackLease> acquireEditLease() override;
    std::unique_ptr<PlaybackLease> acquireStopLease() override;
    std::unique_ptr<PlaybackLease> acquireStatusLease() override;
    PlaybackStatus status() override;
    std::string errorMessage() const;
    void notifyHostFailure() noexcept { failureGate_.reportFailure(); }
    void start(const ScorePosition&) override;
    void pause() override;
    void resume() override;
    void stop() override;
    void requestStop() override;
    void skip(SkipDirection, std::size_t) override;
    void seek(const ScorePosition&) override;
    ScorePosition nextUnrenderedPosition() override;
    std::int64_t setPlaybackTempo(double bpm, std::int64_t expectedRevision) override;
    void validatePlaybackTempo(double bpm, std::int64_t expectedRevision) override;
    void beforeScoreChange() override;
    void scoreChanged() noexcept override;
    bool canDeleteMeasures() override;
    void scoreMeasuresDeleted(const std::vector<std::string>& ids, std::optional<ScorePosition> position,
                              std::optional<ScorePosition> statusPosition,
                              std::optional<ScorePosition> lastExistingPosition,
                              std::optional<ScorePosition> waitingNextPosition) noexcept override;
    void scoreAppended(ScorePosition) noexcept override;

    void acknowledgeNextUnrendered(const ScorePosition& position);
    void reachedEnd();
    bool notifyAppended(const ScorePosition& firstNewPosition);
    // Worker only after a score-change notification: compare the actual
    // successor of the exhausted tail, not the type of the last command.
    bool detectAppended();
    std::optional<NavigationResult> findAppended();
    // Called after the render maintenance callback installed the candidate.
    // Stale candidates leave the transport suspended and waiting.
    bool completeAppended(const ReadAhead& snapshot, const ScorePosition& first,
                          std::int64_t sampleRate, std::uint64_t preRollSamples = 0);
    // Worker only after retiming waiting voices and invalidating stale plans.
    bool completeWaitingTempo(std::int64_t revision);
    bool takeNotice(PlaybackNotice& notice) noexcept;
    bool takeScoreChange() noexcept { return changed_.exchange(false, std::memory_order_acq_rel); }

    // Worker only, after the corresponding plan has been installed through a
    // render maintenance callback. Resumes blocks only for the current revision.
    void configureClock(const ReadAhead& snapshot, const ScorePosition& origin,
                        std::int64_t sampleRate, std::uint64_t preRollSamples);

private:
    friend class PlaybackRuntime;
    // Metadata leases serialize control without taking ownership from audio.
    std::unique_ptr<PlaybackLease> acquireMetadataLease();
    // Mutating worker paths only (install, cleanup, failure, explicit stop).
    std::unique_ptr<PlaybackLease> acquireWorkerLease();
    void synchronizeClock();
    void retireClockLocked();
    void configureClockLocked(const ReadAhead&, const ScorePosition&, std::int64_t, std::uint64_t,
                              const std::string& samplePhase = "0/1");
    void failLocked(const ScoreError&);
    void recordWarnings(const std::vector<ScoreError>&);
    void reachedEndLocked();
    bool completeAppendedLocked(const ReadAhead&, const ScorePosition&, std::int64_t, std::uint64_t,
                                const std::string& samplePhase = "0/1");
    bool room() const noexcept;
    void publish(PlaybackEffects effects) noexcept;
    ScorePlaybackControl control_;
    ScoreStream& stream_;
    RenderFence* fence_ = nullptr;
    std::shared_ptr<TempoTimeline> clock_;
    std::shared_ptr<TempoTimeline> retiredClock_;
    ScorePosition clockOrigin_;
    ScorePosition retiredClockOrigin_;
    std::string clockLastMeasure_;
    std::optional<std::string> waitingTail_;
    bool detachedWaiting_ = false;
    std::optional<ScorePosition> waitingResumePosition_;
    bool waitingSkipCleanup_ = false;
    std::optional<ScorePosition> pendingSeekValidation_;
    std::optional<ScorePosition> selectedSeekPosition_;
    std::optional<ScorePosition> initialAppend_;
    std::optional<std::string> deletionStartedFallback_;
    std::optional<ScorePosition> deletionConfirmedFallback_;
    std::function<void()> beforeChange_;
    std::function<void(double, std::int64_t)> validateTempo_;
    std::function<void(const std::vector<std::string>&)> afterDeletion_;
    std::function<void()> synchronizePlan_;
    std::function<void()> prepareTailEdit_;
    std::function<void()> enqueueStop_;
    CaptureGate* captureGate_ = nullptr;
    std::optional<ScoreError> lastError_;
    std::vector<PlaybackStatus::Warning> warningHistory_;
    std::set<std::tuple<std::int64_t, std::string, std::string, std::string, std::size_t>> currentPlaybackWarnings_;
    std::uint64_t nextWarningId_ = 1;
    static constexpr std::size_t warningHistoryCapacity = 32;
    bool clearErrorOnStop_ = false;
    bool confirmedPositionEnabled_ = false;
    bool pausedSeekPosition_ = false;
    std::optional<ScorePosition> confirmedPosition_;
    std::uint64_t preRoll_ = 0;
    std::uint64_t clockEpoch_ = 0, clockSyncedSamples_ = 0, clockConfirmedSamples_ = 0;
    std::uint64_t retiredEpoch_ = 0, retiredPreRoll_ = 0, retiredConfirmedSamples_ = 0;
    mutable std::mutex mutex_;
    static constexpr std::uint32_t capacity = 32;
    std::array<PlaybackNotice, capacity> notices_{};
    std::atomic<std::uint32_t> write_{0}, read_{0};
    std::atomic<bool> changed_{false};
    FailureQuitGate failureGate_;
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<PlaybackState> renderState_{PlaybackState::Stopped};
    std::atomic<PlaybackState> reportedState_{PlaybackState::WaitingForData};
    std::atomic<bool> stopSettled_{true};
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<PlaybackState>::is_always_lock_free);
};
}
