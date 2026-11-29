#include "playback_runtime.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace humming
{
PlaybackRuntime::PlaybackRuntime(ScoreStream& stream, PlaybackRuntimeOptions options)
    : stream_(stream), converter_(options.profile), options_(std::move(options)),
      boundary_(stream_, fence_), commands_(stream_, converter_.capabilities(), boundary_)
{
    if (options_.sampleRate <= 0 || options_.preRollSamples < 0 ||
        !options_.maxMeasures || !options_.maxEvents)
        throw std::invalid_argument("invalid playback runtime options");
    worker_ = std::thread([this] { run(); });
}

PlaybackRuntime::~PlaybackRuntime()
{
    closing_.store(true, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
}

std::string PlaybackRuntime::lastError() const
{
    std::lock_guard lock(errorMutex_);
    return error_;
}

bool PlaybackRuntime::shutdownReady()
{
    auto lease = boundary_.acquireWorkerLease();
    return boundary_.control_.state() == PlaybackState::Stopped &&
           boundary_.stopSettled_.load(std::memory_order_acquire) && cleanupCount_ == 0;
}

bool PlaybackRuntime::render(std::uint32_t frames, std::span<RenderMidiEvent> output,
                             std::size_t& written, std::uint32_t& consumed) noexcept
{
    written = 0;
    consumed = 0;
    if (!frames || !fence_.tryBeginMaintenance()) return false;
    if (cleanupCount_)
    {
        if (output.size() < cleanupCount_) { fence_.finishMaintenance(); return false; }
        std::copy_n(cleanup_.begin(), cleanupCount_, output.begin());
        written = cleanupCount_;
        cleanupCount_ = 0;
        fence_.finishMaintenance();
        wake_.store(true, std::memory_order_release);
        return true;
    }
    const auto state = boundary_.renderState_.load(std::memory_order_acquire);
    if (state == PlaybackState::Stopped)
    {
        const bool settled = boundary_.stopSettled_.load(std::memory_order_acquire);
        fence_.finishMaintenance();
        if (settled) consumed = frames;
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
    fence_.finishBlock(ok && playing);
    if (ok) consumed = actual;
    if (end) wake_.store(true, std::memory_order_release);
    return ok;
}

void PlaybackRuntime::run() noexcept
{
    while (!closing_.load(std::memory_order_acquire))
    {
        if (wake_.exchange(false, std::memory_order_acq_rel) ||
            boundary_.generation_.load(std::memory_order_acquire) != serviced_)
        {
            const auto attempted = boundary_.generation_.load(std::memory_order_acquire);
            try
            {
                if (service())
                {
                    std::lock_guard lock(errorMutex_);
                    error_.clear();
                }
            }
            catch (const std::exception& e)
            {
                auto lease = boundary_.acquireWorkerLease();
                if (boundary_.generation_.load(std::memory_order_acquire) == attempted)
                    fence_.suspend();
                std::lock_guard lock(errorMutex_);
                error_ = e.what();
                serviced_ = attempted;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

bool PlaybackRuntime::service()
{
    auto lease = boundary_.acquireWorkerLease();
    const auto atEnd = [this](const ReadAhead& snapshot) {
        const auto& last = snapshot.measures.back().id;
        const auto next = stream_.skipPosition({last, "0/1"}, SkipDirection::next, 1);
        if (next.revision != snapshot.revision || !next.position)
            throw ScoreError("RevisionConflict", "score changed while checking playback window");
        return next.position->measureId == last;
    };
    if (cleanupCount_) return false;
    PlaybackNotice notice{};
    while (boundary_.takeNotice(notice)) {}
    const bool changed = boundary_.takeScoreChange();
    auto state = boundary_.control_.state();
    if (state == PlaybackState::Stopped)
    {
        std::size_t written = 0;
        if (!renderer_.render(PlaybackState::Stopped, 1, cleanup_, written))
            throw ScoreError("PlaybackLimitReached", "cannot release active MIDI keys");
        cleanupCount_ = written;
        active_.reset();
        boundary_.stopSettled_.store(true, std::memory_order_release);
        serviced_ = boundary_.generation_.load(std::memory_order_acquire);
        return true;
    }

    if (state == PlaybackState::Playing && boundary_.clock_ && fence_.remaining() == 0)
    {
        const auto last = boundary_.clockLastMeasure_;
        const auto next = stream_.skipPosition({last, "0/1"}, SkipDirection::next, 1);
        if (!next.position) throw ScoreError("InvalidPosition", "cannot find playback successor");
        if (next.position->measureId == last)
        {
            waitingBpm_ = boundary_.clock_->bpmAtWindowEnd();
            boundary_.reachedEndLocked();
            state = boundary_.control_.state();
        }
        else
        {
            auto snapshot = stream_.readAhead(next.position->measureId, options_.maxMeasures);
            const bool snapshotAtEnd = atEnd(*snapshot);
            auto plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                stream_, converter_, *next.position, options_.maxMeasures, options_.sampleRate, 0,
                options_.maxEvents, PlanMode::continuation));
            if (plan->revision != snapshot->revision || plan->revision != stream_.revision())
                throw ScoreError("RevisionConflict", "continuation changed while preparing");
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install continuation");
            active_ = std::move(plan);
            activeAtEnd_ = snapshotAtEnd;
            cleanupCount_ = written;
            boundary_.control_.acknowledgeRenderBoundary(*next.position, last);
            boundary_.configureClockLocked(*snapshot, *next.position, options_.sampleRate, 0);
        }
    }
    else if (boundary_.clock_ && state == PlaybackState::Playing)
        boundary_.synchronizeClock();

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
        auto retimes = prepareWaitingRetimes(std::span(voices).first(count), waitingBpm_, nextBpm);
        const auto successor = stream_.skipPosition({tail, "0/1"}, SkipDirection::next, 1);
        if (successor.revision != tailSnapshot->revision || !successor.position)
            throw ScoreError("RevisionConflict", "score changed while waiting");
        if (successor.position->measureId != tail)
        {
            auto snapshot = stream_.readAhead(successor.position->measureId, options_.maxMeasures);
            const auto last = snapshot->measures.back().id;
            const auto after = stream_.skipPosition({last, "0/1"}, SkipDirection::next, 1);
            if (snapshot->revision != tailSnapshot->revision || after.revision != snapshot->revision || !after.position)
                throw ScoreError("RevisionConflict", "score changed while preparing continuation");
            TempoTimeline timeline(*snapshot, options_.sampleRate);
            retimes = prepareWaitingContinuationRetimes(retimes, nextBpm, timeline, *successor.position,
                                                        after.position->measureId == last);
            auto plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                stream_, converter_, *successor.position, options_.maxMeasures, options_.sampleRate, 0,
                options_.maxEvents, PlanMode::continuation));
            if (plan->revision != snapshot->revision || stream_.revision() != snapshot->revision)
                throw ScoreError("RevisionConflict", "score changed while preparing continuation");
            plan->retimes = std::move(retimes);
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install waiting continuation");
            active_ = std::move(plan);
            activeAtEnd_ = after.position->measureId == last;
            cleanupCount_ = written;
            waitingBpm_ = nextBpm;
            if (!boundary_.completeAppendedLocked(*snapshot, *successor.position, options_.sampleRate))
                throw ScoreError("RevisionConflict", "waiting continuation became stale");
        }
        else
        {
            if (stream_.revision() != tailSnapshot->revision || !renderer_.retime(retimes))
                throw ScoreError("RevisionConflict", "cannot apply waiting tempo");
            waitingBpm_ = nextBpm;
            fence_.resume();
        }
    }
    else if (!boundary_.waitingTail_ && (!boundary_.clock_ || changed))
    {
        if (state == PlaybackState::Paused && !boundary_.clock_)
        {
            std::size_t written = 0;
            if (!renderer_.render(PlaybackState::Stopped, 1, cleanup_, written))
                throw ScoreError("PlaybackLimitReached", "cannot release MIDI keys while paused");
            cleanupCount_ = written;
            active_.reset();
        }
        else
        {
            const auto position = boundary_.nextUnrenderedPosition();
            const bool restart = !boundary_.clock_;
            const auto mode = restart ? PlanMode::startOrSeek : PlanMode::tempoChangeFromLedger;
            const auto preRoll = restart ? options_.preRollSamples : 0;
            auto snapshot = stream_.readAhead(position.measureId, options_.maxMeasures);
            const bool snapshotAtEnd = atEnd(*snapshot);
            auto plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
                stream_, converter_, position, options_.maxMeasures, options_.sampleRate, preRoll,
                options_.maxEvents, mode));
            if (plan->revision != snapshot->revision || plan->revision != stream_.revision())
                throw ScoreError("RevisionConflict", "score changed while preparing playback");
            if (!restart)
            {
                std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
                std::size_t count = 0;
                if (!renderer_.snapshotVoices(voices, count))
                    throw ScoreError("PlaybackLimitReached", "cannot snapshot active voices");
                TempoTimeline timeline(*snapshot, options_.sampleRate);
                for (std::size_t i = 0; i < count; ++i)
                {
                    auto voice = voices[i];
                    if (voice.remainingSamples)
                    {
                        const auto beats = boundary_.clock_->durationForSamples(position, voice.remainingSamples, activeAtEnd_);
                        voice.remainingSamples = static_cast<std::uint64_t>(
                            timeline.samplesForDuration(position, beats, snapshotAtEnd));
                    }
                    plan->retimes.push_back(voice);
                }
            }
            std::size_t written = 0;
            if (!installScorePlan(renderer_, *plan, snapshot->revision, cleanup_, written))
                throw ScoreError("PlaybackScheduleConflict", "cannot install playback plan");
            active_ = std::move(plan);
            activeAtEnd_ = snapshotAtEnd;
            cleanupCount_ = written;
            boundary_.configureClockLocked(*snapshot, position, options_.sampleRate, preRoll);
        }
    }
    serviced_ = boundary_.generation_.load(std::memory_order_acquire);
    return true;
}
}
