#include "playback_state.h"

#include <utility>

namespace humming
{
PlaybackEffects PlaybackStateMachine::start(ScorePosition position)
{
    position_ = std::move(position);
    state_ = PlaybackState::Playing;
    waitingSeek_ = false;
    return {true, false};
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
    return true;
}

PlaybackEffects PlaybackStateMachine::stop(std::optional<ScorePosition> firstPosition)
{
    position_ = std::move(firstPosition);
    state_ = PlaybackState::Stopped;
    waitingSeek_ = false;
    return {true, false};
}

PlaybackEffects PlaybackStateMachine::seek(ScorePosition position)
{
    const auto previous = state_;
    position_ = std::move(position);
    waitingSeek_ = false;
    if (previous == PlaybackState::Stopped)
    {
        state_ = PlaybackState::Paused;
        pausedFrom_ = PlaybackState::Playing;
    }
    else if (previous == PlaybackState::WaitingForData)
        state_ = PlaybackState::Playing;
    else if (previous == PlaybackState::Paused)
        pausedFrom_ = PlaybackState::Playing;
    return {true, false};
}

PlaybackEffects PlaybackStateMachine::skip(ScorePosition destination, bool rewinding)
{
    waitingSeek_ = state_ == PlaybackState::WaitingForData ||
        (state_ == PlaybackState::Paused && pausedFrom_ == PlaybackState::WaitingForData);
    if (rewinding && state_ == PlaybackState::WaitingForData)
    {
        state_ = PlaybackState::Playing;
        waitingSeek_ = false;
    }
    else if (rewinding && state_ == PlaybackState::Paused &&
             pausedFrom_ == PlaybackState::WaitingForData)
    {
        pausedFrom_ = PlaybackState::Playing;
        waitingSeek_ = false;
    }
    position_ = std::move(destination);
    return {true, false};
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
