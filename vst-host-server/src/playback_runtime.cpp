#include "playback_runtime.h"
#include "score_schedule_validation.h"
#include "beat_fraction.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>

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
std::optional<std::string> voiceSource(const PreparedScorePlan* plan, const VoiceRetime& voice,
                                       std::uint64_t rendered)
{
    if (plan)
        for (const auto& end : plan->voiceEnds)
            if (end.channel == voice.channel && end.note == voice.note &&
                end.sample >= rendered && end.sample - rendered == voice.remainingSamples)
                return end.sourceMeasureId;
    return std::nullopt;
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
        if (captured_ && boundary_.clock_)
        {
            const auto start = boundary_.nextUnrenderedPosition();
            const auto currentBpm = boundary_.control_.currentTempo();
            std::optional<std::string> after;
            std::optional<CandidateMeasure> first;
            while (const auto candidate = next(after))
            {
                after = candidate->measure.orderKey;
                if (candidate->measure.id == start.measureId) { first = candidate; break; }
            }
            if (!first) throw ScoreError("PlaybackUnavailable", "playback position missing from candidate");
            const CandidateNext future = [&](const std::optional<std::string>& key) {
                return key ? next(key) : first;
            };
            std::vector<SoundingValidationVoice> sounding;
            for (const auto& voice : capturedVoices_)
                sounding.push_back({voice.channel, voice.note, voice.beats});
            validateScoreSchedule(currentBpm, future, converter_,
                                  stream_.compatibleCapabilities(converter_.capabilities()),
                                  options_.sampleRate, start, capturedSamplePhase_, sounding);
        }
        if (!boundary_.waitingTail_ && !boundary_.detachedWaiting_) return;
        const auto waitingBpm = boundary_.control_.currentTempo();
        std::optional<std::string> after;
        std::optional<CandidateMeasure> firstFuture;
        while (const auto candidate = next(after))
        {
            after = candidate->measure.orderKey;
            if (candidate->waitingFuture)
            {
                firstFuture = candidate;
                break;
            }
        }
        if (!firstFuture) return;
        const CandidateNext future = [&](const std::optional<std::string>& key) {
            return key ? next(key) : firstFuture;
        };
        std::vector<SoundingValidationVoice> sounding;
        sounding.reserve(capturedWaitingVoices_.size());
        for (const auto& voice : capturedWaitingVoices_)
            sounding.push_back({voice.channel, voice.note, voice.beats});
        validateScoreSchedule(waitingBpm, future, converter_,
                              stream_.compatibleCapabilities(converter_.capabilities()),
                              options_.sampleRate, ScorePosition{firstFuture->measure.id, "0/1"},
                              waitingSamplePhase_, sounding);
    });
    boundary_.beforeChange_ = [this] { captureVoiceDurations(); };
    boundary_.validateTempo_ = [this](double bpm, std::int64_t revision) {
        const bool waiting = boundary_.waitingTail_ || boundary_.detachedWaiting_;
        ScorePosition position;
        if (waiting)
        {
            if (!boundary_.waitingTail_)
            {
                if (stream_.revision() != revision)
                    throw ScoreError("RevisionConflict", "score changed while validating playback tempo");
                return;
            }
            const auto next = stream_.skipPosition({*boundary_.waitingTail_, "0/1"},
                                                   SkipDirection::next, 1);
            if (next.revision != revision)
                throw ScoreError("RevisionConflict", "score changed while validating playback tempo");
            if (!next.position || next.position->measureId == *boundary_.waitingTail_)
                return;
            position = *next.position;
        }
        else position = boundary_.nextUnrenderedPosition();
        const auto phase = waiting ? waitingSamplePhase_ : capturedSamplePhase_;
        std::vector<SoundingValidationVoice> sounding;
        if (waiting)
        {
            sounding.reserve(capturedWaitingVoices_.size());
            for (const auto& voice : capturedWaitingVoices_)
                sounding.push_back({voice.channel, voice.note, voice.beats});
        }
        else if (captured_ && boundary_.clock_)
        {
            sounding.reserve(capturedVoices_.size());
            for (const auto& voice : capturedVoices_)
                sounding.push_back({voice.channel, voice.note, voice.beats});
        }
        const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
        stream_.validatePlaybackRange(position, revision, [&](double, const CandidateNext& next) {
            validateScoreSchedule(bpm, next, converter_, capabilities, options_.sampleRate,
                                  position, phase, sounding, true);
        });
    };
    boundary_.afterDeletion_ = [this](const std::vector<std::string>& ids) {
        if (waitingPendingSource_ &&
            std::find(ids.begin(), ids.end(), *waitingPendingSource_) != ids.end())
            cancelWaitingPending_ = true;
        if (capturedPending_ && capturedPending_->sourceMeasureId &&
            std::find(ids.begin(), ids.end(), *capturedPending_->sourceMeasureId) != ids.end())
        {
            cancelWaitingPending_ = true;
            capturedPending_.reset();
        }
    };
    boundary_.synchronizePlan_ = [this] { reconcileContinuous(); reconcileTail(); };
    boundary_.prepareTailEdit_ = [this] { reconcileTail(true); };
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

std::unique_ptr<PlaybackRuntime::ContinuousSlot> PlaybackRuntime::buildContinuousSlot(
    const ScorePosition& origin, const std::string& phase, PlanMode mode,
    std::int64_t preRoll, std::uint64_t generation, const std::optional<std::string>& guard,
    double initialBpm)
{
    const bool starting = mode == PlanMode::startOrSeek || mode == PlanMode::initialAppend ||
                          mode == PlanMode::waitingContinuation || mode == PlanMode::tempoChangeFromLedger;
    auto read = readContinuousScore(stream_, converter_, origin, options_.maxMeasures,
                                    options_.sampleRate, phase, 512, ScoreReadBudget(options_.maxEvents),
                                    initialBpm);
    auto continuous = [&] {
        try
        {
            return prepareContinuousScore(stream_, read, converter_, generation, 0, preRoll, starting);
        }
        catch (const ScoreError& error)
        {
            auto annotated = error;
            if (!annotated.revision) annotated.revision = read.snapshot->revision;
            throw annotated;
        }
    }();
    if (!continuous.endsAtTail)
    {
        std::array<std::array<bool, 128>, 16> owned{};
        std::set<std::tuple<int, int, std::uint64_t>> ends;
        for (const auto& event : continuous.schedule->events())
        {
            if (event.role != MidiRole::trigger) continue;
            auto& startsHere = owned[event.channel - 1][event.number];
            if (event.message == MidiMessage::noteOn)
                startsHere = event.sample < continuous.absoluteEnd;
            else if (event.message == MidiMessage::noteOff && startsHere)
                ends.emplace(event.channel, event.number, static_cast<std::uint64_t>(event.sample));
        }
        // A look-ahead snapshot also describes future, unowned starts. Only
        // owned voice ends may be carried into the successor's metadata.
        std::erase_if(continuous.voiceEnds, [&](const PlannedVoiceEnd& end) {
            return !ends.contains({end.channel, end.note, end.sample});
        });
    }
    std::unique_ptr<MidiRenderPlan> midi;
    if (continuous.endsAtTail)
        midi = std::make_unique<MidiRenderPlan>(*continuous.schedule);
    else
        midi = std::make_unique<MidiRenderPlan>(*continuous.schedule, 0, continuous.absoluteEnd);
    auto plan = std::make_unique<PreparedScorePlan>(PreparedScorePlan{
        continuous.revision, mode, std::move(midi), {}, std::move(continuous.voiceEnds),
        continuous.preRollSamples});
    auto clock = std::make_unique<TempoTimeline>(*read.snapshot, options_.sampleRate, phase);
    const auto rendered = continuous.absoluteEnd - continuous.preRollSamples;
    auto endPosition = clock->positionAtSample(origin, rendered);
    if (!endPosition && rendered > 0) endPosition = clock->positionAtSample(origin, rendered - 1);
    const auto last = continuous.endsAtTail ? read.snapshot->measures.back().id :
        clock->lastRenderedMeasure(origin, rendered);
    const auto lastMeasure = std::find_if(read.snapshot->measures.begin(), read.snapshot->measures.end(),
        [&](const Measure& measure) { return measure.id == last; });
    if (lastMeasure == read.snapshot->measures.end())
        throw ScoreError("InvalidScore", "rendered measure is outside the prepared snapshot");
    // The generation invalidates this guard if a command changes the score or transport.
    auto endGuard = last;
    if (guard && *guard != last && stream_.getMeasure(*guard).orderKey >= lastMeasure->orderKey)
        endGuard = *guard;
    if (stream_.revision() != read.snapshot->revision)
        throw ScoreError("RevisionConflict", "score changed while preparing playback guard");
    return std::make_unique<ContinuousSlot>(ContinuousSlot{
        std::move(plan), std::move(clock), std::move(read.snapshot), origin,
        std::move(continuous.nextPosition), std::move(continuous.nextSamplePhase),
        std::move(endPosition), std::move(endGuard),
        static_cast<std::uint64_t>(continuous.absoluteEnd), generation, 0, std::move(read.warnings)});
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
    auto lease = boundary_.acquireMetadataLease();
    if (boundary_.failureGate_.failureReported()) return SaveReadiness::unavailable;
    if (boundary_.control_.state() != PlaybackState::Stopped) return SaveReadiness::notStopped;
    // Keep the command mutex while checking stopped-only render data, so a new
    // start cannot turn a readiness poll into an active-playback fence lease.
    fence_.acquire();
    const bool settled = !(boundary_.lastError_ || !boundary_.stopSettled_.load(std::memory_order_acquire) ||
        cleanupCount_ != 0 ||
        confirmedStop_.load(std::memory_order_acquire) != boundary_.generation_.load(std::memory_order_acquire) ||
        (requireFinishedBlock && inFlight_.load(std::memory_order_acquire) != 0));
    fence_.release();
    return settled ? SaveReadiness::ready : SaveReadiness::notSettled;
}

SaveReadiness PlaybackRuntime::stopSaveRejection() const noexcept
{
    if (boundary_.failureGate_.failureReported()) return SaveReadiness::unavailable;
    return boundary_.reportedState_.load(std::memory_order_acquire) == PlaybackState::Stopped
        ? SaveReadiness::notSettled : SaveReadiness::notStopped;
}

void PlaybackRuntime::captureVoiceDurations()
{
    capturedWaitingVoices_.clear();
    if (boundary_.waitingTail_ || boundary_.detachedWaiting_)
    {
        std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
        std::size_t count = 0;
        if (!renderer_.snapshotVoices(voices, count))
            throw ScoreError("PlaybackLimitReached", "cannot snapshot waiting voices");
        capturedWaitingVoices_.reserve(count);
        for (const auto& voice : std::span(voices).first(count))
            capturedWaitingVoices_.push_back({voice.channel, voice.note,
                waitingDurationForSamples(voice.remainingSamples, waitingBpm_, options_.sampleRate,
                                          waitingEndPhase(voice), waitingSamplePhase_)});
        return;
    }
    if (!boundary_.clock_ || boundary_.waitingTail_) return;
    const auto revision = stream_.revision();
    if (captured_ && fence_.suspended()) return;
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
    const auto phase = active_ && active_->replacePending && rendered == 0 ? waitingSamplePhase_ : "0/1";
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto remaining = voices[i].remainingSamples > preparationLeft
            ? voices[i].remainingSamples - preparationLeft : 0;
        captured.push_back({voices[i].channel, voices[i].note,
                            durationForScoreSamples(stream_, *snapshot, options_.maxMeasures,
                                                    position, remaining, options_.sampleRate,
                                                    voiceEndPhase(active_.get(), voices[i], rendered), phase,
                                                    boundary_.control_.currentTempo())});
    }
    std::optional<CapturedVoice> capturedPending;
    VoiceRetime pending{};
    if (active_ && active_->replacePending && rendered == 0 && renderer_.pendingStart(pending))
    {
        const auto remaining = pending.remainingSamples > preparationLeft
            ? pending.remainingSamples - preparationLeft : 0;
        capturedPending = CapturedVoice{pending.channel, pending.note,
            durationForScoreSamples(stream_, *snapshot, options_.maxMeasures, position, remaining,
                                    options_.sampleRate, voiceEndPhase(active_.get(), pending, rendered), phase,
                                    boundary_.control_.currentTempo()),
            voiceSource(active_.get(), pending, rendered)};
    }
    if (stream_.revision() != revision)
        throw ScoreError("RevisionConflict", "score changed while capturing voices");
    capturedVoices_ = std::move(captured);
    capturedPending_ = std::move(capturedPending);
    capturedSamplePhase_ = phase;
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
    auto* const successor = publishedSlot_.load(std::memory_order_acquire);
    if (state == PlaybackState::Playing && fence_.remaining() == 0 &&
        renderContinuous_ && renderHasNext_ && successor &&
        successor->generation == boundary_.generation_.load(std::memory_order_acquire))
    {
        if (!renderer_.attach(*successor->plan->plan))
        {
            continuousFailed_ = true;
            wake_.store(true, std::memory_order_release);
            fence_.finishMaintenance();
            return false;
        }
        fence_.reset(successor->length);
        renderEpoch_ = successor->epoch;
        renderHasNext_ = successor->next.has_value();
        publishedSlot_.store(nullptr, std::memory_order_relaxed);
        // No subsequent audio access to the slot's metadata. The MIDI plan
        // remains attached until a later handoff or an explicit command.
        switchedSlot_.store(successor, std::memory_order_release);
    }
    const auto available = fence_.remaining();
    VoiceRetime tailPending{};
    const bool tailCanStart = renderer_.pendingStart(tailPending);
    const bool tail = state == PlaybackState::Playing && available == 0 && renderContinuous_ &&
        !renderHasNext_ &&
        (renderer_.drained() || tailCanStart);
    const bool pendingWaitingStart = (state == PlaybackState::WaitingForData || tail) && !renderer_.drained();
    const auto actual = state == PlaybackState::Playing && !tail
        ? static_cast<std::uint32_t>(std::min<std::uint64_t>(frames, available))
        : pendingWaitingStart ? 1U : frames;
    const bool trackTail = renderTrackTail_ &&
        (tail || state == PlaybackState::WaitingForData);
    if (!actual || (trackTail && actual > std::numeric_limits<std::uint64_t>::max() - tailSamples_))
    {
        wake_.store(true, std::memory_order_release);
        fence_.finishMaintenance();
        return false;
    }
    const bool playing = state == PlaybackState::Playing && !tail;
    if (!fence_.beginBlockInMaintenance(actual, !playing))
    {
        fence_.finishMaintenance();
        return false;
    }
    // Mutating commands hold this fence. The only unfenced state transition is
    // Playing -> WaitingForData at an acknowledged tail; both render the same
    // existing voices here, so metadata reconciliation cannot refuse a block.
    const RealtimeMidi::Segment segment{nullptr, actual};
    const bool ok = playing ? renderer_.renderSegments(std::span(&segment, 1), output, written)
                            : renderer_.render(tail ? PlaybackState::WaitingForData : state, actual, output, written);
    const bool end = ok && playing && fence_.remaining() == actual;
    if (ok)
    {
        receipt = nextReceipt_++;
        wakeAfterAck_.store(end || pendingWaitingStart || tail, std::memory_order_relaxed);
        clockAfterAck_.store(playing, std::memory_order_relaxed);
        pendingTailEpoch_ = (tail || (end && renderContinuous_ && !renderHasNext_)) ? renderEpoch_ : 0;
        if (playing)
        {
            pendingEpoch_ = renderEpoch_;
            pendingGeneration_ = boundary_.generation_.load(std::memory_order_relaxed);
            pendingSamples_ = fence_.samples() + actual;
        }
        inFlight_.store(receipt, std::memory_order_release);
        if (trackTail) tailSamples_ += actual;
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
        const bool wake = wakeAfterAck_.exchange(false, std::memory_order_relaxed) || pendingStop_ != 0 ||
                          needsContinuousRead_.load(std::memory_order_acquire);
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
        if (pendingTailEpoch_)
        {
            tailReachedEpoch_.store(pendingTailEpoch_, std::memory_order_release);
            pendingTailEpoch_ = 0;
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
    std::shared_ptr<const TempoTimeline> clock;
    ScorePosition origin;
    std::uint64_t preRoll = 0;
    {
        auto lease = boundary_.acquireMetadataLease();
        reconcileContinuous();
        const auto state = boundary_.control_.state();
        if (epoch == boundary_.clockEpoch_ && boundary_.clock_ &&
            (state == PlaybackState::Playing || state == PlaybackState::Paused))
        {
            if (samples <= boundary_.clockConfirmedSamples_) return;
            clock = boundary_.clock_;
            origin = boundary_.clockOrigin_;
            preRoll = boundary_.preRoll_;
        }
        else if (epoch == boundary_.retiredEpoch_ && boundary_.retiredClock_)
        {
            if (samples <= boundary_.retiredConfirmedSamples_) return;
            clock = boundary_.retiredClock_;
            origin = boundary_.retiredClockOrigin_;
            preRoll = boundary_.retiredPreRoll_;
        }
        else return;
    }
    std::optional<ScorePosition> next;
    if (samples > preRoll)
    {
        const auto rendered = static_cast<std::int64_t>(samples - preRoll);
        next = clock->positionAtSample(origin, rendered);
        if (!next && rendered > 0) next = clock->positionAtSample(origin, rendered - 1);
    }
    auto lease = boundary_.acquireMetadataLease();
    reconcileContinuous();
    const auto state = boundary_.control_.state();
    const bool current = epoch == boundary_.clockEpoch_ && clock == boundary_.clock_ &&
                         (state == PlaybackState::Playing || state == PlaybackState::Paused);
    const bool retired = !current && epoch == boundary_.retiredEpoch_ && clock == boundary_.retiredClock_;
    if (!current && !retired) return;
    auto& confirmed = current ? boundary_.clockConfirmedSamples_ : boundary_.retiredConfirmedSamples_;
    if (samples <= confirmed) return;
    if (next)
    {
        const bool currentGeneration = generation == boundary_.generation_.load(std::memory_order_acquire);
        if ((current && currentGeneration) || (retired && !boundary_.clock_))
            boundary_.control_.observeTempo(clock->bpmAt(*next));
        boundary_.confirmedPosition_ = std::move(next);
        if (current) boundary_.selectedSeekPosition_.reset();
    }
    confirmed = samples;
}

void PlaybackRuntime::updateConfirmedPositionLocked(bool synchronizeControl)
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
    confirmProgressLocked(epoch, generation, samples, synchronizeControl);
}

void PlaybackRuntime::confirmBeforeFailureLocked() noexcept
{
    try
    {
        if (clockDirty_.exchange(false, std::memory_order_acq_rel))
        {
            if (options_.beforeFailureConfirmation) options_.beforeFailureConfirmation();
            updateConfirmedPositionLocked(!continuousActive_);
        }
    }
    catch (...)
    {
        // Keep the last confirmed position and publish the original failure.
    }
}

void PlaybackRuntime::confirmProgressLocked(std::uint64_t epoch, std::uint64_t generation,
                                            std::uint64_t samples, bool synchronizeControl)
{
    const auto state = boundary_.control_.state();
    const bool current = epoch == boundary_.clockEpoch_ && boundary_.clock_ &&
                         (state == PlaybackState::Playing || state == PlaybackState::Paused);
    const bool retired = !current && epoch == boundary_.retiredEpoch_ && boundary_.retiredClock_;
    if (!current && !retired) return;
    auto& confirmedSamples = current ? boundary_.clockConfirmedSamples_ : boundary_.retiredConfirmedSamples_;
    const auto preRoll = current ? boundary_.preRoll_ : boundary_.retiredPreRoll_;
    const auto& clock = current ? boundary_.clock_ : boundary_.retiredClock_;
    const auto& origin = current ? boundary_.clockOrigin_ : boundary_.retiredClockOrigin_;
    const bool synchronize = synchronizeControl && current && state == PlaybackState::Playing &&
        samples > boundary_.clockSyncedSamples_ &&
        generation == boundary_.generation_.load(std::memory_order_acquire);
    if (samples <= confirmedSamples && !synchronize) return;
    if (samples > preRoll)
    {
        const auto rendered = static_cast<std::int64_t>(samples - preRoll);
        auto next = clock->positionAtSample(origin, rendered);
        if (!next && rendered > 0)
            next = clock->positionAtSample(origin, rendered - 1);
        if (next)
        {
            const bool currentGeneration =
                generation == boundary_.generation_.load(std::memory_order_acquire);
            if ((current && currentGeneration) || (retired && !boundary_.clock_))
                boundary_.control_.observeTempo(clock->bpmAt(*next));
            if (samples > confirmedSamples) boundary_.confirmedPosition_ = *next;
            if (current) boundary_.selectedSeekPosition_.reset();
            if (synchronize)
                boundary_.control_.acknowledgeRenderBoundary(
                    *next, clock->lastRenderedMeasure(origin, rendered));
        }
    }
    confirmedSamples = std::max(confirmedSamples, samples);
    if (synchronize) boundary_.clockSyncedSamples_ = samples;
}

void PlaybackRuntime::reconcileContinuous()
{
    const auto* switched = switchedSlot_.exchange(nullptr, std::memory_order_acquire);
    if (!switched) return;
    if (switched != readySlot_.get() || !active_)
        throw ScoreError("PlaybackUnavailable", "missing continuous plan");
    // Audio cannot attach a successor until the old window's final receipt has
    // been acknowledged. Its validated endpoint can therefore be retired here.
    if (continuousEndPosition_)
    {
        boundary_.confirmedPosition_ = *continuousEndPosition_;
        boundary_.clockConfirmedSamples_ = continuousLength_;
        if (boundary_.clock_)
            boundary_.control_.observeTempo(boundary_.clock_->bpmAt(*continuousEndPosition_));
        if (boundary_.control_.state() == PlaybackState::Playing)
        {
            boundary_.control_.acknowledgeValidatedBoundary(*continuousEndPosition_, continuousEndGuard_);
            boundary_.clockSyncedSamples_ = continuousLength_;
        }
    }
    boundary_.clock_ = std::move(readySlot_->clock);
    boundary_.clockOrigin_ = std::move(readySlot_->origin);
    boundary_.control_.observeTempo(boundary_.clock_->bpmAt(boundary_.clockOrigin_));
    boundary_.clockLastMeasure_ = readySlot_->snapshot->measures.back().id;
    boundary_.preRoll_ = 0;
    boundary_.clockEpoch_ = readySlot_->epoch;
    boundary_.clockSyncedSamples_ = 0;
    boundary_.clockConfirmedSamples_ = 0;
    continuousNext_ = std::move(readySlot_->next);
    continuousNextPhase_ = std::move(readySlot_->nextPhase);
    continuousEndPosition_ = std::move(readySlot_->endPosition);
    continuousEndGuard_ = std::move(readySlot_->endGuard);
    continuousLength_ = readySlot_->length;
    active_ = std::move(readySlot_->plan);
    readySlot_.reset();
    needsContinuousRead_.store(continuousNext_.has_value(), std::memory_order_release);
    if (continuousNext_) wake_.store(true, std::memory_order_release);
}

void PlaybackRuntime::discardContinuousSlot()
{
    // Only explicit control/installation paths call this, with audio excluded.
    publishedSlot_.store(nullptr, std::memory_order_relaxed);
    readySlot_.reset();
}

void PlaybackRuntime::configureContinuousRender(std::uint64_t length)
{
    continuousLength_ = length;
    renderEpoch_ = boundary_.clockEpoch_;
    renderContinuous_ = true;
    renderHasNext_ = continuousNext_.has_value();
    renderTrackTail_ = true;
    tailSamples_ = 0;
    tailCapturePending_ = false;
    tailReachedEpoch_.store(0, std::memory_order_relaxed);
}

void PlaybackRuntime::reconcileTailMetadata()
{
    if (!active_ || !boundary_.clock_ || continuousNext_ ||
        boundary_.control_.state() != PlaybackState::Playing) return;
    updateConfirmedPositionLocked(false);
    waitingBpm_ = boundary_.clock_->bpmAtWindowEnd();
    boundary_.control_.observeTempo(waitingBpm_);
    waitingSamplePhase_ = boundary_.clock_->samplePhaseAtWindowEnd(boundary_.clockOrigin_);
    if (!boundary_.room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto tail = boundary_.clockLastMeasure_;
    boundary_.control_.acknowledgeValidatedBoundary({tail, "0/1"}, continuousEndGuard_);
    boundary_.waitingTail_ = tail;
    boundary_.waitingResumePosition_.reset();
    boundary_.clock_.reset();
    boundary_.control_.reachedEnd();
    boundary_.publish({});
    // Live voice inspection is deferred to the next explicit fenced mutation.
    // Ordinary tail reconciliation does not need ownership of the renderer.
    tailCapturePending_ = true;
}

void PlaybackRuntime::reconcileTail(bool force)
{
    if (!tailCapturePending_ && !tailSamples_ && (!force || !continuousActive_ || continuousNext_ ||
                          fence_.remaining() != 0 || !boundary_.clock_ ||
                          boundary_.control_.state() != PlaybackState::Playing)) return;
    if (!active_ || fence_.remaining() != 0 || continuousNext_ ||
        (!tailCapturePending_ && (!boundary_.clock_ || boundary_.control_.state() != PlaybackState::Playing)))
        throw ScoreError("PlaybackUnavailable", "cannot reconcile score tail");
    std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
    std::size_t count = 0;
    if (!renderer_.snapshotVoices(voices, count))
        throw ScoreError("PlaybackLimitReached", "cannot snapshot waiting voices");
    waitingEndPhases_.clear();
    waitingPendingKey_.reset();
    waitingPendingSource_.reset();
    for (const auto& voice : std::span(voices).first(count))
        waitingEndPhases_[{voice.channel, voice.note}] =
            voiceEndPhase(active_.get(), voice, fence_.samples() + tailSamples_);
    VoiceRetime pending{};
    if (!renderer_.drained())
    {
        if (!renderer_.pendingStart(pending))
            throw ScoreError("PlaybackScheduleConflict", "invalid pending tail events");
        waitingPendingEndPhase_ = voiceEndPhase(active_.get(), pending, fence_.samples() + tailSamples_);
        waitingPendingKey_ = std::make_pair(pending.channel, pending.note);
        waitingPendingSource_ = voiceSource(active_.get(), pending, fence_.samples() + tailSamples_);
    }
    if (!tailCapturePending_) reconcileTailMetadata();
    tailSamples_ = 0;
    renderTrackTail_ = false;
    tailCapturePending_ = false;
    tailReachedEpoch_.store(0, std::memory_order_relaxed);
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
        updateConfirmedPositionLocked(false);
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
                confirmBeforeFailureLocked();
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
                {
                    confirmBeforeFailureLocked();
                    boundary_.failLocked(publicPlaybackError(e));
                }
                serviced_ = attempted;
            }
            catch (const std::exception& e)
            {
                std::cerr << "playback worker failure: " << e.what() << '\n';
                auto lease = boundary_.acquireWorkerLease();
                if (boundary_.generation_.load(std::memory_order_acquire) == attempted)
                {
                    confirmBeforeFailureLocked();
                    boundary_.failLocked(ScoreError("InternalError", "playback preparation failed"));
                }
                serviced_ = attempted;
            }
            catch (...)
            {
                std::cerr << "playback worker failure: unknown exception\n";
                auto lease = boundary_.acquireWorkerLease();
                if (boundary_.generation_.load(std::memory_order_acquire) == attempted)
                {
                    confirmBeforeFailureLocked();
                    boundary_.failLocked(ScoreError("InternalError", "playback preparation failed"));
                }
                serviced_ = attempted;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

bool PlaybackRuntime::serviceContinuous(std::uint64_t& attempted)
{
    auto lease = boundary_.acquireMetadataLease();
    reconcileContinuous();
    const auto generation = boundary_.generation_.load(std::memory_order_acquire);
    const auto state = boundary_.control_.state();
    if (!continuousActive_ || generation != serviced_ ||
        boundary_.changed_.load(std::memory_order_acquire) ||
        (state != PlaybackState::Playing && state != PlaybackState::Paused &&
         state != PlaybackState::WaitingForData))
        return false;
    attempted = generation;
    if (continuousFailed_.exchange(false, std::memory_order_acq_rel))
        throw ScoreError("PlaybackScheduleConflict", "cannot hand off continuous MIDI");
    PlaybackNotice notice{};
    while (boundary_.takeNotice(notice)) {}
    if (state == PlaybackState::Playing && !continuousNext_ && boundary_.clock_ &&
        tailReachedEpoch_.load(std::memory_order_acquire) == boundary_.clockEpoch_)
    {
        const auto epoch = boundary_.clockEpoch_;
        lease.reset();
        if (options_.beforeContinuationRead) options_.beforeContinuationRead();
        lease = boundary_.acquireMetadataLease();
        if (generation == boundary_.generation_.load(std::memory_order_acquire) &&
            epoch == boundary_.clockEpoch_ && boundary_.control_.state() == PlaybackState::Playing)
        {
            reconcileTailMetadata();
            serviced_ = boundary_.generation_.load(std::memory_order_acquire);
        }
        else wake_.store(true, std::memory_order_release);
        return true;
    }
    if (!continuousNext_ || readySlot_ || !boundary_.clock_) return true;
    const auto origin = *continuousNext_;
    const auto phase = continuousNextPhase_;
    const auto epoch = boundary_.clockEpoch_;
    const auto guard = boundary_.control_.editGuard().currentMeasureId;
    const auto originBpm = boundary_.clock_->bpmAt(origin);
    std::unique_ptr<ContinuousSlot> slot;
    std::exception_ptr failure;
    lease.reset();
    try
    {
        if (options_.beforeContinuationRead) options_.beforeContinuationRead();
        const auto revision = stream_.revision();
        slot = buildContinuousSlot(origin, phase, PlanMode::continuation, 0, generation, guard, originBpm);
        if (slot->plan->revision != revision || stream_.revision() != revision)
            throw ScoreError("RevisionConflict", "continuous successor revision changed");
        if (options_.beforeContinuationPublish) options_.beforeContinuationPublish();
    }
    catch (...) { failure = std::current_exception(); }
    lease = boundary_.acquireMetadataLease();
    if (boundary_.failureGate_.failureReported() ||
        boundary_.generation_.load(std::memory_order_acquire) != generation ||
        boundary_.clockEpoch_ != epoch || !continuousActive_ || !continuousNext_ || readySlot_)
    {
        wake_.store(true, std::memory_order_release);
        return true;
    }
    if (failure) std::rethrow_exception(failure);
    std::size_t carried = 0;
    for (const auto& end : active_->voiceEnds)
        if (end.sample >= continuousLength_)
        {
            if (++carried > RealtimeVoices::capacity)
                throw ScoreError("PlaybackLimitReached", "continuous voice metadata limit reached");
            slot->plan->voiceEnds.push_back({
                end.channel, end.note, end.sample - continuousLength_, end.phase, end.sourceMeasureId});
        }
    slot->epoch = epoch + 1;
    boundary_.recordWarnings(slot->warnings);
    readySlot_ = std::move(slot);
    publishedSlot_.store(readySlot_.get(), std::memory_order_release);
    needsContinuousRead_.store(false, std::memory_order_release);
    if (options_.afterContinuationPublish) options_.afterContinuationPublish();
    return true;
}

bool PlaybackRuntime::service(std::uint64_t& attempted)
{
    if (serviceContinuous(attempted)) return true;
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
    if (continuousFailed_)
    {
        continuousFailed_ = false;
        throw ScoreError("PlaybackScheduleConflict", "cannot hand off continuous MIDI");
    }
    if (readySlot_ && readySlot_->generation != boundary_.generation_.load(std::memory_order_acquire))
    {
        discardContinuousSlot();
        needsContinuousRead_.store(continuousNext_.has_value(), std::memory_order_release);
    }
    if (!boundary_.clock_ || changed || state == PlaybackState::Stopped)
    {
        discardContinuousSlot();
        continuousNext_.reset();
        continuousActive_ = false;
        needsContinuousRead_.store(false, std::memory_order_release);
    }
    if (boundary_.pendingSeekValidation_)
    {
        const auto position = *boundary_.pendingSeekValidation_;
        const auto revision = stream_.revision();
        const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
        const auto phase = boundary_.waitingTail_ ? waitingSamplePhase_ : "0/1";
        stream_.validatePlaybackRange(position, revision,
            [&](double bpm, const CandidateNext& next) {
                validateScoreSchedule(bpm, next, converter_, capabilities, options_.sampleRate,
                                      position, phase, {}, true);
            });
        if (state == PlaybackState::Paused)
        {
            auto read = readContinuousScore(stream_, converter_, position, options_.maxMeasures,
                                            options_.sampleRate, phase, 512, ScoreReadBudget(options_.maxEvents));
            if (read.snapshot->revision != revision || stream_.revision() != revision)
                throw ScoreError("RevisionConflict", "score changed while validating playback seek");
            boundary_.recordWarnings(read.warnings);
        }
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
        discardContinuousSlot();
        continuousNext_.reset();
        continuousActive_ = false;
        renderContinuous_ = false;
        renderTrackTail_ = false;
        continuousFailed_ = false;
        captured_ = false;
        capturedPending_.reset();
        waitingPendingKey_.reset();
        waitingPendingSource_.reset();
        cancelWaitingPending_ = false;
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
    const bool initialWaiting = !boundary_.control_.position() && !boundary_.waitingTail_ &&
        !boundary_.detachedWaiting_ &&
        (state == PlaybackState::WaitingForData || state == PlaybackState::Paused);
    if (initialWaiting && !boundary_.initialAppend_)
    {
        serviced_ = boundary_.generation_.load(std::memory_order_acquire);
        return true;
    }

    if (continuousActive_ && continuousNext_ && !readySlot_ && !changed &&
        (state == PlaybackState::Playing || state == PlaybackState::Paused))
    {
        serviced_ = boundary_.generation_.load(std::memory_order_acquire);
        lease.reset();
        return serviceContinuous(attempted);
    }

    if (state == PlaybackState::Playing && boundary_.clock_ && fence_.remaining() == 0 && !changed)
    {
        if (!active_) throw ScoreError("PlaybackUnavailable", "playback clock has no active plan");
        if (continuousActive_ && continuousNext_)
        {
            serviced_ = boundary_.generation_.load(std::memory_order_acquire);
            return true;
        }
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
                    options_.maxEvents, PlanMode::continuation, samplePhase, endBpm));
                if (plan->revision != snapshot->revision || plan->revision != revision)
                    throw ScoreError("RevisionConflict", "continuation changed while preparing");
                nextClock = std::make_unique<TempoTimeline>(
                    *snapshot, options_.sampleRate, *next.position, endBpm, samplePhase);
                const auto length = nextClock->samplesToWindowEnd(*next.position);
                if (length <= 0) throw ScoreError("PlaybackLimitReached", "playback window is shorter than one sample");
                nextLength = static_cast<std::uint64_t>(length);
            }
            if (options_.beforeContinuationPublish) options_.beforeContinuationPublish();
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
            waitingPendingKey_.reset();
            waitingPendingSource_.reset();
            for (const auto& voice : std::span(voices).first(count))
                waitingEndPhases_[{voice.channel, voice.note}] =
                    voiceEndPhase(active_.get(), voice, fence_.samples());
            VoiceRetime pending{};
            if (!renderer_.drained())
            {
                if (!renderer_.pendingStart(pending))
                    throw ScoreError("PlaybackScheduleConflict", "invalid pending tail events");
                waitingPendingEndPhase_ = voiceEndPhase(active_.get(), pending, fence_.samples());
                waitingPendingKey_ = std::make_pair(pending.channel, pending.note);
                waitingPendingSource_ = voiceSource(active_.get(), pending, fence_.samples());
            }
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
    else if (boundary_.clock_ && state == PlaybackState::Playing && !continuousActive_)
        boundary_.synchronizeClock();

    const bool waitingSkip = boundary_.waitingSkipCleanup_;
    if (cancelWaitingPending_)
    {
        std::size_t written = 0;
        if (!renderer_.cancelPending(cleanup_, written))
            throw ScoreError("PlaybackLimitReached", "cannot release deleted MIDI preparation");
        cleanupCount_ = written;
        waitingPendingKey_.reset();
        waitingPendingSource_.reset();
        cancelWaitingPending_ = false;
        if (written)
        {
            boundary_.changed_.store(true, std::memory_order_release);
            return false;
        }
    }
    if (waitingSkip)
    {
        std::size_t written = 0;
        if (!renderer_.render(PlaybackState::Stopped, 1, cleanup_, written))
            throw ScoreError("PlaybackLimitReached", "cannot release MIDI keys after waiting skip");
        cleanupCount_ = written;
        waitingEndPhases_.clear();
        waitingPendingKey_.reset();
        waitingPendingSource_.reset();
        boundary_.waitingSkipCleanup_ = false;
        if (written)
        {
            boundary_.changed_.store(true, std::memory_order_release);
            return false;
        }
    }

    if ((boundary_.waitingTail_ || boundary_.detachedWaiting_) && waitingPendingKey_ && renderer_.drained())
    {
        waitingEndPhases_[*waitingPendingKey_] = waitingPendingEndPhase_;
        waitingPendingKey_.reset();
        waitingPendingSource_.reset();
    }

    // Writes notify the worker; an idle tail needs no storage polling.
    const bool waitingRewind = state == PlaybackState::Playing &&
        boundary_.waitingResumePosition_.has_value();
    if ((boundary_.waitingTail_ || boundary_.detachedWaiting_) &&
        (changed || waitingSkip || waitingRewind))
    {
        const auto revision = stream_.revision();
        double nextBpm = boundary_.control_.currentTempo();
        std::optional<ScorePosition> successor;
        if (boundary_.waitingTail_)
        {
            const auto tailSnapshot = stream_.readAhead(*boundary_.waitingTail_, 1);
            const auto next = stream_.skipPosition({*boundary_.waitingTail_, "0/1"}, SkipDirection::next, 1);
            if (next.revision != revision || tailSnapshot->revision != revision || !next.position)
                throw ScoreError("RevisionConflict", "score changed while waiting");
            if (next.position->measureId != *boundary_.waitingTail_) successor = next.position;
        }
        else successor = boundary_.initialAppend_;
        std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
        std::size_t count = 0;
        if (!renderer_.snapshotVoices(voices, count))
            throw ScoreError("PlaybackLimitReached", "cannot snapshot active voices");
        std::vector<VoiceRetime> retimes;
        VoiceRetime pending{};
        const bool hasPendingStart = renderer_.pendingStart(pending);
        const bool rewindWhileWaiting = waitingRewind;
        if (successor || rewindWhileWaiting)
        {
            const auto firstPosition = boundary_.waitingResumePosition_
                ? *boundary_.waitingResumePosition_
                : *successor;
            auto snapshot = stream_.readAhead(firstPosition.measureId, options_.maxMeasures);
            const auto last = snapshot->measures.back().id;
            const auto after = stream_.skipPosition({last, "0/1"}, SkipDirection::next, 1);
            if (snapshot->revision != revision || after.revision != snapshot->revision || !after.position)
                throw ScoreError("RevisionConflict", "score changed while preparing continuation");
            if (boundary_.waitingResumePosition_)
            {
                const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
                const auto currentBpm = boundary_.control_.currentTempo();
                stream_.validatePlaybackRange(firstPosition, snapshot->revision,
                    [&](double, const CandidateNext& next) {
                        validateScoreSchedule(currentBpm, next, converter_, capabilities, options_.sampleRate,
                                              firstPosition, waitingSamplePhase_, {}, true);
                    });
            }
            auto slot = buildContinuousSlot(firstPosition, waitingSamplePhase_, PlanMode::waitingContinuation, 0,
                                            boundary_.generation_.load(std::memory_order_acquire),
                                            boundary_.control_.editGuard().currentMeasureId,
                                            boundary_.control_.currentTempo());
            nextBpm = slot->clock->bpmAt(firstPosition);
            auto& plan = slot->plan;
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
                        firstPosition, firstPosition, beats, options_.sampleRate, waitingSamplePhase_,
                        nullptr, nextBpm);
                    voice.remainingSamples = static_cast<std::uint64_t>(end.samples);
                    voice.remainingSamples = withPreparation(voice.remainingSamples,
                                                             static_cast<std::uint64_t>(preRoll));
                    heldEnds.push_back({voice.channel, voice.note, voice.remainingSamples, end.phase});
                }
            }
            if (hasPendingStart)
            {
                const auto beats = waitingDurationForSamples(pending.remainingSamples, waitingBpm_,
                    options_.sampleRate, waitingPendingEndPhase_, waitingSamplePhase_);
                if (beats == "0/1")
                    throw ScoreError("PlaybackLimitReached", "pending note is shorter than one sample");
                const auto end = samplesToScoreNoteEnd(stream_, *snapshot, options_.maxMeasures,
                    firstPosition, firstPosition, beats, options_.sampleRate, waitingSamplePhase_,
                    nullptr, nextBpm);
                pending.remainingSamples = withPreparation(static_cast<std::uint64_t>(end.samples),
                                                           static_cast<std::uint64_t>(preRoll));
                auto combined = renderer_.prependPending(*plan->plan, pending);
                if (!combined || combined->eventCount() > options_.maxEvents)
                    throw ScoreError("PlaybackLimitReached", "cannot combine pending and appended MIDI");
                plan->plan = std::move(combined);
                plan->replacePending = true;
                heldEnds.push_back({pending.channel, pending.note, pending.remainingSamples, end.phase,
                                    waitingPendingSource_});
            }
            if (plan->revision != snapshot->revision || stream_.revision() != snapshot->revision)
                throw ScoreError("RevisionConflict", "score changed while preparing continuation");
            plan->retimes = std::move(retimes);
            plan->voiceEnds.insert(plan->voiceEnds.end(), heldEnds.begin(), heldEnds.end());
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install waiting continuation");
            boundary_.recordWarnings(slot->warnings);
            active_ = std::move(plan);
            cleanupCount_ = written;
            waitingBpm_ = nextBpm;
            waitingPendingKey_.reset();
            waitingPendingSource_.reset();
            if (!boundary_.completeAppendedLocked(*slot->snapshot, firstPosition, options_.sampleRate,
                                                   static_cast<std::uint64_t>(preRoll), waitingSamplePhase_))
                throw ScoreError("RevisionConflict", "waiting continuation became stale");
            fence_.reset(slot->length);
            continuousActive_ = true;
            continuousFailed_ = false;
            continuousNext_ = std::move(slot->next);
            continuousNextPhase_ = std::move(slot->nextPhase);
            continuousEndPosition_ = std::move(slot->endPosition);
            continuousEndGuard_ = std::move(slot->endGuard);
            discardContinuousSlot();
            configureContinuousRender(slot->length);
            needsContinuousRead_.store(continuousNext_.has_value(), std::memory_order_release);
            if (continuousNext_) wake_.store(true, std::memory_order_release);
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
            if (hasPendingStart)
            {
                const auto end = retimeWaitingDuration(pending.remainingSamples, waitingBpm_, nextBpm,
                                                       waitingPendingEndPhase_, waitingSamplePhase_);
                pending.remainingSamples = static_cast<std::uint64_t>(end.samples);
                waitingPendingEndPhase_ = end.phase;
            }
            if (stream_.revision() != revision || !renderer_.retime(retimes))
                throw ScoreError("RevisionConflict", "cannot apply waiting tempo");
            if (hasPendingStart && !renderer_.retimePendingStart(pending))
                throw ScoreError("PlaybackLimitReached", "cannot retime pending tail note");
            waitingBpm_ = nextBpm;
            fence_.resume();
        }
    }
    else if (!boundary_.waitingTail_ && !boundary_.detachedWaiting_ && (!boundary_.clock_ || changed))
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
            const auto phase = !restart && capturedPending_ ? waitingSamplePhase_ : "0/1";
            const auto currentBpm = boundary_.control_.currentTempo();
            auto snapshot = stream_.readAhead(position.measureId, options_.maxMeasures);
            if (restart)
            {
                const auto capabilities = stream_.compatibleCapabilities(converter_.capabilities());
                stream_.validatePlaybackRange(position, snapshot->revision,
                    [&](double, const CandidateNext& next) {
                        validateScoreSchedule(currentBpm, next, converter_, capabilities, options_.sampleRate,
                                              position, "0/1", {}, true);
                    });
                auto slot = buildContinuousSlot(position, "0/1", mode, requestedPreRoll,
                                                boundary_.generation_.load(std::memory_order_acquire),
                                                boundary_.control_.editGuard().currentMeasureId, currentBpm);
                if (slot->plan->revision != snapshot->revision || stream_.revision() != snapshot->revision)
                    throw ScoreError("RevisionConflict", "score changed while preparing playback");
                std::size_t written = 0;
                if (!installScorePlan(renderer_, *slot->plan, snapshot->revision, cleanup_, written))
                    throw ScoreError("PlaybackScheduleConflict", "cannot install playback plan");
                boundary_.recordWarnings(slot->warnings);
                active_ = std::move(slot->plan);
                cleanupCount_ = written;
                boundary_.configureClockLocked(*slot->snapshot, position, options_.sampleRate,
                                              active_->preRollSamples);
                fence_.reset(slot->length);
                continuousActive_ = true;
                continuousFailed_ = false;
                continuousNext_ = std::move(slot->next);
                continuousNextPhase_ = std::move(slot->nextPhase);
                continuousEndPosition_ = std::move(slot->endPosition);
                continuousEndGuard_ = std::move(slot->endGuard);
                discardContinuousSlot();
                configureContinuousRender(slot->length);
                needsContinuousRead_.store(continuousNext_.has_value(), std::memory_order_release);
                if (initialWaiting)
                {
                    boundary_.control_.appended(position);
                    boundary_.initialAppend_.reset();
                    boundary_.publish({});
                }
                captured_ = false;
                capturedPending_.reset();
                serviced_ = boundary_.generation_.load(std::memory_order_acquire);
                if (continuousNext_) wake_.store(true, std::memory_order_release);
                return true;
            }
            const auto priorSamples = preparing ? renderer_.planSample() : 0;
            if (priorSamples > std::numeric_limits<std::int64_t>::max() - requestedPreRoll)
                throw ScoreError("PlaybackLimitReached", "preparation exceeds sample range");
            auto slot = buildContinuousSlot(position, phase, mode, requestedPreRoll + priorSamples,
                                            boundary_.generation_.load(std::memory_order_acquire),
                                            boundary_.control_.editGuard().currentMeasureId, currentBpm);
            if (preparing && renderer_.canContinuePreparation(*slot->plan->plan))
            {
                slot->plan->retainPreparation = true;
                slot->plan->preRollSamples -= priorSamples;
                slot->length -= static_cast<std::uint64_t>(priorSamples);
                for (auto& end : slot->plan->voiceEnds) end.sample -= static_cast<std::uint64_t>(priorSamples);
            }
            else if (preparing)
                slot = buildContinuousSlot(position, phase, mode, requestedPreRoll,
                                           boundary_.generation_.load(std::memory_order_acquire),
                                           boundary_.control_.editGuard().currentMeasureId, currentBpm);
            auto& plan = slot->plan;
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
                                                 position, captured->beats, options_.sampleRate, phase,
                                                 nullptr, currentBpm);
                        voice.remainingSamples = static_cast<std::uint64_t>(end.samples);
                        voice.remainingSamples = withPreparation(voice.remainingSamples,
                                                                 static_cast<std::uint64_t>(preRoll));
                        plan->voiceEnds.push_back({voice.channel, voice.note, voice.remainingSamples, end.phase});
                    }
                    plan->retimes.push_back(voice);
                }
                if (capturedPending_)
                {
                    VoiceRetime pending{};
                    if (!renderer_.pendingStart(pending) ||
                        pending.channel != capturedPending_->channel || pending.note != capturedPending_->note ||
                        capturedPending_->beats == "0/1")
                        throw ScoreError("PlaybackUnavailable", "pending voice changed during the edit");
                    const auto end = samplesToScoreNoteEnd(stream_, *snapshot, options_.maxMeasures,
                        position, position, capturedPending_->beats, options_.sampleRate, phase,
                        nullptr, currentBpm);
                    pending.remainingSamples = withPreparation(static_cast<std::uint64_t>(end.samples),
                                                               static_cast<std::uint64_t>(preRoll));
                    auto combined = renderer_.prependPending(*plan->plan, pending);
                    if (!combined || combined->eventCount() > options_.maxEvents)
                        throw ScoreError("PlaybackLimitReached", "cannot replan pending MIDI");
                    plan->plan = std::move(combined);
                    plan->replacePending = true;
                    plan->retainPreparation = false;
                    plan->voiceEnds.push_back({pending.channel, pending.note, pending.remainingSamples, end.phase,
                                               capturedPending_->sourceMeasureId});
                }
            }
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install playback plan");
            boundary_.recordWarnings(slot->warnings);
            active_ = std::move(plan);
            cleanupCount_ = written;
            boundary_.configureClockLocked(*slot->snapshot, position, options_.sampleRate, preRoll, phase);
            fence_.reset(slot->length);
            continuousActive_ = true;
            continuousFailed_ = false;
            continuousNext_ = std::move(slot->next);
            continuousNextPhase_ = std::move(slot->nextPhase);
            continuousEndPosition_ = std::move(slot->endPosition);
            continuousEndGuard_ = std::move(slot->endGuard);
            discardContinuousSlot();
            configureContinuousRender(slot->length);
            needsContinuousRead_.store(continuousNext_.has_value(), std::memory_order_release);
            if (continuousNext_) wake_.store(true, std::memory_order_release);
            captured_ = false;
            capturedPending_.reset();
        }
    }
    serviced_ = boundary_.generation_.load(std::memory_order_acquire);
    return true;
}
}
