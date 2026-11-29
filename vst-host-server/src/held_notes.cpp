#include "held_notes.h"

#include <juce_core/juce_core.h>
#include <algorithm>
#include <utility>

namespace humming
{
namespace
{
using Integer = juce::BigInteger;

struct Rational
{
    Integer n;
    Integer d;

    Rational(Integer numerator, Integer denominator) : n(std::move(numerator)), d(std::move(denominator))
    {
        const auto gcd = n.findGreatestCommonDivisor(d);
        n /= gcd;
        d /= gcd;
        if (n.getHighestBit() >= 4096 || d.getHighestBit() >= 4096)
            throw ScoreError("PlaybackLimitReached", "beat arithmetic exceeds precision limit");
    }

    static Rational parse(const std::string& value)
    {
        const auto slash = value.find('/');
        if (slash == std::string::npos) throw ScoreError("InvalidPosition", "invalid fraction");
        Integer n, d;
        n.parseString(juce::String::fromUTF8(value.data(), static_cast<int>(slash)), 10);
        d.parseString(juce::String::fromUTF8(value.data() + slash + 1,
                      static_cast<int>(value.size() - slash - 1)), 10);
        return {std::move(n), std::move(d)};
    }
    Rational operator+(const Rational& b) const { return {n * b.d + b.n * d, d * b.d}; }
    Rational operator-(const Rational& b) const { return {n * b.d - b.n * d, d * b.d}; }
    Rational operator*(const Rational& b) const { return {n * b.n, d * b.d}; }
    bool operator<=(const Rational& b) const { return n * b.d <= b.n * d; }
    std::string text() const { return n.toString(10).toStdString() + "/" + d.toString(10).toStdString(); }
};

struct Pending
{
    ScorePosition start;
    ScoreNote note;
    Rational end;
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
        for (const auto& note : measure.data.notes)
        {
            if (atTarget && compareOffsets(note.beatOffset, destination.beatOffset) >= 0) continue;
            auto start = barStart + Rational::parse(note.beatOffset);
            auto end = start + Rational::parse(note.duration);
            if (end <= boundary) continue;
            if (active.size() >= maxActiveNotes)
                throw ScoreError("PlaybackLimitReached", "active note limit reached");
            active.push_back({{measure.id, note.beatOffset}, note, std::move(end)});
        }
        if (atTarget)
        {
            HeldNotes result{expectedRevision, {}};
            result.notes.reserve(active.size());
            for (auto& note : active)
                result.notes.push_back({std::move(note.start), std::move(note.note), (note.end - boundary).text()});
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
