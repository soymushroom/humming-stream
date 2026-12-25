#pragma once

#include "score_stream.h"
#include "plugin_state_service.h"
#include <juce_core/juce_core.h>
#include <utility>

namespace humming
{
struct PlaybackStatus
{
    std::string state;
    std::optional<ScorePosition> position;
    std::optional<ScoreError> lastError;
    struct Warning
    {
        std::uint64_t id;
        std::string code;
        std::string message;
        std::int64_t revision;
        ScorePosition position;
        std::vector<ValidationError> details;
    };
    std::vector<Warning> warnings;
};

struct PlaybackLease
{
    virtual ~PlaybackLease() = default;
    EditGuard guard;
};

// Implementations hold the playback owner's lock for the lifetime of a lease.
// Other methods except requestStop are called while that lease is held. beforeScoreChange runs
// before a write; scoreChanged and scoreAppended only signal work after a committed write.
class PlaybackBoundary
{
public:
    virtual ~PlaybackBoundary() = default;
    virtual std::unique_ptr<PlaybackLease> acquireEditLease() = 0;
    // Stop can proceed even when no current score position is available.
    virtual std::unique_ptr<PlaybackLease> acquireStopLease() { return acquireEditLease(); }
    virtual std::unique_ptr<PlaybackLease> acquireStatusLease() { return acquireEditLease(); }
    virtual PlaybackStatus status() = 0;
    virtual void start(const ScorePosition&) = 0;
    virtual void pause() { throw ScoreError("PlaybackUnavailable", "playback engine is not implemented"); }
    virtual void resume() { throw ScoreError("PlaybackUnavailable", "playback engine is not implemented"); }
    virtual void stop() { throw ScoreError("PlaybackUnavailable", "playback engine is not implemented"); }
    virtual void requestStop()
    {
        auto lease = acquireStopLease();
        if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
        stop();
    }
    virtual void skip(SkipDirection, std::size_t)
    {
        throw ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    virtual void seek(const ScorePosition&)
    {
        throw ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    virtual ScorePosition nextUnrenderedPosition() = 0;
    virtual std::int64_t setPlaybackTempo(double, std::int64_t)
    {
        throw ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    virtual void validatePlaybackTempo(double, std::int64_t) {}
    virtual void beforeScoreChange() {}
    virtual void scoreChanged() noexcept = 0;
    virtual void scoreAppended(ScorePosition) noexcept {}
    virtual bool canDeleteMeasures() { return status().state == "Stopped"; }
    virtual void scoreMeasuresDeleted(const std::vector<std::string>&, std::optional<ScorePosition>,
                                      std::optional<ScorePosition>, std::optional<ScorePosition>,
                                      std::optional<ScorePosition>) noexcept {}
};

class ScoreCommands
{
public:
    ScoreCommands(ScoreStream& stream, NotationCapabilities capabilities, PlaybackBoundary& playback,
                  PluginStateService* pluginState = nullptr, bool scoreWritesAvailable = false);
    juce::var execute(const juce::var& command);
    juce::var executeJson(const std::string& json);
    // Install before publishing this dispatcher to any adapter threads.
    void setPluginStateService(PluginStateService* service) noexcept { pluginState = service; }
    void setCandidateValidator(CandidateValidator validator) { candidateValidator = std::move(validator); }
private:
    ScoreStream& stream;
    NotationCapabilities capabilities;
    PlaybackBoundary& playback;
    PluginStateService* pluginState;
    bool scoreWritesAvailable;
    CandidateValidator candidateValidator;
};
}
