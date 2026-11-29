#pragma once

#include "score_stream.h"
#include <juce_core/juce_core.h>

namespace humming
{
struct PlaybackStatus
{
    std::string state;
    std::optional<ScorePosition> position;
};

struct PlaybackLease
{
    virtual ~PlaybackLease() = default;
    EditGuard guard;
};

// Implementations hold the playback owner's lock for the lifetime of a lease.
// All other methods are called while that lease is held, and scoreChanged must
// only signal nonblocking work; it runs after a committed write.
class PlaybackBoundary
{
public:
    virtual ~PlaybackBoundary() = default;
    virtual std::unique_ptr<PlaybackLease> acquireEditLease() = 0;
    virtual PlaybackStatus status() = 0;
    virtual void start(const ScorePosition&) = 0;
    virtual ScorePosition nextUnrenderedPosition() = 0;
    virtual void scoreChanged() noexcept = 0;
};

class ScoreCommands
{
public:
    ScoreCommands(ScoreStream& stream, NotationCapabilities capabilities, PlaybackBoundary& playback);
    juce::var execute(const juce::var& command);
    juce::var executeJson(const std::string& json);
private:
    ScoreStream& stream;
    NotationCapabilities capabilities;
    PlaybackBoundary& playback;
};
}
