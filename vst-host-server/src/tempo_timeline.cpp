#include "tempo_timeline.h"
#include "beat_fraction.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace humming
{
using detail::BeatFraction;
using detail::Integer;
namespace
{
BeatFraction zero() { return {Integer(0), Integer(1)}; }
void checkBpm(double bpm)
{
    if (!std::isfinite(bpm) || bpm <= 0) throw ScoreError("InvalidTempo", "BPM must be positive and finite");
}
BeatFraction samplesPerBeat(std::int64_t sampleRate, double bpm)
{
    int exponent = 0;
    const auto mantissa = static_cast<std::int64_t>(std::ldexp(std::frexp(bpm, &exponent), 53));
    Integer numerator(static_cast<juce::int64>(sampleRate));
    numerator *= Integer(60);
    Integer denominator(static_cast<juce::int64>(mantissa));
    const int shift = 53 - exponent;
    if (shift >= 0) numerator <<= shift;
    else denominator <<= -shift;
    return {std::move(numerator), std::move(denominator)};
}
}

class TempoTimeline::Impl
{
public:
    struct Bar { std::string id, signature; BeatFraction start; };
    struct Point { BeatFraction beat; double bpm; };

    Impl(const ReadAhead& snapshot, std::int64_t rate) : revision(snapshot.revision), sampleRate(rate), end(zero())
    {
        if (rate <= 0 || snapshot.measures.empty())
            throw ScoreError("InvalidArgument", "tempo timeline requires a sample rate and measures");
        checkBpm(snapshot.initialBpm);
        for (const auto& measure : snapshot.measures)
        {
            if (!validPositionOffset("0/1", measure.data.timeSignature))
                throw ScoreError("InvalidScore", "invalid time signature");
            if (std::any_of(bars.begin(), bars.end(), [&](const Bar& bar) { return bar.id == measure.id; }))
                throw ScoreError("InvalidScore", "duplicate measure in snapshot");
            bars.push_back({measure.id, measure.data.timeSignature, end});
            end = end + BeatFraction::parse(measure.data.timeSignature) * BeatFraction(Integer(4), Integer(1));
        }
        points.push_back({zero(), snapshot.initialBpm});
        for (const auto& point : snapshot.tempoPoints)
        {
            checkBpm(point.bpm);
            points.push_back({absolute(point.position), point.bpm});
        }
        std::stable_sort(points.begin(), points.end(), [](const Point& a, const Point& b) { return a.beat < b.beat; });
        for (std::size_t i = 2; i < points.size(); ++i)
            if (!(points[i - 1].beat < points[i].beat))
                throw ScoreError("InvalidTempo", "duplicate tempo point");
    }

    BeatFraction absolute(const ScorePosition& position) const
    {
        const auto bar = std::find_if(bars.begin(), bars.end(), [&](const Bar& b) { return b.id == position.measureId; });
        if (bar == bars.end() || !validPositionOffset(position.beatOffset, bar->signature))
            throw ScoreError("InvalidPosition", "position outside tempo snapshot");
        return bar->start + BeatFraction::parse(position.beatOffset);
    }

    std::int64_t samples(const BeatFraction& from, const BeatFraction& to) const
    {
        if (to < from) throw ScoreError("InvalidPosition", "negative playback interval");
        auto cursor = from;
        double bpm = points.front().bpm;
        auto total = zero();
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            if (points[i].beat <= from) { bpm = points[i].bpm; continue; }
            if (to <= points[i].beat) break;
            total = total + (points[i].beat - cursor) * samplesPerBeat(sampleRate, bpm);
            cursor = points[i].beat;
            bpm = points[i].bpm;
        }
        total = total + (to - cursor) * samplesPerBeat(sampleRate, bpm);
        auto rounded = total.n / total.d;
        if ((total.n % total.d) * Integer(2) >= total.d) ++rounded;
        if (rounded > Integer(static_cast<juce::int64>(std::numeric_limits<std::int64_t>::max())))
            throw ScoreError("PlaybackLimitReached", "sample duration exceeds range");
        return rounded.toInt64();
    }

    std::int64_t revision;
    std::int64_t sampleRate;
    BeatFraction end;
    std::vector<Bar> bars;
    std::vector<Point> points;
};

TempoTimeline::TempoTimeline(const ReadAhead& snapshot, std::int64_t sampleRate)
    : impl_(std::make_unique<Impl>(snapshot, sampleRate)) {}
TempoTimeline::~TempoTimeline() = default;
std::int64_t TempoTimeline::revision() const noexcept { return impl_->revision; }
std::int64_t TempoTimeline::sampleRate() const noexcept { return impl_->sampleRate; }
std::int64_t TempoTimeline::samplesBetween(const ScorePosition& from, const ScorePosition& to) const
{
    return impl_->samples(impl_->absolute(from), impl_->absolute(to));
}
std::int64_t TempoTimeline::samplesForDuration(const ScorePosition& from, const std::string& duration,
                                               bool waitingAtScoreEnd) const
{
    const auto start = impl_->absolute(from);
    const auto amount = BeatFraction::parse(duration);
    if (amount <= zero()) throw ScoreError("InvalidArgument", "duration must be positive");
    const auto finish = start + amount;
    if (impl_->end < finish && !waitingAtScoreEnd)
        throw ScoreError("ReadAheadLimitReached", "duration exceeds tempo snapshot");
    return impl_->samples(start, finish);
}
}
