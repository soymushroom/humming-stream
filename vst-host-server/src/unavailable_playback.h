#pragma once

#include "score_commands.h"

namespace humming
{
// The ordinary server has no verified instrument profile or render host.
class UnavailablePlayback : public PlaybackBoundary
{
public:
    std::unique_ptr<PlaybackLease> acquireEditLease() override
    {
        return std::make_unique<PlaybackLease>();
    }
    PlaybackStatus status() override { return {"WaitingForData", std::nullopt}; }
    void start(const ScorePosition&) override
    {
        throw ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    ScorePosition nextUnrenderedPosition() override
    {
        throw ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    void scoreChanged() noexcept override {}
};
}
