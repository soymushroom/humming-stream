#include "held_notes.h"
#include "beat_fraction.h"

#include <algorithm>
#include <utility>

namespace humming
{
namespace
{
using detail::Integer;
using Rational = detail::BeatFraction;

struct Pending
{
    ScorePosition start;
    ScoreNote note;
    Rational end;
    std::size_t noteIndex;
};
}

HeldNotes findHeldNotes(ScoreStream& stream, const ScorePosition& destination,
                        std::size_t maxActiveNotes)
{
    if (!maxActiveNotes) throw ScoreError("PlaybackLimitReached", "active note limit must be positive");
    auto first = stream.firstPosition();
    if (!first.position) throw ScoreError("MeasureNotFound", "score is empty");
    const auto target = stream.getMeasure(destination.measureId);
    if (!validPositionOffset(destination.beatOffset, target.data.timeSignature))
        throw ScoreError("InvalidPosition", "invalid playback position");
    const auto expectedRevision = first.revision;
    auto current = *first.position;
    Rational barStart(Integer(0), Integer(1));
    std::vector<Pending> active;
    while (true)
    {
        auto snapshot = stream.readAhead(current.measureId, 1);
        if (snapshot->revision != expectedRevision)
            throw ScoreError("RevisionConflict", "score changed while resolving held notes");
        const auto& measure = snapshot->measures.front();
        const bool atTarget = measure.id == destination.measureId;
        if (atTarget && !validPositionOffset(destination.beatOffset, measure.data.timeSignature))
            throw ScoreError("InvalidPosition", "invalid playback position");
        const auto endOfBar = barStart + Rational::parse(measure.data.timeSignature) *
            Rational(Integer(4), Integer(1));
        const auto boundary = atTarget ? barStart + Rational::parse(destination.beatOffset) : endOfBar;
        std::erase_if(active, [&](const Pending& note) { return note.end <= boundary; });
        for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
        {
            const auto& note = measure.data.notes[i];
            const bool validOffset = validPositionOffset(note.beatOffset, measure.data.timeSignature);
            if (!validOffset || !validNoteDuration(note.duration))
            {
                ScoreError error("InvalidScore", "invalid saved score",
                                 {{measure.id, i, validOffset ? "invalid duration" : "invalid beat offset"}});
                error.revision = snapshot->revision;
                if (validOffset) error.position = ScorePosition{measure.id, note.beatOffset};
                throw error;
            }
            if (atTarget && compareOffsets(note.beatOffset, destination.beatOffset) >= 0) continue;
            auto start = barStart + Rational::parse(note.beatOffset);
            auto end = start + Rational::parse(note.duration);
            if (end <= boundary) continue;
            if (active.size() >= maxActiveNotes)
                throw ScoreError("PlaybackLimitReached", "active note limit reached");
            active.push_back({{measure.id, note.beatOffset}, note, std::move(end), i});
        }
        if (atTarget)
        {
            HeldNotes result{expectedRevision, {}};
            result.notes.reserve(active.size());
            for (auto& note : active)
                result.notes.push_back({std::move(note.start), std::move(note.note),
                                        (note.end - boundary).text(), note.noteIndex});
            return result;
        }
        const auto next = stream.skipPosition(current, SkipDirection::next, 1);
        if (next.revision != expectedRevision)
            throw ScoreError("RevisionConflict", "score changed while resolving held notes");
        if (!next.position || next.position->measureId == current.measureId)
            throw ScoreError("MeasureNotFound", "destination not found in score");
        current = *next.position;
        barStart = endOfBar;
    }
}
}
