#pragma once

#include "playback_boundary.h"
#include "score_playback_plan.h"
#include "capture_gate.h"

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

namespace humming
{
struct PlaybackRuntimeOptions
{
    HummingbirdProfile profile;
    std::int64_t sampleRate;
    std::int64_t preRollSamples;
    std::size_t maxMeasures;
    std::size_t maxEvents;
    // Called on the worker, outside playback locks, before continuation work.
    std::function<void()> beforeContinuationRead;
    std::function<void()> beforeContinuationPublish;
    // Worker test seam after publication, while its reconciliation lease is held.
    std::function<void()> afterContinuationPublish;
    // Worker test seam inside best-effort failure-time receipt confirmation.
    std::function<void()> beforeFailureConfirmation;
};
enum class SaveReadiness { notStopped, notSettled, unavailable, ready };

// Host composition boundary. The caller supplies the profile; no target values
// are inferred. ScoreStream must use the same profile's notation capabilities.
// While this runtime exists, score and tempo writes must go through commands():
// bypassing it would bypass edit guards and continuation generation changes.
class PlaybackRuntime
{
public:
    PlaybackRuntime(ScoreStream& stream, PlaybackRuntimeOptions options, PluginStateService* pluginState = nullptr,
                    CaptureGate* captureGate = nullptr);
    ~PlaybackRuntime();
    PlaybackRuntime(const PlaybackRuntime&) = delete;
    PlaybackRuntime& operator=(const PlaybackRuntime&) = delete;

    ScoreCommands& commands() noexcept { return commands_; }
    std::vector<MidiAction> initialization() const { return converter_.initialization(); }
    // Single audio caller. A successful call returns a receipt for the entire
    // plugin block. The same audio caller acknowledges it only after passing
    // the whole MIDI batch to processBlock and that call returns normally.
    // This does not imply that plugin tails have become silent.
    // Until then no later block or cleanup may be processed.
    bool render(std::uint32_t frames, std::span<RenderMidiEvent> output,
                std::size_t& written, std::uint32_t& consumed, std::uint64_t& receipt) noexcept;
    void acknowledgeProcessed(std::uint64_t receipt) noexcept;
    // Audio caller only, before acknowledging the current receipt.
    bool confirmsStop(std::uint64_t receipt) const noexcept;
    // The host instance can no longer confirm MIDI processing. This is terminal
    // for this runtime instance; an outstanding receipt is not acknowledged.
    void notifyHostFailure() noexcept;
    FailureQuitGate& failureQuitGate() noexcept { return boundary_.failureGate_; }
    // Control thread: after stop, keep invoking render until this is true.
    bool shutdownReady();
    SaveReadiness saveReadiness(bool requireFinishedBlock = true);
    SaveReadiness stopSaveRejection() const noexcept;
    CaptureGate* captureGate() const noexcept { return captureGate_; }
    std::string lastError() const;

private:
    struct ContinuousSlot
    {
        std::unique_ptr<PreparedScorePlan> plan;
        std::unique_ptr<TempoTimeline> clock;
        std::shared_ptr<const ReadAhead> snapshot;
        ScorePosition origin;
        std::optional<ScorePosition> next;
        std::string nextPhase;
        std::optional<ScorePosition> endPosition;
        std::string endGuard;
        std::uint64_t length;
        std::uint64_t generation;
        std::uint64_t epoch;
        std::vector<ScoreError> warnings;
    };
    std::unique_ptr<ContinuousSlot> buildContinuousSlot(const ScorePosition&, const std::string&,
                                                         PlanMode, std::int64_t, std::uint64_t,
                                                         const std::optional<std::string>&, double);
    void run() noexcept;
    bool service(std::uint64_t& attempted);
    void servicePendingStop();
    void captureVoiceDurations();
    std::string waitingEndPhase(const VoiceRetime& voice) const;
    void updateConfirmedPosition();
    void updateConfirmedPositionLocked(bool synchronizeControl = true);
    void confirmBeforeFailureLocked() noexcept;
    void confirmProgressLocked(std::uint64_t epoch, std::uint64_t generation, std::uint64_t samples,
                               bool synchronizeControl = true);
    void reconcileContinuous();
    void reconcileTail(bool force = false);
    void reconcileTailMetadata();
    bool serviceContinuous(std::uint64_t& attempted);
    void discardContinuousSlot();
    void configureContinuousRender(std::uint64_t length);
    struct CapturedVoice { int channel; int note; std::string beats; std::optional<std::string> sourceMeasureId; };

    ScoreStream& stream_;
    HummingbirdMidi converter_;
    PlaybackRuntimeOptions options_;
    RenderFence fence_;
    ScorePlaybackBoundary boundary_;
    ScoreCommands commands_;
    RealtimeMidi renderer_;
    std::unique_ptr<PreparedScorePlan> active_;
    std::unique_ptr<ContinuousSlot> readySlot_;
    // Worker publishes immutable slots; audio returns ownership after attach.
    // Moving their unique_ptrs never moves the attached plans themselves.
    static_assert(std::atomic<ContinuousSlot*>::is_always_lock_free);
    std::atomic<ContinuousSlot*> publishedSlot_{nullptr}, switchedSlot_{nullptr};
    std::optional<ScorePosition> continuousNext_;
    std::string continuousNextPhase_;
    std::optional<ScorePosition> continuousEndPosition_;
    std::string continuousEndGuard_;
    std::uint64_t continuousLength_ = 0;
    bool continuousActive_ = false;
    std::atomic<bool> continuousFailed_{false};
    std::atomic<bool> needsContinuousRead_{false};
    // Audio-owned except during explicit command/installation fences.
    std::uint64_t renderEpoch_ = 0;
    bool renderContinuous_ = false, renderHasNext_ = false, renderTrackTail_ = false;
    std::uint64_t tailSamples_ = 0;
    std::atomic<std::uint64_t> tailReachedEpoch_{0};
    std::uint64_t pendingTailEpoch_ = 0;
    bool tailCapturePending_ = false;
    std::array<RenderMidiEvent, 16 * 128 + RealtimeVoices::capacity * 4> cleanup_{};
    std::size_t cleanupCount_ = 0;
    double waitingBpm_ = 0;
    std::string waitingSamplePhase_ = "0/1";
    std::map<std::pair<int, int>, std::string> waitingEndPhases_;
    std::string waitingPendingEndPhase_;
    std::optional<std::pair<int, int>> waitingPendingKey_;
    std::optional<std::string> waitingPendingSource_;
    bool cancelWaitingPending_ = false;
    bool captured_ = false;
    std::int64_t capturedRevision_ = 0;
    std::string capturedSamplePhase_ = "0/1";
    std::vector<CapturedVoice> capturedVoices_;
    std::vector<CapturedVoice> capturedWaitingVoices_;
    std::optional<CapturedVoice> capturedPending_;
    std::uint64_t serviced_ = 0;
    std::uint64_t nextReceipt_ = 1;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<std::uint64_t> inFlight_{0};
    std::atomic<bool> wakeAfterAck_{false};
    std::atomic<bool> clockAfterAck_{false}, clockDirty_{false};
    std::atomic<std::uint64_t> stopBarrier_{0}, confirmedStop_{0};
    std::uint64_t pendingStop_ = 0;
    std::uint64_t pendingEpoch_ = 0, pendingGeneration_ = 0, pendingSamples_ = 0;
    std::atomic<std::uint64_t> progressSequence_{0}, progressEpoch_{0},
        progressGeneration_{0}, progressSamples_{0};
    std::atomic<bool> wake_{false}, closing_{false};
    CaptureGate* captureGate_ = nullptr;
    std::optional<CaptureGate::Stop> pendingStopToken_;
    bool stopApplied_ = false;
    bool hostFailurePublished_ = false;
    std::thread worker_;
};
}
