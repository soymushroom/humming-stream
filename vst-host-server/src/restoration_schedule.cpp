#include "restoration_schedule.h"

#include <limits>

namespace humming
{
std::unique_ptr<MidiSchedule> prepareRestorationSchedule(
    const HeldNotes& held, std::int64_t expectedRevision, const HummingbirdMidi& converter,
    std::int64_t onsetSample, std::span<const std::int64_t> endSamples,
    std::int64_t sampleRate, std::size_t maxEvents)
{
    if (held.revision != expectedRevision)
        throw ScoreError("RevisionConflict", "held notes and score snapshot differ");
    if (held.notes.size() != endSamples.size())
        throw ScoreError("InvalidArgument", "one end sample is required per held note");
    if (held.notes.size() > maxEvents)
        throw ScoreError("PlaybackLimitReached", "restoration capacity exceeded");
    std::vector<TimedScoreNote> notes;
    notes.reserve(held.notes.size());
    for (std::size_t i = 0; i < held.notes.size(); ++i)
        notes.push_back({held.notes[i].note, onsetSample, endSamples[i]});
    return std::make_unique<MidiSchedule>(converter, notes, sampleRate, maxEvents);
}

std::unique_ptr<MidiSchedule> prepareRestorationFromTempo(
    const HeldNotes& held, const TempoTimeline& timeline, const ScorePosition& destination,
    const HummingbirdMidi& converter, std::int64_t onsetSample,
    std::size_t maxEvents, bool waitingAtScoreEnd)
{
    if (held.revision != timeline.revision())
        throw ScoreError("RevisionConflict", "held notes and tempo snapshot differ");
    if (held.notes.size() > maxEvents)
        throw ScoreError("PlaybackLimitReached", "restoration capacity exceeded");
    std::vector<std::int64_t> ends;
    ends.reserve(held.notes.size());
    for (const auto& note : held.notes)
    {
        const auto duration = timeline.samplesForDuration(destination, note.remainingDuration, waitingAtScoreEnd);
        if (duration <= 0 || onsetSample < 0 ||
            onsetSample > std::numeric_limits<std::int64_t>::max() - duration)
            throw ScoreError("PlaybackLimitReached", "restored duration cannot be scheduled");
        ends.push_back(onsetSample + duration);
    }
    return prepareRestorationSchedule(held, timeline.revision(), converter, onsetSample, ends, timeline.sampleRate(), maxEvents);
}
}
