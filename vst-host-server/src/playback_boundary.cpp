#include "playback_boundary.h"
#include "beat_fraction.h"

#include <algorithm>
#include <limits>

namespace humming
{
namespace
{
struct LockedLease : PlaybackLease
{
    explicit LockedLease(std::mutex& mutex, RenderFence* renderFence,
                         std::optional<CaptureGate::Mutation> mutationToken = std::nullopt)
        : mutation(std::move(mutationToken)), lock(mutex), fence(renderFence)
    {
        if (fence) fence->acquire();
    }
    ~LockedLease() override { if (fence) fence->release(); }
    std::optional<CaptureGate::Mutation> mutation;
    std::unique_lock<std::mutex> lock;
    RenderFence* fence;
};
const char* name(PlaybackState state)
{
    switch (state)
    {
        case PlaybackState::Playing: return "Playing";
        case PlaybackState::Paused: return "Paused";
        case PlaybackState::Stopped: return "Stopped";
        case PlaybackState::WaitingForData: return "WaitingForData";
    }
    return "WaitingForData";
}
}

ScorePlaybackBoundary::ScorePlaybackBoundary(ScoreStream& stream) : control_(stream), stream_(stream) {}
ScorePlaybackBoundary::ScorePlaybackBoundary(ScoreStream& stream, RenderFence& fence)
    : control_(stream), stream_(stream), fence_(&fence) {}
std::unique_ptr<PlaybackLease> ScorePlaybackBoundary::acquireEditLease()
{
    auto mutation = captureGate_ ? captureGate_->tryMutation() : std::optional<CaptureGate::Mutation>{};
    if (captureGate_ && !mutation && !failureGate_.failureReported())
        throw ScoreError("PluginStateBusy", "plugin state capture or stop is in progress");
    auto lease = std::make_unique<LockedLease>(mutex_, fence_, std::move(mutation));
    if (synchronizePlan_) synchronizePlan_();
    if (prepareTailEdit_) prepareTailEdit_();
    if (!failureGate_.failureReported()) synchronizeClock();
    lease->guard = control_.editGuard();
    if ((control_.state() == PlaybackState::WaitingForData || control_.state() == PlaybackState::Paused) &&
        (waitingTail_ || detachedWaiting_))
    {
        lease->guard.waitingContinuation = true;
        lease->guard.waitingAnchorMeasureId = waitingTail_;
    }
    if (control_.state() == PlaybackState::WaitingForData)
    {
        lease->guard.waitingDeletion = true;
        if (waitingTail_)
        {
            lease->guard.currentMeasureId = waitingTail_;
            lease->guard.playbackActive = true;
        }
    }
    if (lease->guard.playbackActive && control_.position())
        lease->guard.deletionPositionMeasureId = control_.position()->measureId;
    if (lease->guard.playbackActive && confirmedPosition_ && !pausedSeekPosition_)
        lease->guard.confirmedPositionMeasureId = confirmedPosition_->measureId;
    deletionStartedFallback_ = lease->guard.deletionPositionMeasureId;
    deletionConfirmedFallback_ = pausedSeekPosition_ ? control_.position() : std::nullopt;
    return lease;
}
std::unique_ptr<PlaybackLease> ScorePlaybackBoundary::acquireWorkerLease()
{
    auto lease = std::make_unique<LockedLease>(mutex_, fence_);
    if (synchronizePlan_) synchronizePlan_();
    return lease;
}
std::unique_ptr<PlaybackLease> ScorePlaybackBoundary::acquireStopLease()
{
    return acquireWorkerLease();
}
std::unique_ptr<PlaybackLease> ScorePlaybackBoundary::acquireStatusLease()
{
    return acquireMetadataLease();
}
std::unique_ptr<PlaybackLease> ScorePlaybackBoundary::acquireMetadataLease()
{
    return std::make_unique<LockedLease>(mutex_, nullptr);
}
void ScorePlaybackBoundary::synchronizeClock()
{
    if (fence_ && !fence_->suspended() && clock_ && control_.state() == PlaybackState::Playing)
    {
        const auto samples = fence_->samples();
        if (samples > preRoll_)
        {
            const auto next = clock_->positionAtSample(clockOrigin_, static_cast<std::int64_t>(samples - preRoll_));
            if (!next) throw ScoreError("ReadAheadLimitReached", "worker must advance the playback window");
            const auto rendered = static_cast<std::int64_t>(samples - preRoll_);
            control_.observeTempo(clock_->bpmAt(*next));
            control_.acknowledgeRenderBoundary(*next, clock_->lastRenderedMeasure(clockOrigin_, rendered));
        }
        clockSyncedSamples_ = samples;
    }
}
void ScorePlaybackBoundary::retireClockLocked()
{
    if (!clock_) return;
    // At most one plugin block can be in flight; keep its timeline until service
    // consumes its acknowledgement, without applying it to the new transport.
    retiredClock_ = std::move(clock_);
    retiredClockOrigin_ = std::move(clockOrigin_);
    retiredEpoch_ = clockEpoch_;
    retiredPreRoll_ = preRoll_;
    retiredConfirmedSamples_ = clockConfirmedSamples_;
}
PlaybackStatus ScorePlaybackBoundary::status()
{
    if (failureGate_.failureReported())
        return {"Stopped", confirmedPositionEnabled_ ? confirmedPosition_ : control_.position(),
                ScoreError("InternalError", "plugin processing failed; restart required"), warningHistory_};
    const bool selectedPosition = !lastError_ && (control_.state() == PlaybackState::Stopped ||
                                  (control_.state() == PlaybackState::Paused && pausedSeekPosition_) ||
                                  (control_.state() == PlaybackState::Playing && waitingResumePosition_));
    auto position = confirmedPositionEnabled_ && !selectedPosition ? confirmedPosition_ : control_.position();
    if (!lastError_ && selectedSeekPosition_ &&
        (control_.state() == PlaybackState::Playing || control_.state() == PlaybackState::Paused))
        position = selectedSeekPosition_;
    return {name(control_.state()), std::move(position), lastError_, warningHistory_};
}
void ScorePlaybackBoundary::recordWarnings(const std::vector<ScoreError>& warnings)
{
    const auto keyFor = [](std::int64_t revision, const std::string& code, const ScorePosition& position,
                           const std::vector<ValidationError>& details) {
        const auto noteIndex = details.empty() || !details.front().noteIndex
            ? std::numeric_limits<std::size_t>::max() : *details.front().noteIndex;
        return std::make_tuple(revision, code, position.measureId, position.beatOffset, noteIndex);
    };
    for (const auto& warning : warnings)
    {
        if (!warning.revision || !warning.position) continue;
        const auto key = keyFor(*warning.revision, warning.code, *warning.position, warning.details);
        if (!currentPlaybackWarnings_.insert(key).second) continue;
        if (warningHistory_.size() == warningHistoryCapacity)
        {
            const auto& oldest = warningHistory_.front();
            const auto oldestKey = keyFor(oldest.revision, oldest.code, oldest.position, oldest.details);
            warningHistory_.erase(warningHistory_.begin());
            if (std::none_of(warningHistory_.begin(), warningHistory_.end(), [&](const auto& retained) {
                    return keyFor(retained.revision, retained.code, retained.position, retained.details) == oldestKey;
                }))
                currentPlaybackWarnings_.erase(oldestKey);
        }
        warningHistory_.push_back({nextWarningId_++, warning.code, warning.what(), *warning.revision,
                                   *warning.position, warning.details});
    }
}
std::string ScorePlaybackBoundary::errorMessage() const
{
    if (failureGate_.failureReported()) return "plugin processing failed; restart required";
    std::lock_guard lock(mutex_);
    return lastError_ ? lastError_->what() : "";
}
void ScorePlaybackBoundary::failLocked(const ScoreError& error)
{
    const bool wasStopped = control_.state() == PlaybackState::Stopped;
    lastError_ = error;
    clearErrorOnStop_ = false;
    control_.failStop(confirmedPositionEnabled_ ? confirmedPosition_ : control_.position());
    pausedSeekPosition_ = false;
    waitingTail_.reset();
    detachedWaiting_ = false;
    waitingResumePosition_.reset();
    waitingSkipCleanup_ = false;
    pendingSeekValidation_.reset();
    selectedSeekPosition_.reset();
    clock_.reset();
    if (fence_) fence_->suspend();
    stopSettled_.store(false, std::memory_order_release);
    renderState_.store(PlaybackState::Stopped, std::memory_order_release);
    reportedState_.store(PlaybackState::Stopped, std::memory_order_release);
    if (!wasStopped) generation_.fetch_add(1, std::memory_order_release);
}
bool ScorePlaybackBoundary::room() const noexcept
{
    return write_.load(std::memory_order_relaxed) - read_.load(std::memory_order_acquire) < capacity;
}
void ScorePlaybackBoundary::publish(PlaybackEffects effects) noexcept
{
    const auto index = write_.load(std::memory_order_relaxed);
    notices_[index % capacity] = {control_.state(), effects.endNotes, effects.restoreNotes};
    write_.store(index + 1, std::memory_order_release);
    renderState_.store(control_.state(), std::memory_order_release);
    reportedState_.store(control_.state(), std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_release);
}
void ScorePlaybackBoundary::start(const ScorePosition& position)
{
    if (failureGate_.failureReported() || lastError_)
        throw ScoreError("InvalidPlaybackState", "stop to acknowledge playback failure");
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto effects = control_.start(position);
    currentPlaybackWarnings_.clear();
    pausedSeekPosition_ = false;
    waitingTail_.reset();
    detachedWaiting_ = false;
    waitingResumePosition_.reset();
    waitingSkipCleanup_ = false;
    pendingSeekValidation_.reset();
    selectedSeekPosition_.reset();
    initialAppend_.reset();
    if (fence_) { fence_->suspend(); retireClockLocked(); }
    publish(effects);
}
void ScorePlaybackBoundary::pause()
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    if (!control_.pause()) throw ScoreError("InvalidPlaybackState", "cannot pause");
    pausedSeekPosition_ = false;
    publish({});
}
void ScorePlaybackBoundary::resume()
{
    if (failureGate_.failureReported() || lastError_)
        throw ScoreError("InvalidPlaybackState", "stop to acknowledge playback failure");
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    PlaybackEffects effects;
    if (!control_.resume(effects)) throw ScoreError("InvalidPlaybackState", "cannot resume");
    pausedSeekPosition_ = false;
    publish(effects);
}
void ScorePlaybackBoundary::stop()
{
    if (failureGate_.failureReported()) return;
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto effects = control_.stop();
    pausedSeekPosition_ = false;
    clearErrorOnStop_ = lastError_.has_value();
    waitingTail_.reset();
    detachedWaiting_ = false;
    waitingResumePosition_.reset();
    waitingSkipCleanup_ = false;
    pendingSeekValidation_.reset();
    selectedSeekPosition_.reset();
    initialAppend_.reset();
    if (fence_) { fence_->suspend(); retireClockLocked(); }
    stopSettled_.store(false, std::memory_order_release);
    publish(effects);
}
void ScorePlaybackBoundary::requestStop()
{
    if (enqueueStop_) enqueueStop_();
    else PlaybackBoundary::requestStop();
}
void ScorePlaybackBoundary::skip(SkipDirection direction, std::size_t count)
{
    if (failureGate_.failureReported() || lastError_)
        throw ScoreError("InvalidPlaybackState", "stop to acknowledge playback failure");
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto previousState = control_.state();
    selectedSeekPosition_.reset();
    if (previousState == PlaybackState::WaitingForData &&
        direction == SkipDirection::next && waitingTail_)
        return;
    bool clamped = false;
    const auto effects = control_.skip(direction, count, &clamped);
    currentPlaybackWarnings_.clear();
    if (previousState == PlaybackState::Playing && direction == SkipDirection::next && clamped)
    {
        const auto tail = control_.position()->measureId;
        control_.reachedEnd();
        waitingTail_ = tail;
        confirmedPosition_ = control_.position();
        detachedWaiting_ = false;
        waitingResumePosition_.reset();
        waitingSkipCleanup_ = false;
        pendingSeekValidation_.reset();
        selectedSeekPosition_.reset();
        initialAppend_.reset();
        if (fence_) { fence_->suspend(); retireClockLocked(); }
        clock_.reset();
        publish(effects);
        return;
    }
    pendingSeekValidation_ = control_.position();
    pausedSeekPosition_ = control_.state() == PlaybackState::Paused;
    if (waitingTail_)
    {
        if (previousState == PlaybackState::WaitingForData && direction == SkipDirection::next)
            waitingResumePosition_.reset();
        else
            waitingResumePosition_ = control_.position();
        waitingSkipCleanup_ = true;
    }
    if (fence_) { fence_->suspend(); retireClockLocked(); }
    publish(effects);
}
void ScorePlaybackBoundary::seek(const ScorePosition& position)
{
    if (failureGate_.failureReported() || lastError_)
        throw ScoreError("InvalidPlaybackState", "stop to acknowledge playback failure");
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto effects = control_.seek(position);
    currentPlaybackWarnings_.clear();
    pausedSeekPosition_ = control_.state() == PlaybackState::Paused;
    waitingTail_.reset();
    detachedWaiting_ = false;
    waitingResumePosition_.reset();
    waitingSkipCleanup_ = false;
    pendingSeekValidation_ = control_.position();
    selectedSeekPosition_ = control_.position();
    initialAppend_.reset();
    if (fence_) { fence_->suspend(); retireClockLocked(); }
    publish(effects);
}
ScorePosition ScorePlaybackBoundary::nextUnrenderedPosition()
{
    if (fence_ && waitingTail_)
    {
        const auto measure = stream_.getMeasure(*waitingTail_);
        const auto length = detail::BeatFraction::parse(measure.data.timeSignature) *
                            detail::BeatFraction(detail::Integer(4), detail::Integer(1));
        const auto offset = length.text();
        if (!validTempoPositionOffset(offset, measure.data.timeSignature))
            throw ScoreError("PlaybackLimitReached", "measure end exceeds position precision");
        return {*waitingTail_, offset};
    }
    if (!control_.position()) throw ScoreError("InvalidPosition", "no next-unrendered position");
    return *control_.position();
}
std::int64_t ScorePlaybackBoundary::setPlaybackTempo(double bpm, std::int64_t expectedRevision)
{
    return control_.setPlaybackTempo(bpm, expectedRevision);
}
void ScorePlaybackBoundary::validatePlaybackTempo(double bpm, std::int64_t expectedRevision)
{
    if (validateTempo_) validateTempo_(bpm, expectedRevision);
}
void ScorePlaybackBoundary::scoreChanged() noexcept
{
    if (fence_) fence_->suspend();
    changed_.store(true, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_release);
}
bool ScorePlaybackBoundary::canDeleteMeasures()
{
    return true;
}
void ScorePlaybackBoundary::scoreMeasuresDeleted(const std::vector<std::string>& ids,
                                                  std::optional<ScorePosition> position,
                                                  std::optional<ScorePosition> statusPosition,
                                                  std::optional<ScorePosition> lastExistingPosition,
                                                  std::optional<ScorePosition> waitingNextPosition) noexcept
{
    const auto deleted = [&](const std::optional<ScorePosition>& current) {
        return current && std::find(ids.begin(), ids.end(), current->measureId) != ids.end();
    };
    if (afterDeletion_) afterDeletion_(ids);
    if (control_.state() == PlaybackState::WaitingForData)
    {
        const bool hasExisting = lastExistingPosition.has_value();
        if (waitingTail_ || detachedWaiting_)
        {
            waitingTail_ = lastExistingPosition
                ? std::optional<std::string>(std::move(lastExistingPosition->measureId)) : std::nullopt;
            detachedWaiting_ = !waitingTail_;
            control_.resetStartedThrough(waitingTail_);
            initialAppend_ = std::move(waitingNextPosition);
        }
        if (deleted(control_.position()))
            control_.relocateWaiting(hasExisting ? std::move(position) : std::nullopt);
        if (deleted(waitingResumePosition_)) waitingResumePosition_.reset();
        if (deleted(pendingSeekValidation_)) pendingSeekValidation_.reset();
        if (deleted(selectedSeekPosition_)) selectedSeekPosition_.reset();
        if (deleted(initialAppend_)) initialAppend_.reset();
        if (deleted(confirmedPosition_))
            confirmedPosition_ = hasExisting ? std::move(statusPosition) : std::nullopt;
        return;
    }
    control_.removeDeletedStartedThrough(ids, std::move(deletionStartedFallback_));
    if (deleted(control_.position())) control_.resetDeletedPosition(std::move(position));
    if (deleted(selectedSeekPosition_)) selectedSeekPosition_.reset();
    if (deleted(confirmedPosition_))
    {
        confirmedPosition_ = deletionConfirmedFallback_ ? std::move(deletionConfirmedFallback_) : std::move(statusPosition);
        retiredClock_.reset();
    }
}
void ScorePlaybackBoundary::scoreAppended(ScorePosition first) noexcept
{
    if (fence_ && !control_.position() && !waitingTail_ && !initialAppend_ &&
        (control_.state() == PlaybackState::WaitingForData || control_.state() == PlaybackState::Paused))
        initialAppend_ = std::move(first);
}
void ScorePlaybackBoundary::beforeScoreChange()
{
    if (beforeChange_) beforeChange_();
}
void ScorePlaybackBoundary::configureClock(const ReadAhead& snapshot, const ScorePosition& origin,
                                           std::int64_t sampleRate, std::uint64_t preRollSamples)
{
    LockedLease lease(mutex_, fence_);
    configureClockLocked(snapshot, origin, sampleRate, preRollSamples);
}
void ScorePlaybackBoundary::configureClockLocked(const ReadAhead& snapshot, const ScorePosition& origin,
                                                 std::int64_t sampleRate, std::uint64_t preRollSamples,
                                                 const std::string& samplePhase)
{
    if (!fence_) throw ScoreError("PlaybackUnavailable", "render fence is not configured");
    if (waitingTail_) throw ScoreError("InvalidPlaybackState", "waiting continuation requires installed plan");
    if (snapshot.revision != stream_.revision())
        throw ScoreError("RevisionConflict", "playback clock revision is stale");
    auto clock = std::make_unique<TempoTimeline>(snapshot, sampleRate, origin,
                                                  control_.currentTempo(), samplePhase);
    const auto length = clock->samplesToWindowEnd(origin);
    if (length <= 0) throw ScoreError("PlaybackLimitReached", "playback window is shorter than one sample");
    if (preRollSamples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() - length))
        throw ScoreError("PlaybackLimitReached", "playback clock exceeds sample range");
    clockOrigin_ = origin;
    clockLastMeasure_ = snapshot.measures.back().id;
    preRoll_ = preRollSamples;
    ++clockEpoch_;
    clockSyncedSamples_ = 0;
    clockConfirmedSamples_ = 0;
    control_.observeTempo(clock->bpmAt(origin));
    clock_ = std::move(clock);
    fence_->reset(preRollSamples + static_cast<std::uint64_t>(length));
    fence_->resume();
}
void ScorePlaybackBoundary::acknowledgeNextUnrendered(const ScorePosition& position)
{
    LockedLease lock(mutex_, fence_);
    control_.acknowledgeNextUnrendered(position);
    selectedSeekPosition_.reset();
}
void ScorePlaybackBoundary::reachedEnd()
{
    LockedLease lock(mutex_, fence_);
    reachedEndLocked();
}
void ScorePlaybackBoundary::reachedEndLocked()
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto previous = control_.state();
    if (previous == PlaybackState::Playing)
    {
        if (fence_ && clock_ && fence_->remaining() != 0)
            throw ScoreError("InvalidPosition", "rendering has not reached the end of the window");
        const auto tail = clock_ ? clockLastMeasure_ : control_.position()->measureId;
        const auto next = stream_.skipPosition({tail, "0/1"}, SkipDirection::next, 1);
        if (!next.position || next.position->measureId != tail)
            throw ScoreError("ReadAheadLimitReached", "read-ahead ended before the score tail");
        control_.acknowledgeNextUnrendered({tail, "0/1"});
        waitingTail_ = tail;
        waitingResumePosition_.reset();
        clock_.reset();
    }
    control_.reachedEnd();
    if (previous != control_.state()) publish({});
}
bool ScorePlaybackBoundary::notifyAppended(const ScorePosition& firstNewPosition)
{
    LockedLease lock(mutex_, fence_);
    if (fence_) throw ScoreError("PlaybackUnavailable", "fenced continuation requires an installed plan");
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto& resumePosition = waitingResumePosition_ ? *waitingResumePosition_ : firstNewPosition;
    if (!control_.appended(resumePosition)) return false;
    waitingTail_.reset();
    waitingResumePosition_.reset();
    publish({});
    return true;
}
bool ScorePlaybackBoundary::detectAppended()
{
    LockedLease lock(mutex_, fence_);
    if (fence_) throw ScoreError("PlaybackUnavailable", "fenced continuation requires an installed plan");
    if (!waitingTail_) return false;
    const auto next = stream_.skipPosition({*waitingTail_, "0/1"}, SkipDirection::next, 1);
    if (!next.position || next.position->measureId == *waitingTail_) return false;
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto& resumePosition = waitingResumePosition_ ? *waitingResumePosition_ : *next.position;
    if (!control_.appended(resumePosition)) return false;
    waitingTail_.reset();
    waitingResumePosition_.reset();
    publish({});
    return true;
}
std::optional<NavigationResult> ScorePlaybackBoundary::findAppended()
{
    LockedLease lock(mutex_, fence_);
    if (!waitingTail_) return std::nullopt;
    auto next = stream_.skipPosition({*waitingTail_, "0/1"}, SkipDirection::next, 1);
    if (!next.position || next.position->measureId == *waitingTail_) return std::nullopt;
    if (waitingResumePosition_) next.position = waitingResumePosition_;
    return next;
}
bool ScorePlaybackBoundary::completeAppended(const ReadAhead& snapshot, const ScorePosition& first,
                                              std::int64_t sampleRate, std::uint64_t preRollSamples)
{
    LockedLease lock(mutex_, fence_);
    return completeAppendedLocked(snapshot, first, sampleRate, preRollSamples);
}
bool ScorePlaybackBoundary::completeAppendedLocked(const ReadAhead& snapshot, const ScorePosition& first,
                                                    std::int64_t sampleRate, std::uint64_t preRollSamples,
                                                    const std::string& samplePhase)
{
    if (!fence_ || (!waitingTail_ && !detachedWaiting_)) return false;
    const auto next = waitingTail_
        ? stream_.skipPosition({*waitingTail_, "0/1"}, SkipDirection::next, 1)
        : NavigationResult{initialAppend_, stream_.revision()};
    const auto resumePosition = waitingResumePosition_ ? waitingResumePosition_ : next.position;
    if (next.revision != snapshot.revision || !next.position || !resumePosition ||
        resumePosition->measureId != first.measureId || resumePosition->beatOffset != first.beatOffset ||
        snapshot.measures.empty() ||
        snapshot.measures.front().id != first.measureId)
        return false;
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    auto clock = std::make_unique<TempoTimeline>(snapshot, sampleRate, first,
                                                  control_.currentTempo(), samplePhase);
    const auto length = clock->samplesToWindowEnd(first);
    if (length <= 0) throw ScoreError("PlaybackLimitReached", "playback window is shorter than one sample");
    if (preRollSamples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() - length))
        throw ScoreError("PlaybackLimitReached", "playback clock exceeds sample range");
    const auto& currentPosition = control_.position();
    const bool alreadyPlayingAtFirst = control_.state() == PlaybackState::Playing && currentPosition &&
        currentPosition->measureId == first.measureId && currentPosition->beatOffset == first.beatOffset;
    if (!alreadyPlayingAtFirst && !control_.appended(first)) return false;
    waitingTail_.reset();
    detachedWaiting_ = false;
    initialAppend_.reset();
    waitingResumePosition_.reset();
    confirmedPosition_ = first;
    clockOrigin_ = first;
    clockLastMeasure_ = snapshot.measures.back().id;
    preRoll_ = preRollSamples;
    confirmedPosition_ = first;
    ++clockEpoch_;
    clockSyncedSamples_ = 0;
    clockConfirmedSamples_ = 0;
    control_.observeTempo(clock->bpmAt(first));
    clock_ = std::move(clock);
    fence_->reset(preRollSamples + static_cast<std::uint64_t>(length));
    publish({});
    fence_->resume();
    return true;
}
bool ScorePlaybackBoundary::completeWaitingTempo(std::int64_t revision)
{
    LockedLease lock(mutex_, fence_);
    if (!fence_ || !waitingTail_) return false;
    const auto next = stream_.skipPosition({*waitingTail_, "0/1"}, SkipDirection::next, 1);
    if (next.revision != revision || !next.position || next.position->measureId != *waitingTail_) return false;
    fence_->resume();
    return true;
}
bool ScorePlaybackBoundary::takeNotice(PlaybackNotice& notice) noexcept
{
    const auto index = read_.load(std::memory_order_relaxed);
    if (index == write_.load(std::memory_order_acquire)) return false;
    notice = notices_[index % capacity];
    read_.store(index + 1, std::memory_order_release);
    return true;
}
}
