#pragma once

#include "score_stream.h"

namespace humming
{
struct HeldNote
{
    ScorePosition start;
    ScoreNote note;
    // Internal exact beat duration remaining at the destination.
    std::string remainingDuration;
    std::size_t noteIndex;
};
struct HeldNotes
{
    std::int64_t revision;
    std::vector<HeldNote> notes;
};

// Scans a bounded snapshot at a time from the score head, off the render
// thread. Rejects revision changes or limits instead of missing older notes.
HeldNotes findHeldNotes(ScoreStream& stream, const ScorePosition& destination,
                        std::size_t maxActiveNotes);
}
