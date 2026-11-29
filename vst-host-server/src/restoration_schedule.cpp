#include "restoration_schedule.h"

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
}
