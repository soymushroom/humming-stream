#pragma once

#include "playback_boundary.h"
#include "score_playback_plan.h"

#include <atomic>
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
};

// Host composition boundary. The caller supplies the profile; no target values
// are inferred. ScoreStream must use the same profile's notation capabilities.
class PlaybackRuntime
{
public:
    PlaybackRuntime(ScoreStream& stream, PlaybackRuntimeOptions options, PluginStateService* pluginState = nullptr);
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
    // A failed plugin block cannot be acknowledged or retried safely.
    void notifyHostFailure() noexcept;
    // Control thread: after stop, keep invoking render until this is true.
    bool shutdownReady();
    std::string lastError() const;

private:
    void run() noexcept;
    bool service();
    void captureVoiceDurations();
    void updateConfirmedPosition();
    void updateConfirmedPositionLocked();
    struct CapturedVoice { int channel; int note; std::string beats; };

    ScoreStream& stream_;
    HummingbirdMidi converter_;
    PlaybackRuntimeOptions options_;
    RenderFence fence_;
    ScorePlaybackBoundary boundary_;
    ScoreCommands commands_;
    RealtimeMidi renderer_;
    std::unique_ptr<PreparedScorePlan> active_;
    std::array<RenderMidiEvent, 16 * 128 + RealtimeVoices::capacity * 4> cleanup_{};
    std::size_t cleanupCount_ = 0;
    double waitingBpm_ = 0;
    bool captured_ = false;
    std::int64_t capturedRevision_ = 0;
    std::vector<CapturedVoice> capturedVoices_;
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
    bool hostFailurePublished_ = false;
    std::thread worker_;
};
}
