#pragma once

#include "score_types.h"

#include <optional>
#include <utility>

namespace humming
{
enum class PlaybackState { Playing, Paused, Stopped, WaitingForData };

// Effects must be applied by the eventual playback owner; no MIDI is sent here.
struct PlaybackEffects
{
    bool endNotes = false;
    bool restoreNotes = false;
};

// Control-thread state transitions only. Positions and skip destinations are
// resolved and validated by the caller against a coherent score revision.
class PlaybackStateMachine
{
public:
    PlaybackState state() const noexcept { return state_; }
    const std::optional<ScorePosition>& position() const noexcept { return position_; }

    PlaybackEffects start(ScorePosition position);
    bool pause() noexcept;
    bool resume(PlaybackEffects& effects) noexcept;
    PlaybackEffects stop(std::optional<ScorePosition> firstPosition);
    PlaybackEffects seek(ScorePosition position);
    void relocate(std::optional<ScorePosition> position) noexcept
    {
        position_ = std::move(position);
        waitingSeek_ = false;
    }
    PlaybackEffects skip(ScorePosition destination, bool rewinding = false);
    void advance(ScorePosition position);
    void reachedEnd() noexcept;
    // Called only for genuinely appended data, not for pre-existing measures.
    bool appended(ScorePosition firstNewPosition);

private:
    PlaybackState state_ = PlaybackState::WaitingForData;
    PlaybackState pausedFrom_ = PlaybackState::Playing;
    std::optional<ScorePosition> position_;
    bool waitingSeek_ = false;
};
}
