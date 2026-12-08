#include "playback_runtime.h"
#include "score_schedule_validation.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace humming
{
namespace
{
ScoreError publicPlaybackError(const ScoreError& error)
{
    if (error.code == "UnsupportedNotation" || error.code == "InvalidScore" ||
        error.code == "InvalidPosition" || error.code == "MeasureNotFound" ||
        error.code == "RevisionConflict" || error.code == "ReadAheadLimitReached" ||
        error.code == "PlaybackLimitReached" || error.code == "PlaybackScheduleConflict")
        return error;
    const auto code = error.code == "StorageError" ? "StorageError" :
                      error.code == "InvalidTempo" ? "InvalidScore" : "InternalError";
    const auto message = error.code == "StorageError" ? "playback storage read failed" :
                         error.code == "InvalidTempo" ? "invalid saved tempo" : "playback preparation failed";
    std::cerr << "playback worker failure (" << error.code << "): " << error.what() << '\n';
    ScoreError result(code, message, error.details);
    result.revision = error.revision;
    result.position = error.position;
    return result;
}

std::uint64_t withPreparation(std::uint64_t duration, std::uint64_t preRoll)
{
    const auto limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (duration > limit || preRoll > limit - duration)
        throw ScoreError("PlaybackLimitReached", "voice duration exceeds sample range");
    return duration + preRoll;
}

std::string voiceEndPhase(const PreparedScorePlan* plan, const VoiceRetime& voice, std::uint64_t rendered)
{
    if (plan)
        for (const auto& end : plan->voiceEnds)
            if (end.channel == voice.channel && end.note == voice.note &&
                end.sample >= rendered && end.sample - rendered == voice.remainingSamples)
                return end.phase;
    return "0/1";
}
}

PlaybackRuntime::PlaybackRuntime(ScoreStream& stream, PlaybackRuntimeOptions options, PluginStateService* pluginState,
                                 CaptureGate* captureGate)
    : stream_(stream), converter_(options.profile), options_(std::move(options)),
      boundary_(stream_, fence_), commands_(stream_, converter_.capabilities(), boundary_, pluginState, true)
{
    if (options_.sampleRate <= 0 || options_.preRollSamples < 0 ||
        !options_.maxMeasures || !options_.maxEvents)
        throw std::invalid_argument("invalid playback runtime options");
    commands_.setCandidateValidator([this](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter_, stream_.compatibleCapabilities(converter_.capabilities()),
                              options_.sampleRate);
    });
    boundary_.beforeChange_ = [this] { captureVoiceDurations(); };
    boundary_.confirmedPositionEnabled_ = true;
    captureGate_ = captureGate;
    boundary_.captureGate_ = captureGate;
    if (captureGate)
        boundary_.enqueueStop_ = [this] { captureGate_->requestStop(); };
    worker_ = std::thread([this] { run(); });
}

PlaybackRuntime::~PlaybackRuntime()
{
    closing_.store(true, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
}

std::string PlaybackRuntime::lastError() const
{
    return boundary_.errorMessage();
}

bool PlaybackRuntime::shutdownReady()
{
    return saveReadiness() == SaveReadiness::ready;
}

SaveReadiness PlaybackRuntime::saveReadiness(bool requireFinishedBlock)
{
    auto lease = boundary_.acquireWorkerLease();
    if (boundary_.failureGate_.failureReported()) return SaveReadiness::unavailable;
    if (boundary_.control_.state() != PlaybackState::Stopped) return SaveReadiness::notStopped;
    if (boundary_.lastError_ || !boundary_.stopSettled_.load(std::memory_order_acquire) ||
        cleanupCount_ != 0 ||
        confirmedStop_.load(std::memory_order_acquire) != boundary_.generation_.load(std::memory_order_acquire) ||
        (requireFinishedBlock && inFlight_.load(std::memory_order_acquire) != 0))
        return SaveReadiness::notSettled;
    return SaveReadiness::ready;
}

SaveReadiness PlaybackRuntime::stopSaveRejection() const noexcept
{
    if (boundary_.failureGate_.failureReported()) return SaveReadiness::unavailable;
    return boundary_.reportedState_.load(std::memory_order_acquire) == PlaybackState::Stopped
        ? SaveReadiness::notSettled : SaveReadiness::notStopped;
}

void PlaybackRuntime::captureVoiceDurations()
{
    if (!boundary_.clock_ || boundary_.waitingTail_) return;
    const auto revision = stream_.revision();
    if (captured_ && fence_.suspended() && revision != capturedRevision_) return;
    const auto position = boundary_.nextUnrenderedPosition();
    const auto snapshot = stream_.readAhead(position.measureId, options_.maxMeasures);
    if (snapshot->revision != revision)
        throw ScoreError("RevisionConflict", "score changed while capturing voices");
    std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
    std::size_t count = 0;
    if (!renderer_.snapshotVoices(voices, count))
        throw ScoreError("PlaybackLimitReached", "cannot snapshot active voices");
    std::vector<CapturedVoice> captured;
    captured.reserve(count);
    const auto rendered = fence_.samples();
    const auto preparationLeft = rendered < boundary_.preRoll_ ? boundary_.preRoll_ - rendered : 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto remaining = voices[i].remainingSamples > preparationLeft
            ? voices[i].remainingSamples - preparationLeft : 0;
        captured.push_back({voices[i].channel, voices[i].note,
                            durationForScoreSamples(stream_, *snapshot, options_.maxMeasures,
                                                    position, remaining, options_.sampleRate,
                                                    voiceEndPhase(active_.get(), voices[i], rendered))});
    }
    if (stream_.revision() != revision)
        throw ScoreError("RevisionConflict", "score changed while capturing voices");
    capturedVoices_ = std::move(captured);
    capturedRevision_ = revision;
    captured_ = true;
}

std::string PlaybackRuntime::waitingEndPhase(const VoiceRetime& voice) const
{
    const auto found = waitingEndPhases_.find({voice.channel, voice.note});
    return found == waitingEndPhases_.end() ? "0/1" : found->second;
}

bool PlaybackRuntime::render(std::uint32_t frames, std::span<RenderMidiEvent> output,
                             std::size_t& written, std::uint32_t& consumed, std::uint64_t& receipt) noexcept
{
    written = 0;
    consumed = 0;
    receipt = 0;
    if (!frames || boundary_.failureGate_.failureReported() ||
        nextReceipt_ == std::numeric_limits<std::uint64_t>::max() ||
        inFlight_.load(std::memory_order_acquire) != 0 || !fence_.tryBeginMaintenance()) return false;
    if (inFlight_.load(std::memory_order_acquire) != 0) { fence_.finishMaintenance(); return false; }
    pendingStop_ = 0;
    if (cleanupCount_)
    {
        if (output.size() < cleanupCount_) { fence_.finishMaintenance(); return false; }
        std::copy_n(cleanup_.begin(), cleanupCount_, output.begin());
        written = cleanupCount_;
        cleanupCount_ = 0;
        receipt = nextReceipt_++;
        pendingStop_ = stopBarrier_.load(std::memory_order_acquire);
        wakeAfterAck_.store(true, std::memory_order_relaxed);
        inFlight_.store(receipt, std::memory_order_release);
        fence_.finishMaintenance();
        return true;
    }
    const auto state = boundary_.renderState_.load(std::memory_order_acquire);
    if (state == PlaybackState::Stopped)
    {
        const bool settled = boundary_.stopSettled_.load(std::memory_order_acquire);
        if (settled)
        {
            consumed = frames;
            receipt = nextReceipt_++;
            pendingStop_ = stopBarrier_.load(std::memory_order_acquire);
            inFlight_.store(receipt, std::memory_order_release);
        }
        fence_.finishMaintenance();
        return settled;
    }
    const auto available = fence_.remaining();
    const auto actual = state == PlaybackState::Playing
        ? static_cast<std::uint32_t>(std::min<std::uint64_t>(frames, available)) : frames;
    fence_.finishMaintenance();
    if (!actual) { wake_.store(true, std::memory_order_release); return false; }
    const bool playing = state == PlaybackState::Playing;
    if (!(playing ? fence_.tryBeginBlock(actual) : fence_.tryBeginWaitingBlock(actual))) return false;
    if (boundary_.renderState_.load(std::memory_order_acquire) != state)
    {
        fence_.finishBlock(false);
        return false;
    }
    const bool ok = renderer_.render(state, actual, output, written);
    const bool end = ok && playing && fence_.remaining() == actual;
    if (ok)
    {
        receipt = nextReceipt_++;
        wakeAfterAck_.store(end, std::memory_order_relaxed);
        clockAfterAck_.store(playing, std::memory_order_relaxed);
        if (playing)
        {
            pendingEpoch_ = boundary_.clockEpoch_;
            pendingGeneration_ = boundary_.generation_.load(std::memory_order_relaxed);
            pendingSamples_ = fence_.samples() + actual;
        }
        inFlight_.store(receipt, std::memory_order_release);
    }
    fence_.finishBlock(ok && playing);
    if (ok) consumed = actual;
    return ok;
}

bool PlaybackRuntime::confirmsStop(std::uint64_t receipt) const noexcept
{
    return receipt && pendingStop_ && inFlight_.load(std::memory_order_acquire) == receipt;
}

void PlaybackRuntime::acknowledgeProcessed(std::uint64_t receipt) noexcept
{
    if (receipt && !boundary_.failureGate_.failureReported() &&
        inFlight_.load(std::memory_order_acquire) == receipt)
    {
        const bool wake = wakeAfterAck_.exchange(false, std::memory_order_relaxed) || pendingStop_ != 0;
        if (pendingStop_) confirmedStop_.store(pendingStop_, std::memory_order_release);
        pendingStop_ = 0;
        if (clockAfterAck_.exchange(false, std::memory_order_acq_rel))
        {
            progressSequence_.fetch_add(1);
            progressEpoch_.store(pendingEpoch_);
            progressGeneration_.store(pendingGeneration_);
            progressSamples_.store(pendingSamples_);
            progressSequence_.fetch_add(1);
            clockDirty_.store(true, std::memory_order_release);
        }
        // The worker must see this block's progress before retiring its clock.
        inFlight_.store(0, std::memory_order_release);
        if (wake) wake_.store(true, std::memory_order_release);
    }
}

void PlaybackRuntime::notifyHostFailure() noexcept
{
    boundary_.notifyHostFailure();
    wake_.store(true, std::memory_order_release);
}

void PlaybackRuntime::updateConfirmedPosition()
{
    std::lock_guard lock(boundary_.mutex_);
    updateConfirmedPositionLocked();
}

void PlaybackRuntime::updateConfirmedPositionLocked()
{
    const auto sequence = progressSequence_.load();
    if (sequence & 1) { clockDirty_.store(true, std::memory_order_release); return; }
    const auto epoch = progressEpoch_.load();
    const auto generation = progressGeneration_.load();
    const auto samples = progressSamples_.load();
    if (sequence != progressSequence_.load())
    {
        clockDirty_.store(true, std::memory_order_release);
        return;
    }
    const auto state = boundary_.control_.state();
    const bool current = epoch == boundary_.clockEpoch_ && boundary_.clock_ &&
                         (state == PlaybackState::Playing || state == PlaybackState::Paused);
    const bool retired = !current && epoch == boundary_.retiredEpoch_ && boundary_.retiredClock_;
    if (!current && !retired) return;
    auto& confirmedSamples = current ? boundary_.clockConfirmedSamples_ : boundary_.retiredConfirmedSamples_;
    const auto preRoll = current ? boundary_.preRoll_ : boundary_.retiredPreRoll_;
    const auto& clock = current ? boundary_.clock_ : boundary_.retiredClock_;
    const auto& origin = current ? boundary_.clockOrigin_ : boundary_.retiredClockOrigin_;
    if (samples <= confirmedSamples) return;
    if (samples > preRoll)
    {
        const auto rendered = static_cast<std::int64_t>(samples - preRoll);
        auto next = clock->positionAtSample(origin, rendered);
        if (!next && rendered > 0)
            next = clock->positionAtSample(origin, rendered - 1);
        if (next)
        {
            boundary_.confirmedPosition_ = *next;
            if (current && state == PlaybackState::Playing && samples > boundary_.clockSyncedSamples_ &&
                generation == boundary_.generation_.load(std::memory_order_acquire))
                boundary_.control_.acknowledgeRenderBoundary(
                    *next, clock->lastRenderedMeasure(origin, rendered));
        }
    }
    confirmedSamples = samples;
    if (current) boundary_.clockSyncedSamples_ = std::max(boundary_.clockSyncedSamples_, samples);
}

void PlaybackRuntime::servicePendingStop()
{
    if (!captureGate_) return;
    if (pendingStopToken_ && stopApplied_ && shutdownReady())
    {
        pendingStopToken_->delivered();
        pendingStopToken_.reset();
        stopApplied_ = false;
    }
    if (!pendingStopToken_)
    {
        auto stop = captureGate_->tryTakeStop();
        if (stop) pendingStopToken_.emplace(std::move(*stop));
    }
    if (pendingStopToken_ && !stopApplied_ && !boundary_.failureGate_.failureReported())
    {
        auto lease = boundary_.acquireWorkerLease();
        boundary_.stop();
        stopApplied_ = true;
    }
}

void PlaybackRuntime::run() noexcept
{
    while (!closing_.load(std::memory_order_acquire))
    {
        try { servicePendingStop(); }
        catch (const ScoreError& e)
        {
            if (e.code != "PlaybackLimitReached")
                std::cerr << "stop delivery failed: " << e.what() << '\n';
        }
        catch (...) { std::cerr << "stop delivery failed\n"; }
        if (boundary_.failureGate_.failureReported() && !hostFailurePublished_)
        {
            try
            {
                auto lease = boundary_.acquireWorkerLease();
                if (clockDirty_.exchange(false, std::memory_order_acq_rel)) updateConfirmedPositionLocked();
                boundary_.failLocked(ScoreError("InternalError", "plugin processing failed; restart required"));
                hostFailurePublished_ = true;
            }
            catch (...) { std::cerr << "cannot publish plugin processing failure\n"; }
        }
        const bool majorWork = wake_.exchange(false, std::memory_order_acq_rel) ||
                               boundary_.generation_.load(std::memory_order_acquire) != serviced_;
        const bool clockWork = clockDirty_.exchange(false, std::memory_order_acq_rel);
        if (majorWork || clockWork)
        {
            auto attempted = boundary_.generation_.load(std::memory_order_acquire);
            try
            {
                if (clockWork) updateConfirmedPosition();
                if (majorWork && !boundary_.failureGate_.failureReported()) service(attempted);
            }
            catch (const ScoreError& e)
            {
                auto lease = boundary_.acquireWorkerLease();
                if (boundary_.generation_.load(std::memory_order_acquire) == attempted)
                    boundary_.failLocked(publicPlaybackError(e));
                serviced_ = attempted;
            }
            catch (const std::exception& e)
            {
                std::cerr << "playback worker failure: " << e.what() << '\n';
                auto lease = boundary_.acquireWorkerLease();
                if (boundary_.generation_.load(std::memory_order_acquire) == attempted)
                    boundary_.failLocked(ScoreError("InternalError", "playback preparation failed"));
                serviced_ = attempted;
            }
            catch (...)
            {
                std::cerr << "playback worker failure: unknown exception\n";
                auto lease = boundary_.acquireWorkerLease();
                if (boundary_.generation_.load(std::memory_order_acquire) == attempted)
                    boundary_.failLocked(ScoreError("InternalError", "playback preparation failed"));
                serviced_ = attempted;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

bool PlaybackRuntime::service(std::uint64_t& attempted)
{
    auto lease = boundary_.acquireWorkerLease();
    attempted = boundary_.generation_.load(std::memory_order_acquire);
    if (inFlight_.load(std::memory_order_acquire) != 0) return false;
    // The acknowledgement may have arrived after the run loop checked clockDirty_.
    if (clockDirty_.exchange(false, std::memory_order_acq_rel)) updateConfirmedPositionLocked();
    boundary_.retiredClock_.reset();
    if (cleanupCount_) return false;
    PlaybackNotice notice{};
    while (boundary_.takeNotice(notice)) {}
    const bool changed = boundary_.takeScoreChange();
    auto state = boundary_.control_.state();
    if (boundary_.pendingSeekValidation_)
    {
        const auto position = *boundary_.pendingSeekValidation_;
        const auto revision = stream_.revision();
        const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
        const auto phase = boundary_.waitingTail_ ? waitingSamplePhase_ : "0/1";
        stream_.validatePlaybackRange(position, revision,
            [&](double bpm, const CandidateNext& next) {
                validateScoreSchedule(bpm, next, converter_, capabilities, options_.sampleRate, position, phase);
            });
        boundary_.pendingSeekValidation_.reset();
    }
    if (state == PlaybackState::Stopped)
    {
        boundary_.initialAppend_.reset();
        std::size_t written = 0;
        if (!renderer_.render(PlaybackState::Stopped, 1, cleanup_, written))
            throw ScoreError("PlaybackLimitReached", "cannot release active MIDI keys");
        cleanupCount_ = written;
        active_.reset();
        captured_ = false;
        boundary_.stopSettled_.store(true, std::memory_order_release);
        const auto generation = boundary_.generation_.load(std::memory_order_acquire);
        if (boundary_.clearErrorOnStop_ && cleanupCount_ == 0 &&
            confirmedStop_.load(std::memory_order_acquire) == generation)
        {
            boundary_.lastError_.reset();
            boundary_.clearErrorOnStop_ = false;
        }
        stopBarrier_.store(confirmedStop_.load(std::memory_order_acquire) == generation ? 0 : generation,
                           std::memory_order_release);
        serviced_ = boundary_.generation_.load(std::memory_order_acquire);
        return true;
    }
    const bool initialWaiting = !boundary_.control_.position() &&
        (state == PlaybackState::WaitingForData || state == PlaybackState::Paused);
    if (initialWaiting && !boundary_.initialAppend_)
    {
        serviced_ = boundary_.generation_.load(std::memory_order_acquire);
        return true;
    }

    if (state == PlaybackState::Playing && boundary_.clock_ && fence_.remaining() == 0)
    {
        if (!active_) throw ScoreError("PlaybackUnavailable", "playback clock has no active plan");
        const auto last = boundary_.clockLastMeasure_;
        const auto generation = boundary_.generation_.load(std::memory_order_acquire);
        const auto epoch = boundary_.clockEpoch_;
        const auto position = boundary_.control_.position();
        const auto samples = fence_.samples();
        const auto revision = active_->revision;
        const auto samplePhase = boundary_.clock_->samplePhaseAtWindowEnd(boundary_.clockOrigin_);
        const auto endBpm = boundary_.clock_->bpmAtWindowEnd();
        NavigationResult next;
        std::shared_ptr<const ReadAhead> snapshot;
        std::unique_ptr<PreparedScorePlan> plan;
        std::unique_ptr<TempoTimeline> nextClock;
        std::uint64_t nextLength = 0;
        std::exception_ptr failure;
        // The exhausted fence prevents score advancement while preparation is
        // unlocked. Commands may still replace the entire transport.
        lease.reset();
        try
        {
            if (options_.beforeContinuationRead) options_.beforeContinuationRead();
            next = stream_.skipPosition({last, "0/1"}, SkipDirection::next, 1);
            if (!next.position) throw ScoreError("InvalidPosition", "cannot find playback successor");
            if (next.revision != revision) throw ScoreError("RevisionConflict", "continuation revision changed");
            if (next.position->measureId != last)
            {
                snapshot = stream_.readAhead(next.position->measureId, options_.maxMeasures);
                plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                    stream_, converter_, *next.position, options_.maxMeasures, options_.sampleRate, 0,
                    options_.maxEvents, PlanMode::continuation, samplePhase));
                if (plan->revision != snapshot->revision || plan->revision != revision)
                    throw ScoreError("RevisionConflict", "continuation changed while preparing");
                nextClock = std::make_unique<TempoTimeline>(*snapshot, options_.sampleRate, samplePhase);
                const auto length = nextClock->samplesToWindowEnd(*next.position);
                if (length <= 0) throw ScoreError("PlaybackLimitReached", "playback window is shorter than one sample");
                nextLength = static_cast<std::uint64_t>(length);
            }
        }
        catch (...) { failure = std::current_exception(); }
        lease = boundary_.acquireWorkerLease();
        const auto currentPosition = boundary_.control_.position();
        if (boundary_.failureGate_.failureReported() ||
            boundary_.generation_.load(std::memory_order_acquire) != generation ||
            boundary_.control_.state() != PlaybackState::Playing ||
            boundary_.clockEpoch_ != epoch || !boundary_.clock_ ||
            fence_.remaining() != 0 || fence_.samples() != samples ||
            !position || !currentPosition || position->measureId != currentPosition->measureId ||
            position->beatOffset != currentPosition->beatOffset ||
            inFlight_.load(std::memory_order_acquire) != 0)
        {
            if (changed) boundary_.changed_.store(true, std::memory_order_release);
            wake_.store(true, std::memory_order_release);
            return false;
        }
        if (stream_.revision() != revision)
            throw ScoreError("RevisionConflict", "continuation revision changed");
        if (failure) std::rethrow_exception(failure);
        if (next.position->measureId != last) boundary_.confirmedPosition_ = *next.position;
        if (next.position->measureId == last)
        {
            std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
            std::size_t count = 0;
            if (!renderer_.snapshotVoices(voices, count))
                throw ScoreError("PlaybackLimitReached", "cannot snapshot waiting voices");
            waitingEndPhases_.clear();
            for (const auto& voice : std::span(voices).first(count))
                waitingEndPhases_[{voice.channel, voice.note}] =
                    voiceEndPhase(active_.get(), voice, fence_.samples());
            waitingBpm_ = endBpm;
            waitingSamplePhase_ = samplePhase;
            boundary_.reachedEndLocked();
            state = boundary_.control_.state();
        }
        else
        {
            std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
            std::size_t count = 0;
            if (!renderer_.snapshotVoices(voices, count))
                throw ScoreError("PlaybackLimitReached", "cannot snapshot continuation voices");
            for (const auto& voice : std::span(voices).first(count))
                plan->voiceEnds.push_back({voice.channel, voice.note, voice.remainingSamples,
                    voiceEndPhase(active_.get(), voice, fence_.samples())});
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install continuation");
            active_ = std::move(plan);
            cleanupCount_ = written;
            boundary_.control_.acknowledgeRenderBoundary(*next.position, last);
            boundary_.clockOrigin_ = *next.position;
            boundary_.clockLastMeasure_ = snapshot->measures.back().id;
            boundary_.preRoll_ = 0;
            ++boundary_.clockEpoch_;
            boundary_.clockSyncedSamples_ = 0;
            boundary_.clockConfirmedSamples_ = 0;
            boundary_.clock_ = std::move(nextClock);
            fence_.reset(nextLength);
            fence_.resume();
        }
    }
    else if (boundary_.clock_ && state == PlaybackState::Playing)
        boundary_.synchronizeClock();

    if (boundary_.waitingSkipCleanup_)
    {
        std::size_t written = 0;
        if (!renderer_.render(PlaybackState::Stopped, 1, cleanup_, written))
            throw ScoreError("PlaybackLimitReached", "cannot release MIDI keys after waiting skip");
        cleanupCount_ = written;
        waitingEndPhases_.clear();
        boundary_.waitingSkipCleanup_ = false;
        if (written) return false;
    }

    if (boundary_.waitingTail_ && (changed || state == PlaybackState::WaitingForData))
    {
        const auto tail = *boundary_.waitingTail_;
        const auto tailSnapshot = stream_.readAhead(tail, 1);
        TempoTimeline tailTimeline(*tailSnapshot, options_.sampleRate);
        const double nextBpm = tailTimeline.bpmAtWindowEnd();
        std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
        std::size_t count = 0;
        if (!renderer_.snapshotVoices(voices, count))
            throw ScoreError("PlaybackLimitReached", "cannot snapshot active voices");
        std::vector<VoiceRetime> retimes;
        const auto successor = stream_.skipPosition({tail, "0/1"}, SkipDirection::next, 1);
        if (successor.revision != tailSnapshot->revision || !successor.position)
            throw ScoreError("RevisionConflict", "score changed while waiting");
        if (successor.position->measureId != tail)
        {
            const auto firstPosition = boundary_.waitingResumePosition_.value_or(*successor.position);
            auto snapshot = stream_.readAhead(firstPosition.measureId, options_.maxMeasures);
            const auto last = snapshot->measures.back().id;
            const auto after = stream_.skipPosition({last, "0/1"}, SkipDirection::next, 1);
            if (snapshot->revision != tailSnapshot->revision || after.revision != snapshot->revision || !after.position)
                throw ScoreError("RevisionConflict", "score changed while preparing continuation");
            if (boundary_.waitingResumePosition_)
            {
                const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
                stream_.validatePlaybackRange(firstPosition, snapshot->revision,
                    [&](double bpm, const CandidateNext& next) {
                        validateScoreSchedule(bpm, next, converter_, capabilities, options_.sampleRate,
                                              firstPosition, waitingSamplePhase_);
                    });
            }
            auto plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                stream_, converter_, firstPosition, options_.maxMeasures, options_.sampleRate, 0,
                options_.maxEvents, PlanMode::waitingContinuation, waitingSamplePhase_));
            const auto preRoll = plan->preRollSamples;
            retimes.assign(voices.begin(), voices.begin() + count);
            std::vector<PlannedVoiceEnd> heldEnds;
            for (auto& voice : retimes)
            {
                const auto beats = waitingDurationForSamples(voice.remainingSamples, waitingBpm_,
                                                             options_.sampleRate, waitingEndPhase(voice),
                                                             waitingSamplePhase_);
                if (beats != "0/1")
                {
                    const auto end = samplesToScoreNoteEnd(stream_, *snapshot, options_.maxMeasures,
                        firstPosition, firstPosition, beats, options_.sampleRate, waitingSamplePhase_);
                    voice.remainingSamples = static_cast<std::uint64_t>(end.samples);
                    voice.remainingSamples = withPreparation(voice.remainingSamples,
                                                             static_cast<std::uint64_t>(preRoll));
                    heldEnds.push_back({voice.channel, voice.note, voice.remainingSamples, end.phase});
                }
            }
            if (plan->revision != snapshot->revision || stream_.revision() != snapshot->revision)
                throw ScoreError("RevisionConflict", "score changed while preparing continuation");
            plan->retimes = std::move(retimes);
            plan->voiceEnds.insert(plan->voiceEnds.end(), heldEnds.begin(), heldEnds.end());
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install waiting continuation");
            active_ = std::move(plan);
            cleanupCount_ = written;
            waitingBpm_ = nextBpm;
            if (!boundary_.completeAppendedLocked(*snapshot, firstPosition, options_.sampleRate,
                                                   static_cast<std::uint64_t>(preRoll), waitingSamplePhase_))
                throw ScoreError("RevisionConflict", "waiting continuation became stale");
        }
        else
        {
            retimes = prepareWaitingRetimes(std::span(voices).first(count), waitingBpm_, nextBpm);
            for (std::size_t i = 0; i < retimes.size(); ++i)
            {
                auto& voice = retimes[i];
                const auto end = retimeWaitingDuration(voices[i].remainingSamples, waitingBpm_, nextBpm,
                                                       waitingEndPhase(voice), waitingSamplePhase_);
                voice.remainingSamples = static_cast<std::uint64_t>(end.samples);
                waitingEndPhases_[{voice.channel, voice.note}] = end.phase;
            }
            if (stream_.revision() != tailSnapshot->revision || !renderer_.retime(retimes))
                throw ScoreError("RevisionConflict", "cannot apply waiting tempo");
            waitingBpm_ = nextBpm;
            fence_.resume();
        }
    }
    else if (!boundary_.waitingTail_ && (!boundary_.clock_ || changed))
    {
        if (state == PlaybackState::Paused && !boundary_.clock_ && !initialWaiting)
        {
            std::size_t written = 0;
            if (!renderer_.render(PlaybackState::Stopped, 1, cleanup_, written))
                throw ScoreError("PlaybackLimitReached", "cannot release MIDI keys while paused");
            cleanupCount_ = written;
            active_.reset();
        }
        else
        {
            const auto position = initialWaiting ? *boundary_.initialAppend_ : boundary_.nextUnrenderedPosition();
            const bool restart = !boundary_.clock_;
            const auto mode = initialWaiting ? PlanMode::initialAppend :
                              restart ? PlanMode::startOrSeek : PlanMode::tempoChangeFromLedger;
            const bool preparing = !restart && fence_.samples() < boundary_.preRoll_;
            const auto requestedPreRoll = restart ? options_.preRollSamples :
                preparing ? static_cast<std::int64_t>(boundary_.preRoll_ - fence_.samples()) : 0;
            auto snapshot = stream_.readAhead(position.measureId, options_.maxMeasures);
            if (restart)
            {
                const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
                stream_.validatePlaybackRange(position, snapshot->revision,
                    [&](double bpm, const CandidateNext& next) {
                        validateScoreSchedule(bpm, next, converter_, capabilities, options_.sampleRate, position);
                    });
            }
            const auto priorSamples = preparing ? renderer_.planSample() : 0;
            if (priorSamples > std::numeric_limits<std::int64_t>::max() - requestedPreRoll)
                throw ScoreError("PlaybackLimitReached", "preparation exceeds sample range");
            auto plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                stream_, converter_, position, options_.maxMeasures, options_.sampleRate,
                requestedPreRoll + priorSamples,
                options_.maxEvents, mode));
            if (preparing && renderer_.canContinuePreparation(*plan->plan))
            {
                plan->retainPreparation = true;
                plan->preRollSamples -= priorSamples;
                for (auto& end : plan->voiceEnds) end.sample -= static_cast<std::uint64_t>(priorSamples);
            }
            else if (preparing)
                plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                    stream_, converter_, position, options_.maxMeasures, options_.sampleRate,
                    requestedPreRoll, options_.maxEvents, mode));
            const auto preRoll = plan->preRollSamples;
            if (plan->revision != snapshot->revision || plan->revision != stream_.revision())
                throw ScoreError("RevisionConflict", "score changed while preparing playback");
            if (!restart)
            {
                std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
                std::size_t count = 0;
                if (!renderer_.snapshotVoices(voices, count))
                    throw ScoreError("PlaybackLimitReached", "cannot snapshot active voices");
                if (!captured_ || capturedVoices_.size() != count)
                    throw ScoreError("PlaybackUnavailable", "active voice durations were not captured before the edit");
                for (std::size_t i = 0; i < count; ++i)
                {
                    auto voice = voices[i];
                    const auto captured = std::find_if(capturedVoices_.begin(), capturedVoices_.end(),
                        [&](const CapturedVoice& item) {
                            return item.channel == voice.channel && item.note == voice.note;
                        });
                    if (captured == capturedVoices_.end())
                        throw ScoreError("PlaybackUnavailable", "active voice snapshot changed during the edit");
                    if (voice.remainingSamples || captured->beats != "0/1")
                    {
                        const auto end = captured->beats == "0/1" ? ScoreSampleEnd{0, "0/1"} :
                            samplesToScoreNoteEnd(stream_, *snapshot, options_.maxMeasures, position,
                                                 position, captured->beats, options_.sampleRate);
                        voice.remainingSamples = static_cast<std::uint64_t>(end.samples);
                        voice.remainingSamples = withPreparation(voice.remainingSamples,
                                                                 static_cast<std::uint64_t>(preRoll));
                        plan->voiceEnds.push_back({voice.channel, voice.note, voice.remainingSamples, end.phase});
                    }
                    plan->retimes.push_back(voice);
                }
            }
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install playback plan");
            active_ = std::move(plan);
            cleanupCount_ = written;
            boundary_.configureClockLocked(*snapshot, position, options_.sampleRate, preRoll);
            if (initialWaiting)
            {
                boundary_.control_.appended(position);
                boundary_.initialAppend_.reset();
                boundary_.publish({});
            }
            captured_ = false;
        }
    }
    serviced_ = boundary_.generation_.load(std::memory_order_acquire);
    return true;
}
}
