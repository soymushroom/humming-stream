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
    // Single audio caller. A successful call can consume fewer than requested
    // frames at a window boundary, or zero when delivering cleanup. False
    // consumes nothing and output must be ignored.
    bool render(std::uint32_t frames, std::span<RenderMidiEvent> output,
                std::size_t& written, std::uint32_t& consumed) noexcept;
    // Control thread: after stop, keep invoking render until this is true.
    bool shutdownReady();
    std::string lastError() const;

private:
    void run() noexcept;
    bool service();
    void captureVoiceDurations();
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
    std::atomic<bool> wake_{false}, closing_{false};
    mutable std::mutex errorMutex_;
    std::string error_;
    std::thread worker_;
};
}
