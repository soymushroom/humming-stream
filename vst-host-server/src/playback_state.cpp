#include "playback_state.h"

#include <utility>

namespace humming
{
PlaybackEffects PlaybackStateMachine::start(ScorePosition position)
{
    position_ = std::move(position);
    state_ = PlaybackState::Playing;
    restoreOnResume_ = false;
    waitingSeek_ = false;
    return {true, true};
}

bool PlaybackStateMachine::pause() noexcept
{
    if (state_ != PlaybackState::Playing && state_ != PlaybackState::WaitingForData)
        return false;
    pausedFrom_ = state_;
    state_ = PlaybackState::Paused;
    return true;
}

bool PlaybackStateMachine::resume(PlaybackEffects& effects) noexcept
{
    effects = {};
    if (state_ != PlaybackState::Paused) return false;
    state_ = pausedFrom_;
    effects.restoreNotes = restoreOnResume_ && state_ == PlaybackState::Playing;
    restoreOnResume_ = false;
    return true;
}

PlaybackEffects PlaybackStateMachine::stop(std::optional<ScorePosition> firstPosition)
{
    position_ = std::move(firstPosition);
    state_ = PlaybackState::Stopped;
    restoreOnResume_ = false;
    waitingSeek_ = false;
    return {true, false};
}

PlaybackEffects PlaybackStateMachine::skip(ScorePosition destination)
{
    waitingSeek_ = state_ == PlaybackState::WaitingForData ||
        (state_ == PlaybackState::Paused && pausedFrom_ == PlaybackState::WaitingForData);
    position_ = std::move(destination);
    restoreOnResume_ = state_ == PlaybackState::Paused && pausedFrom_ == PlaybackState::Playing;
    return {true, state_ == PlaybackState::Playing};
}

void PlaybackStateMachine::advance(ScorePosition position)
{
    if (state_ == PlaybackState::Playing) position_ = std::move(position);
}

void PlaybackStateMachine::reachedEnd() noexcept
{
    if (state_ == PlaybackState::Playing) state_ = PlaybackState::WaitingForData;
}

bool PlaybackStateMachine::appended(ScorePosition firstNewPosition)
{
    if (state_ == PlaybackState::WaitingForData)
    {
        if (!waitingSeek_) position_ = std::move(firstNewPosition);
        state_ = PlaybackState::Playing;
        waitingSeek_ = false;
        return true;
    }
    if (state_ == PlaybackState::Paused && pausedFrom_ == PlaybackState::WaitingForData)
    {
        if (!waitingSeek_) position_ = std::move(firstNewPosition);
        pausedFrom_ = PlaybackState::Playing;
        waitingSeek_ = false;
        return true;
    }
    return false;
}
}
