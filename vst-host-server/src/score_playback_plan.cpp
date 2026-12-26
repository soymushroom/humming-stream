#include "score_playback_plan.h"
#include "tempo_timeline.h"

#include <algorithm>
#include <exception>
#include <limits>

namespace humming
{
namespace
{
std::int64_t add(std::int64_t a, std::int64_t b)
{
    if (a < 0 || b < 0 || a > std::numeric_limits<std::int64_t>::max() - b)
        throw ScoreError("PlaybackLimitReached", "sample position exceeds range");
    return a + b;
}

void validatePlannedNote(const ScoreNote& note, const ScorePosition& source, std::size_t index,
                         std::int64_t revision, const NotationCapabilities& capabilities)
{
    auto candidate = note;
    candidate.beatOffset = "0/1";
    const auto errors = validateMeasure({source.measureId, "", {"1/4", {candidate}}}, capabilities);
    if (!errors.empty())
    {
        const bool unsupported = std::all_of(errors.begin(), errors.end(), [](const auto& error) {
            return error.failure == ValidationFailure::unsupportedNotation;
        });
        std::vector<ValidationError> details;
        for (const auto& error : errors) details.push_back({source.measureId, index, error.reason});
        ScoreError failure(unsupported ? "UnsupportedNotation" : "InvalidScore",
                           unsupported ? "unsupported score notation" : "invalid saved score", std::move(details));
        failure.revision = revision;
        failure.position = source;
        throw failure;
    }
}

bool recoverableEventError(const ScoreError& error)
{
    return error.code == "UnsupportedNotation";
}

ScoreError eventWarning(const ScoreError& error, const Measure& measure, const ScoreNote& note,
                        std::size_t index, std::int64_t revision)
{
    auto details = error.details;
    if (details.empty())
        details.push_back({measure.id, index, error.what()});
    ScoreError warning(error.code,
        error.code == "UnsupportedNotation" ? "skipped unsupported score event" : "skipped invalid score event",
        std::move(details));
    warning.revision = revision;
    warning.position = ScorePosition{measure.id, note.beatOffset};
    return warning;
}

ScoreError invalidStoredEvent(const std::exception& error, const Measure& measure, const ScoreNote& note,
                              std::size_t index, std::int64_t revision)
{
    ScoreError failure("InvalidScore", "invalid saved score event",
                       {{measure.id, index, error.what()}});
    failure.revision = revision;
    failure.position = ScorePosition{measure.id, note.beatOffset};
    return failure;
}

bool skippedEvent(const std::set<std::pair<std::string, std::size_t>>& skipped,
                  const std::string& measureId, std::size_t noteIndex)
{
    return skipped.contains({measureId, noteIndex});
}
}

ContinuousScoreRead readContinuousScore(ScoreStream& stream, const HummingbirdMidi& converter,
                                        const ScorePosition& origin, std::size_t measuresPerWindow,
                                        std::int64_t sampleRate, const std::string& samplePhase,
                                        std::int64_t minimumSafeSamples, ScoreReadBudget budget,
                                        std::optional<double> initialBpm)
{
    if (!measuresPerWindow || sampleRate <= 0 || minimumSafeSamples < 0)
        throw ScoreError("InvalidArgument", "invalid continuous read limits");
    const auto lead = maximumMidiLeadSamples(converter, sampleRate);
    const auto capabilities = stream.compatibleCapabilities(converter.capabilities());
    std::shared_ptr<ReadAhead> merged;
    std::vector<ScoreError> warnings;
    std::set<std::pair<std::string, std::size_t>> skipped;
    std::string first = origin.measureId;
    for (;;)
    {
        budget.beginWindow();
        const auto snapshot = stream.readAhead(first, measuresPerWindow, budget.remainingBytes());
        budget.finishWindow(snapshot->bytes);
        if (snapshot->measures.empty()) throw ScoreError("InvalidPosition", "empty read-ahead");
        if (merged && snapshot->revision != merged->revision)
            throw ScoreError("RevisionConflict", "continuous read revision changed");
        for (const auto& measure : snapshot->measures)
            for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
            {
                const auto& note = measure.data.notes[i];
                if (measure.id == origin.measureId)
                {
                    try
                    {
                        if (compareOffsets(note.beatOffset, origin.beatOffset) < 0) continue;
                    }
                    catch (const std::exception& error)
                    {
                        throw invalidStoredEvent(error, measure, note, i, snapshot->revision);
                    }
                }
                try
                {
                    validatePlannedNote(note, {measure.id, note.beatOffset}, i, snapshot->revision, capabilities);
                }
                catch (const ScoreError& error)
                {
                    if (!recoverableEventError(error)) throw;
                    warnings.push_back(eventWarning(error, measure, note, i, snapshot->revision));
                    skipped.emplace(measure.id, i);
                    continue;
                }
                catch (const std::exception& error)
                {
                    throw invalidStoredEvent(error, measure, note, i, snapshot->revision);
                }
                std::vector<MidiAction> actions;
                try
                {
                    actions = converter.convert(note);
                }
                catch (const ScoreError& error)
                {
                    if (!recoverableEventError(error)) throw;
                    warnings.push_back(eventWarning(error, measure, note, i, snapshot->revision));
                    skipped.emplace(measure.id, i);
                    continue;
                }
                catch (const std::exception& error)
                {
                    throw invalidStoredEvent(error, measure, note, i, snapshot->revision);
                }
                try
                {
                    budget.addEvents(actions.size());
                }
                catch (const ScoreError& error)
                {
                    auto annotated = error;
                    if (!annotated.revision) annotated.revision = snapshot->revision;
                    throw annotated;
                }
            }
        if (!merged) merged = std::make_shared<ReadAhead>(*snapshot);
        else
        {
            merged->bytes += snapshot->bytes;
            merged->measures.insert(merged->measures.end(), snapshot->measures.begin(), snapshot->measures.end());
            merged->tempoPoints.insert(merged->tempoPoints.end(), snapshot->tempoPoints.begin(),
                                       snapshot->tempoPoints.end());
        }
        if (initialBpm)
        {
            merged->initialBpm = *initialBpm;
            const auto originMeasure = stream.getMeasure(origin.measureId);
            std::erase_if(merged->tempoPoints, [&](const TempoPoint& point) {
                const auto pointMeasure = stream.getMeasure(point.position.measureId);
                if (pointMeasure.orderKey != originMeasure.orderKey)
                    return pointMeasure.orderKey < originMeasure.orderKey;
                return compareOffsets(point.position.beatOffset, origin.beatOffset) < 0;
            });
        }
        const auto& last = snapshot->measures.back().id;
        const auto next = stream.nextMeasure(last);
        if (next.revision != merged->revision || !next.position)
            throw ScoreError("RevisionConflict", "continuous read successor changed");
        const bool atTail = next.position->measureId == last;
        TempoTimeline timeline(*merged, sampleRate, samplePhase);
        const auto end = timeline.samplesToWindowEnd(origin);
        auto safe = atTail ? end : std::max<std::int64_t>(0, end - lead);
        if (!atTail && safe >= minimumSafeSamples && safe > 0)
        {
            std::vector<std::pair<std::int64_t, std::int64_t>> selections;
            for (const auto& measure : merged->measures)
                for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
                {
                    if (skippedEvent(skipped, measure.id, i)) continue;
                    const auto& note = measure.data.notes[i];
                    if (measure.id == origin.measureId && compareOffsets(note.beatOffset, origin.beatOffset) < 0)
                        continue;
                    const auto onset = timeline.samplesBetween(origin, {measure.id, note.beatOffset});
                    selections.emplace_back(onset - midiSelectionLeadSamples(converter, note, sampleRate), onset);
                }
            std::sort(selections.begin(), selections.end(), [](const auto& a, const auto& b) {
                return a.first > b.first;
            });
            for (const auto& [start, onset] : selections)
                if (start < safe && safe <= onset) safe = start;
        }
        if (atTail || (safe > 0 && safe >= minimumSafeSamples))
        {
            if (stream.revision() != merged->revision)
                throw ScoreError("RevisionConflict", "continuous read revision changed");
            return {std::move(merged), safe, lead, atTail, origin, samplePhase,
                    sampleRate, measuresPerWindow, std::move(budget), std::move(warnings), std::move(skipped)};
        }
        first = next.position->measureId;
    }
}

ContinuousScorePlan prepareContinuousScore(ScoreStream& stream, const ContinuousScoreRead& read,
                                           const HummingbirdMidi& converter, std::uint64_t generation,
                                           std::int64_t absoluteBegin, std::int64_t preRollSamples,
                                           bool allowPreparation)
{
    if (!read.snapshot || read.sampleRate <= 0 || absoluteBegin < 0 || preRollSamples < 0 ||
        (!allowPreparation && preRollSamples != 0))
        throw ScoreError("InvalidArgument", "invalid continuous plan options");
    if (stream.revision() != read.snapshot->revision)
        throw ScoreError("RevisionConflict", "continuous plan revision changed");
    auto budget = read.budget;
    const auto maxEvents = budget.maxEvents();
    const auto& origin = read.origin;
    const auto& samplePhase = read.samplePhase;
    const auto sampleRate = read.sampleRate;
    TempoTimeline timeline(*read.snapshot, sampleRate, samplePhase);
    std::vector<TimedScoreNote> notes;
    std::vector<PlannedVoiceEnd> voiceEnds;
    const auto& skipped = read.skippedEvents;
    for (const auto& measure : read.snapshot->measures)
        for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
        {
            if (skippedEvent(skipped, measure.id, i)) continue;
            const auto& note = measure.data.notes[i];
            if (measure.id == origin.measureId && compareOffsets(note.beatOffset, origin.beatOffset) < 0)
                continue;
            if (notes.size() >= maxEvents) throw ScoreError("PlaybackLimitReached", "continuous note limit reached");
            const ScorePosition start{measure.id, note.beatOffset};
            const auto onset = add(preRollSamples, timeline.samplesBetween(origin, start));
            const auto end = samplesToScoreNoteEnd(stream, *read.snapshot, read.measuresPerWindow,
                                                   origin, start, note.duration, sampleRate,
                                                   samplePhase, &budget, read.snapshot->initialBpm);
            const auto endSample = add(preRollSamples, end.samples);
            if (endSample <= onset) throw ScoreError("PlaybackLimitReached", "note is shorter than one sample");
            const auto actions = converter.convert(note);
            const auto trigger = std::find_if(actions.begin(), actions.end(), [](const MidiAction& action) {
                return action.role == MidiRole::trigger && action.message == MidiMessage::noteOn;
            });
            if (trigger == actions.end()) throw ScoreError("InvalidScore", "missing MIDI trigger");
            notes.push_back({note, onset, endSample});
            voiceEnds.push_back({trigger->channel, trigger->number, static_cast<std::uint64_t>(endSample), end.phase,
                                 measure.id});
        }
    try
    {
        const auto extra = allowPreparation ? requiredMidiPreRoll(converter, notes, sampleRate) : 0;
        preRollSamples = add(preRollSamples, extra);
        for (auto& note : notes)
        {
            note.onsetSample = add(note.onsetSample, extra);
            note.endSample = add(note.endSample, extra);
        }
        for (auto& end : voiceEnds) end.sample += static_cast<std::uint64_t>(extra);
        auto schedule = std::make_unique<MidiSchedule>(converter, notes, sampleRate, maxEvents);
        const auto candidate = add(read.safeSamples, preRollSamples);
        const auto cut = read.atTail ? candidate : schedule->safeSelectionCut(candidate);
        if (cut <= preRollSamples)
            throw ScoreError("ReadAheadLimitReached", "continuous plan cannot advance safely");
        const auto absoluteEnd = add(absoluteBegin, cut);
        const auto nextPosition = read.atTail ? std::optional<ScorePosition>{} :
            timeline.positionAtSample(origin, cut - preRollSamples);
        if (!read.atTail && !nextPosition)
            throw ScoreError("ReadAheadLimitReached", "continuous cut is outside the snapshot");
        if (stream.revision() != read.snapshot->revision)
            throw ScoreError("RevisionConflict", "continuous plan revision changed");
        return {read.snapshot->revision, generation, absoluteBegin, absoluteEnd, origin, samplePhase,
                nextPosition, "0/1", read.atTail, preRollSamples, std::move(schedule), std::move(voiceEnds),
                budget.windows(), budget.bytes(), budget.events()};
    }
    catch (const MidiScheduleCapacityError& error)
    {
        throw ScoreError("PlaybackLimitReached", error.what());
    }
    catch (const std::invalid_argument& error)
    {
        throw ScoreError("PlaybackScheduleConflict", error.what());
    }
}

PreparedScorePlan prepareScorePlan(ScoreStream& stream, const HummingbirdMidi& converter,
                                   const ScorePosition& position, std::size_t maxMeasures,
                                   std::int64_t sampleRate, std::int64_t preRollSamples,
                                   std::size_t maxEvents, PlanMode mode, const std::string& samplePhase,
                                   std::optional<double> initialBpm)
{
    const bool starting = mode == PlanMode::startOrSeek || mode == PlanMode::initialAppend;
    const bool waitingContinuation = mode == PlanMode::waitingContinuation;
    const bool ledgerChange = mode == PlanMode::tempoChangeFromLedger;
    if (preRollSamples < 0 || (!starting && !waitingContinuation && !ledgerChange && preRollSamples != 0) ||
        !maxEvents || (!starting &&
        mode != PlanMode::continuation && !waitingContinuation && mode != PlanMode::tempoChange &&
        mode != PlanMode::tempoChangeFromLedger))
        throw ScoreError("InvalidArgument", "invalid playback plan options");
    auto snapshot = stream.readAhead(position.measureId, maxMeasures);
    if (initialBpm)
    {
        auto anchored = std::make_shared<ReadAhead>(*snapshot);
        anchored->initialBpm = *initialBpm;
        const auto originMeasure = stream.getMeasure(position.measureId);
        std::erase_if(anchored->tempoPoints, [&](const TempoPoint& point) {
            const auto pointMeasure = stream.getMeasure(point.position.measureId);
            if (pointMeasure.orderKey != originMeasure.orderKey)
                return pointMeasure.orderKey < originMeasure.orderKey;
            return compareOffsets(point.position.beatOffset, position.beatOffset) < 0;
        });
        snapshot = std::move(anchored);
    }
    const auto capabilities = stream.compatibleCapabilities(converter.capabilities());
    try
    {
        if (!validPositionOffset(position.beatOffset, snapshot->measures.front().data.timeSignature))
            throw ScoreError("InvalidPosition", "invalid playback position");
        TempoTimeline timeline(*snapshot, sampleRate, samplePhase);
        const auto& last = snapshot->measures.back();
        const auto successor = stream.skipPosition({last.id, "0/1"}, SkipDirection::next, 1);
        if (successor.revision != snapshot->revision)
            throw ScoreError("RevisionConflict", "score changed while preparing playback");
        std::vector<TimedScoreNote> notes;
        std::vector<VoiceRetime> retimes;
        std::vector<PlannedVoiceEnd> voiceEnds;
        const auto rememberEnd = [&](const ScoreNote& note, const ScoreSampleEnd& end, const std::string& source) {
            const auto actions = converter.convert(note);
            const auto trigger = std::find_if(actions.begin(), actions.end(), [](const MidiAction& action) {
                return action.role == MidiRole::trigger && action.message == MidiMessage::noteOn;
            });
            if (trigger == actions.end()) throw ScoreError("InvalidScore", "missing MIDI trigger");
            voiceEnds.push_back({trigger->channel, trigger->number,
                                 static_cast<std::uint64_t>(add(preRollSamples, end.samples)), end.phase, source});
        };

        if (mode == PlanMode::tempoChange)
        {
            const auto held = findHeldNotes(stream, position, maxEvents);
            if (held.revision != snapshot->revision)
                throw ScoreError("RevisionConflict", "held notes and snapshot differ");
            for (const auto& note : held.notes)
            {
                validatePlannedNote(note.note, note.start, note.noteIndex, snapshot->revision,
                                    capabilities);
                const auto end = samplesToScoreNoteEnd(stream, *snapshot, maxMeasures, position, position,
                                                       note.remainingDuration, sampleRate, samplePhase);
                const auto duration = end.samples;
                rememberEnd(note.note, end, note.start.measureId);
                if (duration <= 0) throw ScoreError("PlaybackLimitReached", "held note is shorter than one sample");
                const auto actions = converter.convert(note.note);
                const auto trigger = std::find_if(actions.begin(), actions.end(), [](const MidiAction& action) {
                    return action.role == MidiRole::trigger && action.message == MidiMessage::noteOn;
                });
                if (trigger == actions.end()) throw ScoreError("InvalidScore", "missing MIDI trigger");
                if (std::any_of(retimes.begin(), retimes.end(), [&](const VoiceRetime& r) {
                    return r.channel == trigger->channel && r.note == trigger->number;
                })) throw ScoreError("PlaybackScheduleConflict", "held notes use the same MIDI key");
                if (retimes.size() == RealtimeVoices::capacity)
                    throw ScoreError("PlaybackLimitReached", "active note limit reached");
                retimes.push_back({trigger->channel, trigger->number, static_cast<std::uint64_t>(duration)});
            }
        }

        for (const auto& measure : snapshot->measures)
            for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
            {
                const auto& note = measure.data.notes[i];
                if (!validPositionOffset(note.beatOffset, measure.data.timeSignature))
                {
                    ScoreError error("InvalidScore", "invalid saved score",
                                     {{measure.id, i, "invalid beat offset"}});
                    error.revision = snapshot->revision;
                    throw error;
                }
                if (measure.id == position.measureId && compareOffsets(note.beatOffset, position.beatOffset) < 0)
                    continue;
                if (notes.size() >= maxEvents) throw ScoreError("PlaybackLimitReached", "note limit reached");
                const ScorePosition start{measure.id, note.beatOffset};
                validatePlannedNote(note, start, i, snapshot->revision, capabilities);
                const auto onset = add(preRollSamples, timeline.samplesBetween(position, start));
                const auto noteEnd = samplesToScoreNoteEnd(
                    stream, *snapshot, maxMeasures, position, start, note.duration, sampleRate, samplePhase);
                const auto end = add(preRollSamples, noteEnd.samples);
                if (end <= onset) throw ScoreError("PlaybackLimitReached", "note is shorter than one sample");
                rememberEnd(note, noteEnd, measure.id);
                notes.push_back({note, onset, end});
            }
        try
        {
            if (ledgerChange || waitingContinuation || starting)
            {
                const auto preparation = requiredMidiPreRoll(converter, notes, sampleRate);
                preRollSamples = add(preRollSamples, preparation);
                for (auto& note : notes)
                {
                    note.onsetSample = add(note.onsetSample, preparation);
                    note.endSample = add(note.endSample, preparation);
                }
                for (auto& end : voiceEnds)
                    end.sample = static_cast<std::uint64_t>(add(static_cast<std::int64_t>(end.sample), preparation));
            }
            MidiSchedule schedule(converter, notes, sampleRate, maxEvents);
            auto plan = std::make_unique<MidiRenderPlan>(schedule);
            if (stream.revision() != snapshot->revision)
                throw ScoreError("RevisionConflict", "score changed while preparing playback");
            return {snapshot->revision, mode, std::move(plan), std::move(retimes), std::move(voiceEnds), preRollSamples};
        }
        catch (const MidiScheduleCapacityError& error)
        {
            throw ScoreError("PlaybackLimitReached", error.what());
        }
        catch (const std::invalid_argument& error)
        {
            throw ScoreError("PlaybackScheduleConflict", error.what());
        }
    }
    catch (const ScoreError& error)
    {
        auto annotated = error;
        if (!annotated.revision) annotated.revision = snapshot->revision;
        throw annotated;
    }
}
}
