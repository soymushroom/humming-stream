#include "tempo_timeline.h"
#include "beat_fraction.h"

#include <algorithm>
#include <cmath>
#include <iterator>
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
std::int64_t roundedSamples(const BeatFraction& total)
{
    auto rounded = total.n / total.d;
    if ((total.n % total.d) * Integer(2) >= total.d) ++rounded;
    if (rounded > Integer(static_cast<juce::int64>(std::numeric_limits<std::int64_t>::max())))
        throw ScoreError("PlaybackLimitReached", "sample duration exceeds range");
    return rounded.toInt64();
}
BeatFraction remainingSamplesExact(std::uint64_t samples, const std::string& endSamplePhase)
{
    if (samples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw ScoreError("PlaybackLimitReached", "sample duration exceeds range");
    const auto phase = BeatFraction::parse(endSamplePhase);
    if (phase.n >= phase.d) throw ScoreError("InvalidArgument", "sample phase must be less than one sample");
    if (!samples && phase.n * Integer(2) >= phase.d) return zero();
    const auto remaining = BeatFraction(Integer(static_cast<juce::int64>(samples)), Integer(1)) + phase -
        BeatFraction(Integer(static_cast<juce::int64>(roundedSamples(phase))), Integer(1));
    return remaining < zero() ? zero() : remaining;
}
}

class TempoTimeline::Impl
{
public:
    struct Bar { std::string id, signature; BeatFraction start; };
    struct Point { BeatFraction beat; double bpm; std::string measureId; std::size_t barIndex; };

    Impl(const ReadAhead& snapshot, std::int64_t rate, const std::string& phase,
         const ScorePosition* origin, std::optional<double> initialBpm)
        : revision(snapshot.revision), sampleRate(rate), end(zero()), samplePhase(BeatFraction::parse(phase))
    {
        if (samplePhase.n >= samplePhase.d)
            throw ScoreError("InvalidArgument", "sample phase must be less than one sample");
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
        const auto originBeat = origin ? std::optional(absoluteTempo(*origin)) : std::nullopt;
        const auto startBpm = initialBpm.value_or(snapshot.initialBpm);
        checkBpm(startBpm);
        points.push_back({zero(), startBpm, {}, 0});
        for (const auto& point : snapshot.tempoPoints)
        {
            checkBpm(point.bpm);
            const auto beat = absoluteTempo(point.position);
            if (originBeat && beat < *originBeat) continue;
            const auto bar = std::find_if(bars.begin(), bars.end(), [&](const Bar& b) {
                return b.id == point.position.measureId;
            });
            points.push_back({beat, point.bpm, point.position.measureId,
                              static_cast<std::size_t>(bar - bars.begin()) + 1});
        }
        std::stable_sort(points.begin(), points.end(), [](const Point& a, const Point& b) {
            if (a.beat < b.beat) return true;
            if (b.beat < a.beat) return false;
            return a.barIndex < b.barIndex;
        });
        std::vector<Point> unique;
        for (auto& point : points)
        {
            if (!unique.empty() && !(unique.back().beat < point.beat))
            {
                if (!point.measureId.empty() && unique.back().measureId == point.measureId)
                    throw ScoreError("InvalidTempo", "duplicate tempo point");
                unique.back() = std::move(point);
            }
            else unique.push_back(std::move(point));
        }
        points = std::move(unique);
    }

    BeatFraction absolute(const ScorePosition& position) const
    {
        const auto bar = std::find_if(bars.begin(), bars.end(), [&](const Bar& b) { return b.id == position.measureId; });
        if (bar == bars.end() || !validPositionOffset(position.beatOffset, bar->signature))
            throw ScoreError("InvalidPosition", "position outside tempo snapshot");
        return bar->start + BeatFraction::parse(position.beatOffset);
    }
    BeatFraction absoluteTempo(const ScorePosition& position) const
    {
        const auto bar = std::find_if(bars.begin(), bars.end(), [&](const Bar& b) { return b.id == position.measureId; });
        if (bar == bars.end() || !validTempoPositionOffset(position.beatOffset, bar->signature))
            throw ScoreError("InvalidPosition", "tempo position outside snapshot");
        return bar->start + BeatFraction::parse(position.beatOffset);
    }

    BeatFraction samplesExact(const BeatFraction& from, const BeatFraction& to) const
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
        return total;
    }
    std::int64_t samples(const BeatFraction& from, const BeatFraction& to) const
    {
        return roundedSamples(samplePhase + samplesExact(from, to)) - roundedSamples(samplePhase);
    }
    double bpmAt(const BeatFraction& beat) const
    {
        const auto after = std::upper_bound(points.begin(), points.end(), beat,
            [](const BeatFraction& position, const Point& point) { return position < point.beat; });
        return after == points.begin() ? points.front().bpm : std::prev(after)->bpm;
    }

    BeatFraction elapsedSamples(std::int64_t samples) const
    {
        if (samples == 0) return zero();
        return BeatFraction(Integer(static_cast<juce::int64>(samples)) +
                            Integer(static_cast<juce::int64>(roundedSamples(samplePhase))), Integer(1))
            - samplePhase;
    }

    BeatFraction beatAtSamples(const BeatFraction& from, BeatFraction remaining) const
    {
        auto cursor = from;
        double bpm = points.front().bpm;
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            const auto& point = points[i];
            if (point.beat <= cursor) { bpm = point.bpm; continue; }
            const auto interval = (point.beat - cursor) * samplesPerBeat(sampleRate, bpm);
            if (remaining < interval) break;
            remaining = remaining - interval;
            cursor = point.beat;
            bpm = point.bpm;
        }
        return cursor + remaining / samplesPerBeat(sampleRate, bpm);
    }

    std::int64_t revision;
    std::int64_t sampleRate;
    BeatFraction end;
    BeatFraction samplePhase;
    std::vector<Bar> bars;
    std::vector<Point> points;
};

TempoTimeline::TempoTimeline(const ReadAhead& snapshot, std::int64_t sampleRate, const std::string& samplePhase)
    : impl_(std::make_unique<Impl>(snapshot, sampleRate, samplePhase, nullptr, std::nullopt)) {}
TempoTimeline::TempoTimeline(const ReadAhead& snapshot, std::int64_t sampleRate,
                             const ScorePosition& origin, double initialBpm, const std::string& samplePhase)
    : impl_(std::make_unique<Impl>(snapshot, sampleRate, samplePhase, &origin, initialBpm)) {}
TempoTimeline::~TempoTimeline() = default;
std::int64_t TempoTimeline::revision() const noexcept { return impl_->revision; }
std::int64_t TempoTimeline::sampleRate() const noexcept { return impl_->sampleRate; }
double TempoTimeline::bpmAt(const ScorePosition& position) const
{
    return impl_->bpmAt(impl_->absolute(position));
}
double TempoTimeline::bpmAtWindowEnd() const noexcept { return impl_->points.back().bpm; }
std::string TempoTimeline::durationForSamples(const ScorePosition& from, std::uint64_t samples,
                                              bool atScoreEnd) const
{
    if (samples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw ScoreError("PlaybackLimitReached", "sample duration exceeds range");
    const auto start = impl_->absolute(from);
    const auto end = impl_->beatAtSamples(start, BeatFraction(Integer(static_cast<juce::int64>(samples)), Integer(1)));
    if (!atScoreEnd && impl_->end < end)
        throw ScoreError("ReadAheadLimitReached", "duration exceeds tempo snapshot");
    return (end - start).text();
}
std::int64_t TempoTimeline::samplesBetween(const ScorePosition& from, const ScorePosition& to) const
{
    return impl_->samples(impl_->absolute(from), impl_->absolute(to));
}
std::int64_t TempoTimeline::samplesToWindowEnd(const ScorePosition& from) const
{
    return impl_->samples(impl_->absolute(from), impl_->end);
}
std::string TempoTimeline::samplePhaseAtWindowEnd(const ScorePosition& from) const
{
    const auto total = impl_->samplePhase + impl_->samplesExact(impl_->absolute(from), impl_->end);
    return BeatFraction(total.n % total.d, total.d).text();
}
ScoreSampleEnd TempoTimeline::noteEnd(const ScorePosition& origin, const ScorePosition& start,
                                      const std::string& duration, bool atScoreEnd) const
{
    const auto amount = BeatFraction::parse(duration);
    if (amount <= zero()) throw ScoreError("InvalidArgument", "duration must be positive");
    const auto end = impl_->absolute(start) + amount;
    if (!atScoreEnd && impl_->end < end)
        throw ScoreError("ReadAheadLimitReached", "note end exceeds tempo snapshot");
    const auto exact = impl_->samplePhase + impl_->samplesExact(impl_->absolute(origin), end);
    return {roundedSamples(exact) - roundedSamples(impl_->samplePhase),
            BeatFraction(exact.n % exact.d, exact.d).text()};
}
std::optional<ScorePosition> TempoTimeline::positionAtSample(const ScorePosition& from,
                                                             std::int64_t samples) const
{
    if (samples < 0) throw ScoreError("InvalidArgument", "negative sample offset");
    const auto cursor = impl_->beatAtSamples(impl_->absolute(from), impl_->elapsedSamples(samples));
    if (impl_->end <= cursor) return std::nullopt;
    for (std::size_t i = impl_->bars.size(); i-- > 0;)
        if (impl_->bars[i].start <= cursor)
            return ScorePosition{impl_->bars[i].id, (cursor - impl_->bars[i].start).text()};
    throw ScoreError("InvalidPosition", "sample position precedes window");
}
std::string TempoTimeline::lastRenderedMeasure(const ScorePosition& from, std::int64_t samples) const
{
    if (samples <= 0) throw ScoreError("InvalidArgument", "no score samples have been rendered");
    auto elapsed = impl_->elapsedSamples(samples) - BeatFraction(Integer(1), Integer(2));
    if (elapsed < zero()) elapsed = zero();
    const auto cursor = impl_->beatAtSamples(impl_->absolute(from), elapsed);
    for (std::size_t i = impl_->bars.size(); i-- > 0;)
        if (impl_->bars[i].start < cursor || i == 0) return impl_->bars[i].id;
    throw ScoreError("InvalidPosition", "sample position precedes window");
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
std::int64_t samplesForScoreDuration(ScoreStream& stream, const ReadAhead& first,
                                     std::size_t maxMeasures, const ScorePosition& from,
                                     const std::string& duration, std::int64_t sampleRate)
{
    return samplesToScoreNoteEnd(stream, first, maxMeasures, from, from, duration, sampleRate).samples;
}
ScoreSampleEnd samplesToScoreNoteEnd(ScoreStream& stream, const ReadAhead& first,
                                   std::size_t maxMeasures, const ScorePosition& origin,
                                   const ScorePosition& from, const std::string& duration,
                                   std::int64_t sampleRate, const std::string& samplePhase,
                                   ScoreReadBudget* budget, std::optional<double> initialBpm)
{
    if (!maxMeasures) throw ScoreError("InvalidArgument", "read-ahead limit must be positive");
    auto remaining = BeatFraction::parse(duration);
    if (remaining <= zero()) throw ScoreError("InvalidArgument", "duration must be positive");
    std::unique_ptr<TempoTimeline> initial;
    if (initialBpm) initial = std::make_unique<TempoTimeline>(first, sampleRate, origin, *initialBpm, samplePhase);
    else initial = std::make_unique<TempoTimeline>(first, sampleRate, samplePhase);
    auto total = initial->impl_->samplePhase +
        initial->impl_->samplesExact(initial->impl_->absolute(origin), initial->impl_->absolute(from));
    const auto finish = [&](const BeatFraction& value) {
        if (stream.revision() != first.revision)
            throw ScoreError("RevisionConflict", "score changed while resolving note duration");
        return ScoreSampleEnd{roundedSamples(value) - roundedSamples(initial->impl_->samplePhase),
                              BeatFraction(value.n % value.d, value.d).text()};
    };
    const ReadAhead* window = &first;
    std::shared_ptr<const ReadAhead> owned;
    auto position = from;
    for (;;)
    {
        std::unique_ptr<TempoTimeline> timeline;
        if (initialBpm) timeline = std::make_unique<TempoTimeline>(*window, sampleRate, position, *initialBpm);
        else timeline = std::make_unique<TempoTimeline>(*window, sampleRate);
        const auto start = timeline->impl_->absolute(position);
        const auto available = timeline->impl_->end - start;
        if (remaining <= available)
            return finish(total + timeline->impl_->samplesExact(start, start + remaining));
        if (initialBpm) initialBpm = timeline->bpmAtWindowEnd();
        const auto next = budget ? stream.nextMeasure(window->measures.back().id)
                                 : stream.skipPosition({window->measures.back().id, "0/1"}, SkipDirection::next, 1);
        if (next.revision != first.revision || !next.position)
            throw ScoreError("RevisionConflict", "score changed while resolving note duration");
        if (next.position->measureId == window->measures.back().id)
            return finish(total + timeline->impl_->samplesExact(start, start + remaining));
        total = total + timeline->impl_->samplesExact(start, timeline->impl_->end);
        remaining = remaining - available;
        position = *next.position;
        if (budget) budget->beginWindow();
        owned = budget ? stream.readAhead(position.measureId, maxMeasures, budget->remainingBytes())
                       : stream.readAhead(position.measureId, maxMeasures);
        if (budget) budget->finishWindow(owned->bytes);
        if (owned->revision != first.revision)
            throw ScoreError("RevisionConflict", "score changed while resolving note duration");
        window = owned.get();
    }
}
std::string durationForScoreSamples(ScoreStream& stream, const ReadAhead& first,
                                    std::size_t maxMeasures, const ScorePosition& from,
                                    std::uint64_t samples, std::int64_t sampleRate,
                                    const std::string& endSamplePhase, const std::string& originSamplePhase,
                                    std::optional<double> initialBpm)
{
    if (!maxMeasures || samples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw ScoreError("PlaybackLimitReached", "invalid sample duration or read-ahead limit");
    const auto origin = BeatFraction::parse(originSamplePhase);
    if (origin.n >= origin.d) throw ScoreError("InvalidArgument", "sample phase must be less than one sample");
    const auto elapsed = remainingSamplesExact(samples, endSamplePhase) +
        BeatFraction(Integer(static_cast<juce::int64>(roundedSamples(origin))), Integer(1));
    auto remaining = elapsed < origin ? zero() : elapsed - origin;
    auto beats = zero();
    const auto finish = [&](const BeatFraction& value) {
        if (stream.revision() != first.revision)
            throw ScoreError("RevisionConflict", "score changed while resolving voice duration");
        return value.text();
    };
    const ReadAhead* window = &first;
    std::shared_ptr<const ReadAhead> owned;
    auto position = from;
    auto bpm = initialBpm;
    for (;;)
    {
        std::unique_ptr<TempoTimeline> timeline;
        if (bpm) timeline = std::make_unique<TempoTimeline>(*window, sampleRate, position, *bpm);
        else timeline = std::make_unique<TempoTimeline>(*window, sampleRate);
        const auto start = timeline->impl_->absolute(position);
        const auto interval = timeline->impl_->samplesExact(start, timeline->impl_->end);
        if (remaining <= interval)
            return finish(beats + timeline->impl_->beatAtSamples(start, remaining) - start);
        if (bpm) bpm = timeline->bpmAtWindowEnd();
        const auto next = stream.skipPosition({window->measures.back().id, "0/1"}, SkipDirection::next, 1);
        if (next.revision != first.revision || !next.position)
            throw ScoreError("RevisionConflict", "score changed while resolving voice duration");
        if (next.position->measureId == window->measures.back().id)
            return finish(beats + timeline->impl_->beatAtSamples(start, remaining) - start);
        remaining = remaining - interval;
        beats = beats + (timeline->impl_->end - start);
        position = *next.position;
        owned = stream.readAhead(position.measureId, maxMeasures);
        if (owned->revision != first.revision)
            throw ScoreError("RevisionConflict", "score changed while resolving voice duration");
        window = owned.get();
    }
}
std::string waitingDurationForSamples(std::uint64_t samples, double bpm, std::int64_t sampleRate,
                                     const std::string& endSamplePhase, const std::string& originSamplePhase)
{
    checkBpm(bpm);
    if (sampleRate <= 0 || samples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw ScoreError("PlaybackLimitReached", "invalid waiting duration");
    const auto origin = BeatFraction::parse(originSamplePhase);
    if (origin.n >= origin.d) throw ScoreError("InvalidArgument", "sample phase must be less than one sample");
    const auto elapsed = remainingSamplesExact(samples, endSamplePhase) +
        BeatFraction(Integer(static_cast<juce::int64>(roundedSamples(origin))), Integer(1));
    const auto duration = elapsed < origin ? zero() : elapsed - origin;
    return (duration / samplesPerBeat(sampleRate, bpm)).text();
}
ScoreSampleEnd retimeWaitingDuration(std::uint64_t samples, double previousBpm, double nextBpm,
                                   const std::string& endSamplePhase, const std::string& originSamplePhase)
{
    checkBpm(previousBpm);
    checkBpm(nextBpm);
    const auto origin = BeatFraction::parse(originSamplePhase);
    if (origin.n >= origin.d) throw ScoreError("InvalidArgument", "sample phase must be less than one sample");
    const auto elapsed = remainingSamplesExact(samples, endSamplePhase) +
        BeatFraction(Integer(static_cast<juce::int64>(roundedSamples(origin))), Integer(1));
    const auto duration = elapsed < origin ? zero() : elapsed - origin;
    const auto exact = origin + duration *
        (samplesPerBeat(1, nextBpm) / samplesPerBeat(1, previousBpm));
    return {roundedSamples(exact) - roundedSamples(origin), BeatFraction(exact.n % exact.d, exact.d).text()};
}
std::vector<VoiceRetime> prepareWaitingRetimes(std::span<const VoiceRetime> voices,
                                              double previousBpm, double nextBpm)
{
    checkBpm(previousBpm);
    checkBpm(nextBpm);
    if (voices.size() > RealtimeVoices::capacity)
        throw ScoreError("PlaybackLimitReached", "active note limit reached");
    const auto ratio = samplesPerBeat(1, nextBpm) / samplesPerBeat(1, previousBpm);
    std::vector<VoiceRetime> result;
    result.reserve(voices.size());
    for (const auto& voice : voices)
    {
        if (voice.channel < 1 || voice.channel > 16 || voice.note < 0 || voice.note > 127 ||
            std::any_of(result.begin(), result.end(), [&](const VoiceRetime& v) {
                return v.channel == voice.channel && v.note == voice.note;
            }))
            throw ScoreError("InvalidArgument", "invalid waiting voice snapshot");
        if (voice.remainingSamples > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            throw ScoreError("PlaybackLimitReached", "waiting duration exceeds sample range");
        const auto value = BeatFraction(Integer(static_cast<juce::int64>(voice.remainingSamples)), Integer(1)) * ratio;
        auto rounded = value.n / value.d;
        if ((value.n % value.d) * Integer(2) >= value.d) ++rounded;
        if (rounded > Integer(static_cast<juce::int64>(std::numeric_limits<std::int64_t>::max())))
            throw ScoreError("PlaybackLimitReached", "waiting duration exceeds sample range");
        result.push_back({voice.channel, voice.note, static_cast<std::uint64_t>(rounded.toInt64())});
    }
    return result;
}
std::vector<VoiceRetime> prepareWaitingContinuationRetimes(
    std::span<const VoiceRetime> voices, double waitingBpm, const TempoTimeline& timeline,
    const ScorePosition& first, bool atScoreEnd)
{
    auto result = prepareWaitingRetimes(voices, waitingBpm, waitingBpm);
    const auto samplesPerQuarter = samplesPerBeat(timeline.sampleRate(), waitingBpm);
    for (auto& voice : result)
    {
        if (!voice.remainingSamples) continue;
        const auto beats = BeatFraction(Integer(static_cast<juce::int64>(voice.remainingSamples)), Integer(1)) /
                           samplesPerQuarter;
        voice.remainingSamples = static_cast<std::uint64_t>(timeline.samplesForDuration(first, beats.text(), atScoreEnd));
    }
    return result;
}
}
