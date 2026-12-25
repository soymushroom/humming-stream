#pragma once

#include "playback_state.h"
#include "held_notes.h"
#include "score_stream.h"

namespace humming
{
// Control-thread prototype. All score writers and all calls to this object
// must be serialized by one owner. It must never be called by the render thread.
// The owner must execute returned MIDI effects and publish snapshots itself.
class ScorePlaybackControl
{
public:
    explicit ScorePlaybackControl(ScoreStream& stream) : stream_(stream) {}
    PlaybackState state() const noexcept { return state_.state(); }
    const std::optional<ScorePosition>& position() const noexcept { return state_.position(); }
    EditGuard editGuard() const;

    PlaybackEffects start(const ScorePosition& position);
    PlaybackEffects seek(const ScorePosition& position);
    bool pause() noexcept { return state_.pause(); }
    bool resume(PlaybackEffects& effects) noexcept { return state_.resume(effects); }
    PlaybackEffects stop();
    PlaybackEffects failStop(std::optional<ScorePosition> position);
    void resetDeletedPosition(std::optional<ScorePosition> position) noexcept { state_.stop(std::move(position)); }
    void relocateWaiting(std::optional<ScorePosition> position) noexcept { state_.relocate(std::move(position)); }
    void resetStartedThrough(std::optional<std::string> id) noexcept { startedThrough_ = std::move(id); }
    void removeDeletedStartedThrough(const std::vector<std::string>& ids,
                                     std::optional<std::string> fallback) noexcept;
    PlaybackEffects skip(SkipDirection direction, std::size_t count, bool* clamped = nullptr);
    // Called off-thread after receiving an acknowledged next-unrendered position.
    void acknowledgeNextUnrendered(const ScorePosition& position);
    void acknowledgeRenderBoundary(const ScorePosition& position, const std::string& lastRenderedMeasure);
    void reachedEnd() noexcept { state_.reachedEnd(); }
    bool appended(const ScorePosition& firstNewPosition);
    BatchResult applyScoreBatch(const std::vector<ScoreOperation>& operations, std::int64_t expectedRevision);
    std::int64_t setPlaybackTempo(double bpm, std::int64_t expectedRevision);
    double currentTempo() const noexcept { return currentTempo_; }
    void observeTempo(double bpm) noexcept { currentTempo_ = bpm; }
    std::shared_ptr<const ReadAhead> readAhead(std::size_t count);
    HeldNotes heldNotes(std::size_t maxActiveNotes);

private:
    friend class PlaybackRuntime;
    void acknowledgeValidatedBoundary(const ScorePosition& position, const std::string& startedThrough);
    void validatePosition(const ScorePosition& position);
    void rememberStarted(const std::string& measureId);
    ScoreStream& stream_;
    PlaybackStateMachine state_;
    std::optional<std::string> startedThrough_;
    double currentTempo_ = 120.0;
};
}
