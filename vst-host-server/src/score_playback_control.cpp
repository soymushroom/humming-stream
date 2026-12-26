#include "score_playback_control.h"

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>

namespace humming
{
void ScorePlaybackControl::validatePosition(const ScorePosition& position)
{
    const auto measure = stream_.getMeasure(position.measureId);
    if (!validPositionOffset(position.beatOffset, measure.data.timeSignature))
        throw ScoreError("InvalidPosition", "invalid playback position");
}

EditGuard ScorePlaybackControl::editGuard() const
{
    if (state_.state() == PlaybackState::Stopped || !startedThrough_) return {};
    return {*startedThrough_, true};
}

void ScorePlaybackControl::removeDeletedStartedThrough(const std::vector<std::string>& ids,
                                                       std::optional<std::string> fallback) noexcept
{
    if (startedThrough_ && std::find(ids.begin(), ids.end(), *startedThrough_) != ids.end())
        startedThrough_ = std::move(fallback);
}

void ScorePlaybackControl::rememberStarted(const std::string& measureId)
{
    const auto candidate = stream_.getMeasure(measureId);
    if (!startedThrough_ || stream_.getMeasure(*startedThrough_).orderKey < candidate.orderKey)
        startedThrough_ = measureId;
}

PlaybackEffects ScorePlaybackControl::start(const ScorePosition& position)
{
    validatePosition(position);
    rememberStarted(position.measureId);
    return state_.start(position);
}

PlaybackEffects ScorePlaybackControl::seek(const ScorePosition& position)
{
    validatePosition(position);
    rememberStarted(position.measureId);
    return state_.seek(position);
}

PlaybackEffects ScorePlaybackControl::stop()
{
    auto result = state_.stop(stream_.firstPosition().position);
    startedThrough_.reset();
    return result;
}

PlaybackEffects ScorePlaybackControl::failStop(std::optional<ScorePosition> position)
{
    auto result = state_.stop(std::move(position));
    startedThrough_.reset();
    return result;
}

PlaybackEffects ScorePlaybackControl::skip(SkipDirection direction, std::size_t count, bool* clamped)
{
    if (!state_.position()) throw ScoreError("InvalidPosition", "no playback position");
    const auto target = stream_.skipPosition(*state_.position(), direction, count);
    if (clamped) *clamped = target.clamped;
    if (state_.state() != PlaybackState::Stopped) rememberStarted(target.position->measureId);
    return state_.skip(*target.position, direction == SkipDirection::previous);
}

void ScorePlaybackControl::acknowledgeNextUnrendered(const ScorePosition& position)
{
    if (state_.state() != PlaybackState::Playing)
        throw ScoreError("InvalidPlaybackState", "playback is not playing");
    validatePosition(position);
    rememberStarted(position.measureId);
    state_.advance(position);
}
void ScorePlaybackControl::acknowledgeRenderBoundary(const ScorePosition& position,
                                                      const std::string& lastRenderedMeasure)
{
    if (state_.state() != PlaybackState::Playing)
        throw ScoreError("InvalidPlaybackState", "playback is not playing");
    validatePosition(position);
    rememberStarted(lastRenderedMeasure);
    state_.advance(position);
}

void ScorePlaybackControl::acknowledgeValidatedBoundary(const ScorePosition& position,
                                                         const std::string& startedThrough)
{
    if (state_.state() != PlaybackState::Playing)
        throw ScoreError("InvalidPlaybackState", "playback is not playing");
    startedThrough_ = startedThrough;
    state_.advance(position);
}

bool ScorePlaybackControl::appended(const ScorePosition& firstNewPosition)
{
    validatePosition(firstNewPosition);
    if (!state_.appended(firstNewPosition)) return false;
    startedThrough_ = firstNewPosition.measureId;
    return true;
}

BatchResult ScorePlaybackControl::applyScoreBatch(const std::vector<ScoreOperation>& operations,
                                                   std::int64_t expectedRevision)
{
    const bool deletes = std::any_of(operations.begin(), operations.end(), [](const auto& operation) {
        return std::holds_alternative<DeleteMeasureRange>(operation);
    });
    if (deletes && state_.state() != PlaybackState::Stopped)
        throw ScoreError("PlaybackConflict", "measure deletion requires stopped playback");
    auto result = stream_.applyScoreBatch(operations, expectedRevision, editGuard());
    if (deletes)
    {
        if (state_.position() && std::find(result.deletedMeasureIds.begin(), result.deletedMeasureIds.end(),
                                          state_.position()->measureId) != result.deletedMeasureIds.end())
            resetDeletedPosition(std::move(result.firstPosition));
        return result;
    }
    std::size_t insertedIndex = 0;
    for (const auto& operation : operations)
    {
        bool append = false;
        std::size_t count = 0;
        std::visit([&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, AppendMeasures>) { append = true; count = value.measures.size(); }
            else if constexpr (std::is_same_v<T, InsertMeasuresBefore>) count = value.measures.size();
        }, operation);
        if (append && count != 0)
        {
            if (state_.appended({result.inserted[insertedIndex].id, "0/1"}))
                startedThrough_ = result.inserted[insertedIndex].id;
            break;
        }
        insertedIndex += count;
    }
    return result;
}

std::int64_t ScorePlaybackControl::setPlaybackTempo(double bpm, std::int64_t expectedRevision)
{
    if (!std::isfinite(bpm) || bpm <= 0)
        throw ScoreError("InvalidTempo", "BPM must be positive and finite");
    if (stream_.revision() != expectedRevision)
        throw ScoreError("RevisionConflict", "stale revision");
    currentTempo_ = bpm;
    return stream_.revision();
}

std::shared_ptr<const ReadAhead> ScorePlaybackControl::readAhead(std::size_t count)
{
    if (!state_.position()) throw ScoreError("InvalidPosition", "no playback position");
    return stream_.readAhead(state_.position()->measureId, count);
}

HeldNotes ScorePlaybackControl::heldNotes(std::size_t maxActiveNotes)
{
    if (!state_.position()) throw ScoreError("InvalidPosition", "no playback position");
    return findHeldNotes(stream_, *state_.position(), maxActiveNotes);
}
}
