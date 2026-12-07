#include "score_playback_plan.h"
#include "tempo_timeline.h"

#include <algorithm>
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
    const auto chord = capabilities.chords.find(note.notation);
    const bool unsupported =
        (note.kind == "singleNote" &&
         (!singleNotePitch(note.notation) || !capabilities.singleNotes.contains(note.notation) ||
          !capabilities.singleNoteArticulations.contains(note.articulation) || note.articulation != "normal")) ||
        (note.kind == "chord" &&
         (!knownArticulation(note.articulation) || chord == capabilities.chords.end() ||
          !chord->second.contains(note.articulation)));
    auto candidate = note;
    candidate.beatOffset = "0/1";
    const auto errors = validateMeasure({source.measureId, "", {"1/4", {candidate}}}, capabilities);
    if (!errors.empty())
    {
        std::vector<ValidationError> details;
        for (const auto& error : errors) details.push_back({source.measureId, index, error.reason});
        ScoreError failure(unsupported ? "UnsupportedNotation" : "InvalidScore",
                           unsupported ? "unsupported score notation" : "invalid saved score", std::move(details));
        failure.revision = revision;
        failure.position = source;
        throw failure;
    }
}
}

PreparedScorePlan prepareScorePlan(ScoreStream& stream, const HummingbirdMidi& converter,
                                   const ScorePosition& position, std::size_t maxMeasures,
                                   std::int64_t sampleRate, std::int64_t preRollSamples,
                                   std::size_t maxEvents, PlanMode mode, const std::string& samplePhase)
{
    const bool starting = mode == PlanMode::startOrSeek || mode == PlanMode::initialAppend;
    const bool waitingContinuation = mode == PlanMode::waitingContinuation;
    const bool ledgerChange = mode == PlanMode::tempoChangeFromLedger;
    if (preRollSamples < 0 || (!starting && !waitingContinuation && !ledgerChange && preRollSamples != 0) ||
        !maxEvents || (!starting &&
        mode != PlanMode::continuation && !waitingContinuation && mode != PlanMode::tempoChange &&
        mode != PlanMode::tempoChangeFromLedger))
        throw ScoreError("InvalidArgument", "invalid playback plan options");
    const auto snapshot = stream.readAhead(position.measureId, maxMeasures);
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
        const auto rememberEnd = [&](const ScoreNote& note, const ScoreSampleEnd& end) {
            const auto actions = converter.convert(note);
            const auto trigger = std::find_if(actions.begin(), actions.end(), [](const MidiAction& action) {
                return action.role == MidiRole::trigger && action.message == MidiMessage::noteOn;
            });
            if (trigger == actions.end()) throw ScoreError("InvalidScore", "missing MIDI trigger");
            voiceEnds.push_back({trigger->channel, trigger->number,
                                 static_cast<std::uint64_t>(add(preRollSamples, end.samples)), end.phase});
        };

        if (mode == PlanMode::startOrSeek || mode == PlanMode::tempoChange)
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
                rememberEnd(note.note, end);
                if (duration <= 0) throw ScoreError("PlaybackLimitReached", "held note is shorter than one sample");
                if (mode == PlanMode::startOrSeek)
                    notes.push_back({note.note, preRollSamples, add(preRollSamples, duration)});
                else
                {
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
                rememberEnd(note, noteEnd);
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
