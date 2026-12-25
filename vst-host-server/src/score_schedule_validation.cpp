#include "score_schedule_validation.h"
#include "beat_fraction.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace humming
{
namespace
{
using detail::BeatFraction;
using detail::Integer;

BeatFraction zero() { return {Integer(0), Integer(1)}; }

void validateTempoPointPosition(const TempoPoint& point, const std::string& timeSignature)
{
    if (validTempoPositionOffset(point.position.beatOffset, timeSignature)) return;
    ScoreError error("InvalidScore", "invalid saved tempo position");
    error.position = point.position;
    throw error;
}

std::int64_t sampleCount(const Integer& value)
{
    if (value < Integer(0) ||
        value > Integer(static_cast<juce::int64>(std::numeric_limits<std::int64_t>::max())))
        throw ScoreError("PlaybackLimitReached", "score duration exceeds sample range");
    return value.toInt64();
}

BeatFraction samplesPerBeat(std::int64_t rate, double bpm)
{
    if (!std::isfinite(bpm) || bpm <= 0) throw ScoreError("InvalidScore", "invalid saved tempo");
    int exponent = 0;
    const auto mantissa = static_cast<std::int64_t>(std::ldexp(std::frexp(bpm, &exponent), 53));
    Integer numerator(static_cast<juce::int64>(rate));
    numerator *= Integer(60);
    Integer denominator(static_cast<juce::int64>(mantissa));
    const int shift = 53 - exponent;
    if (shift >= 0) numerator <<= shift;
    else denominator <<= -shift;
    return {std::move(numerator), std::move(denominator)};
}

std::int64_t rounded(const BeatFraction& value)
{
    auto result = value.n / value.d;
    if ((value.n % value.d) * Integer(2) >= value.d) ++result;
    return sampleCount(result);
}

std::int64_t offsetSamples(std::chrono::microseconds offset, std::int64_t rate)
{
    const long double value = static_cast<long double>(offset.count()) * rate / 1000000.0L;
    if (value <= static_cast<long double>(std::numeric_limits<std::int64_t>::min()) ||
        value >= static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
        throw ScoreError("PlaybackLimitReached", "MIDI offset exceeds sample range");
    const auto result = static_cast<std::int64_t>(std::round(value));
    if (offset.count() && !result)
        throw ScoreError("PlaybackLimitReached", "sample rate cannot represent MIDI stage gap");
    return result;
}

struct SampleInterval
{
    std::int64_t samples;
    BeatFraction origin;
};

SampleInterval minimumSeparation(const BeatFraction& first, const BeatFraction& second,
                                 const BeatFraction& latestOrigin)
{
    const auto interval = second - first;
    auto whole = interval.n / interval.d;
    const auto remainder = BeatFraction(interval.n % interval.d, interval.d);
    if (remainder.n.isZero()) return {sampleCount(whole), zero()};
    const auto one = BeatFraction(Integer(1), Integer(1));
    const auto half = BeatFraction(Integer(1), Integer(2));
    const auto lower = first - latestOrigin;
    const auto upper = first;
    auto period = lower.n / lower.d;
    for (int i = 0; i < 2; ++i, ++period)
    {
        const auto start = BeatFraction(period, Integer(1));
        if (remainder < half)
        {
            const auto firstEnd = start + half - remainder;
            if (start <= upper && lower < firstEnd)
                return {sampleCount(whole), first - (lower < start ? start : lower)};
            const auto middle = start + half;
            if (middle <= upper && lower < start + one)
                return {sampleCount(whole), first - (lower < middle ? middle : lower)};
        }
        else
        {
            const auto middle = start + half;
            const auto end = start + one + half - remainder;
            if (middle <= upper && lower < end)
                return {sampleCount(whole), first - (lower < middle ? middle : lower)};
        }
    }
    ++whole;
    return {sampleCount(whole), zero()};
}

SampleInterval maximumSeparation(const BeatFraction& first, const BeatFraction& second,
                                 const BeatFraction& latestOrigin)
{
    const auto interval = second - first;
    auto whole = interval.n / interval.d;
    const auto remainder = BeatFraction(interval.n % interval.d, interval.d);
    if (remainder.n.isZero()) return {sampleCount(whole), zero()};
    const auto one = BeatFraction(Integer(1), Integer(1));
    const auto half = BeatFraction(Integer(1), Integer(2));
    const auto lower = first - latestOrigin;
    const auto upper = first;
    auto period = lower.n / lower.d;
    for (int i = 0; i < 2; ++i, ++period)
    {
        const auto start = BeatFraction(period, Integer(1));
        if (remainder < half)
        {
            const auto begin = start + half - remainder;
            const auto end = start + half;
            if (begin <= upper && lower < end)
                return {sampleCount(++whole), first - (lower < begin ? begin : lower)};
        }
        else
        {
            if (start <= upper && lower < start + half)
                return {sampleCount(++whole), first - (lower < start ? start : lower)};
            const auto begin = start + one + half - remainder;
            if (begin <= upper && lower < start + one)
                return {sampleCount(++whole), first - (lower < begin ? begin : lower)};
        }
    }
    return {sampleCount(whole), zero()};
}
}

void validateScoreSchedule(double defaultBpm, const CandidateNext& next,
                           const HummingbirdMidi& converter, const NotationCapabilities& capabilities,
                           std::int64_t sampleRate, const std::optional<ScorePosition>& start,
                           const std::string& samplePhase,
                           const std::vector<SoundingValidationVoice>& sounding,
                           bool skipRecoverableEvents)
{
    if (sampleRate <= 0) throw ScoreError("PlaybackLimitReached", "invalid sample rate");
    // Derive the voice-retention horizon from this candidate instead of a fixed preparation gap.
    std::int64_t earliestPreRollSamples = 0;
    std::optional<std::string> lookAfter;
    while (auto candidate = next(lookAfter))
    {
        const auto& measure = candidate->measure;
        lookAfter = measure.orderKey;
        const auto errors = validateMeasure(measure, capabilities);
        if (std::any_of(errors.begin(), errors.end(), [](const ValidationError& error) {
                return !error.noteIndex;
            }))
            continue;
        std::vector<bool> invalidNotes(measure.data.notes.size());
        for (const auto& error : errors)
            if (error.noteIndex && *error.noteIndex < invalidNotes.size())
                invalidNotes[*error.noteIndex] = true;
        for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
        {
            const auto& note = measure.data.notes[i];
            if (invalidNotes[i] ||
                (start && measure.id == start->measureId &&
                 compareOffsets(note.beatOffset, start->beatOffset) < 0))
                continue;
            for (const auto& action : converter.convert(note))
                if (action.anchor == MidiAnchor::onset)
                    earliestPreRollSamples = std::min(
                        earliestPreRollSamples, offsetSamples(action.offset, sampleRate));
        }
    }
    auto bpm = defaultBpm;
    auto perBeat = samplesPerBeat(sampleRate, bpm);
    auto elapsed = zero();
    auto scoreBeat = zero();
    auto measureStart = zero();
    std::optional<BeatFraction> rangeOrigin;
    struct PreviousNote
    {
        BeatFraction elapsed;
        ValidationError detail;
        bool hasSelection;
        BeatFraction onsetBeat;
        BeatFraction endBeat;
        std::string kind;
    };
    std::optional<PreviousNote> previous;
    struct Voice
    {
        BeatFraction endBeat;
        std::int64_t onset;
        std::optional<std::int64_t> endSample;
        BeatFraction onsetExact;
        std::optional<BeatFraction> endExact;
        ValidationError detail;
        std::string sourceMeasureId;
        bool sounding = false;
    };
    std::vector<std::vector<Voice>> voices(16 * 128);
    std::vector<ValidationError> diagnostics;
    bool hasScheduleConflict = false;
    const auto location = [](const ValidationError& error) {
        return ValidationLocation{error.measureId, error.noteIndex, error.beatOffset,
                                  error.operationIndex, error.measureIndex};
    };
    const auto addDiagnostic = [&](ValidationError error) {
        if (error.suggestion.empty()) error.suggestion = validationSuggestion(error);
        diagnostics.push_back(std::move(error));
    };
    const auto addPair = [&](ValidationError earlier, ValidationError later) {
        earlier.conflictingWith = location(later);
        later.conflictingWith = location(earlier);
        if (earlier.suggestion.empty()) earlier.suggestion = validationSuggestion(earlier);
        if (later.suggestion.empty()) later.suggestion = validationSuggestion(later);
        for (std::size_t i = 0; i + 1 < diagnostics.size(); ++i)
            if (diagnostics[i].reason == earlier.reason && diagnostics[i].measureId == earlier.measureId &&
                diagnostics[i].noteIndex == earlier.noteIndex &&
                diagnostics[i].operationIndex == earlier.operationIndex &&
                diagnostics[i].measureIndex == earlier.measureIndex &&
                diagnostics[i + 1].reason == later.reason && diagnostics[i + 1].measureId == later.measureId &&
                diagnostics[i + 1].noteIndex == later.noteIndex &&
                diagnostics[i + 1].operationIndex == later.operationIndex &&
                diagnostics[i + 1].measureIndex == later.measureIndex)
                return;
        addDiagnostic(std::move(earlier));
        addDiagnostic(std::move(later));
    };
    const auto rejectKey = [&](const Voice& voice, const ValidationError& other,
                               const BeatFraction& onsetExact, std::int64_t offset,
                               const BeatFraction& origin) {
        auto earlier = voice.detail;
        auto later = other;
        earlier.reason = later.reason = "overlapping MIDI keys";
        if (voice.sounding)
        {
            addDiagnostic(std::move(later));
            hasScheduleConflict = true;
            return;
        }
        const auto onsetSample = rounded(voice.onsetExact - origin);
        earlier.requiredIntervalSamples = later.requiredIntervalSamples = rounded(*voice.endExact - origin) - onsetSample;
        earlier.actualIntervalSamples = later.actualIntervalSamples = rounded(onsetExact - origin) - onsetSample + offset;
        earlier.sampleRate = later.sampleRate = sampleRate;
        addPair(std::move(earlier), std::move(later));
        hasScheduleConflict = true;
    };
    const auto advance = [&](const BeatFraction& target) {
        for (;;)
        {
            std::optional<BeatFraction> earliest;
            for (const auto& keyVoices : voices)
                for (const auto& voice : keyVoices)
                    if (!voice.endSample && voice.endBeat <= target &&
                        (!earliest || voice.endBeat < *earliest))
                        earliest = voice.endBeat;
            if (!earliest) break;
            elapsed = elapsed + (*earliest - scoreBeat) * perBeat;
            scoreBeat = *earliest;
            const auto end = rounded(rangeOrigin ? elapsed - *rangeOrigin : elapsed);
            for (auto& keyVoices : voices)
                for (auto& voice : keyVoices)
                    if (!voice.endSample && voice.endBeat <= *earliest)
                    {
                        if (!voice.sounding && end <= voice.onset)
                            throw ScoreError("PlaybackLimitReached", "note is shorter than one sample");
                        voice.endSample = end;
                        voice.endExact = elapsed;
                    }
        }
        elapsed = elapsed + (target - scoreBeat) * perBeat;
        scoreBeat = target;
    };
    std::optional<std::string> after;
    while (auto candidate = next(after))
    {
        const auto& measure = candidate->measure;
        after = measure.orderKey;
        auto errors = validateMeasure(measure, capabilities);
        if (start && measure.id == start->measureId)
        {
            if (!validPositionOffset(start->beatOffset, measure.data.timeSignature))
                throw ScoreError("InvalidPosition", "invalid playback position");
            std::erase_if(errors, [&](const ValidationError& error) {
                return error.noteIndex && *error.noteIndex < measure.data.notes.size() &&
                    validPositionOffset(measure.data.notes[*error.noteIndex].beatOffset, measure.data.timeSignature) &&
                    compareOffsets(measure.data.notes[*error.noteIndex].beatOffset, start->beatOffset) < 0;
            });
        }
        std::vector<bool> skippedNotes(measure.data.notes.size());
        if (skipRecoverableEvents && !candidate->operationIndex)
        {
            std::erase_if(errors, [&](const ValidationError& error) {
                if (!error.noteIndex || *error.noteIndex >= measure.data.notes.size()) return false;
                skippedNotes[*error.noteIndex] = true;
                return true;
            });
        }
        if (!errors.empty())
        {
            const bool invalidMeasure = std::any_of(errors.begin(), errors.end(), [](const ValidationError& error) {
                return !error.noteIndex;
            });
            for (auto& error : errors)
            {
                if (error.noteIndex && *error.noteIndex < measure.data.notes.size() &&
                    validPositionOffset(measure.data.notes[*error.noteIndex].beatOffset, measure.data.timeSignature))
                    error.beatOffset = measure.data.notes[*error.noteIndex].beatOffset;
                if (candidate->operationIndex)
                {
                    error.measureId.clear();
                    error.operationIndex = candidate->operationIndex;
                    error.measureIndex = candidate->measureIndex;
                }
                if (error.noteIndex && *error.noteIndex < skippedNotes.size())
                    skippedNotes[*error.noteIndex] = true;
                error.suggestion = validationSuggestion(error);
                addDiagnostic(std::move(error));
            }
            if (invalidMeasure)
                throw ScoreError("InvalidScore", "candidate measure is invalid", std::move(diagnostics));
        }
        struct Event { std::string offset; std::size_t index; bool tempo; bool boundary = false; };
        std::vector<Event> events;
        events.reserve(measure.data.notes.size() + candidate->tempoPoints.size());
        for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
            if (!skippedNotes[i] &&
                (!start || measure.id != start->measureId ||
                 compareOffsets(measure.data.notes[i].beatOffset, start->beatOffset) >= 0))
                events.push_back({measure.data.notes[i].beatOffset, i, false});
        for (std::size_t i = 0; i < candidate->tempoPoints.size(); ++i)
        {
            validateTempoPointPosition(candidate->tempoPoints[i], measure.data.timeSignature);
            if (start && measure.id == start->measureId &&
                compareOffsets(candidate->tempoPoints[i].position.beatOffset, start->beatOffset) < 0)
                continue;
            events.push_back({candidate->tempoPoints[i].position.beatOffset, i, true});
        }
        if (start && measure.id == start->measureId)
            events.push_back({start->beatOffset, 0, false, true});
        std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
            const auto order = compareOffsets(a.offset, b.offset);
            if (order != 0) return order < 0;
            const auto rank = [](const Event& event) { return event.tempo ? 0 : event.boundary ? 1 : 2; };
            return rank(a) < rank(b);
        });
        for (const auto& event : events)
        {
            const auto beat = BeatFraction::parse(event.offset);
            advance(measureStart + beat);
            if (event.boundary)
            {
                rangeOrigin = elapsed - BeatFraction::parse(samplePhase);
                for (const auto& voice : sounding)
                {
                    const auto duration = BeatFraction::parse(voice.remainingBeats);
                    if (duration <= zero()) continue;
                    voices[(voice.channel - 1) * 128 + voice.note].push_back(
                        Voice{scoreBeat + duration, rounded(elapsed - *rangeOrigin), std::nullopt,
                              elapsed, std::nullopt, {}, {}, true});
                }
                continue;
            }
            if (event.tempo)
            {
                bpm = candidate->tempoPoints[event.index].bpm;
                perBeat = samplesPerBeat(sampleRate, bpm);
                continue;
            }
            const auto& scoreNote = measure.data.notes[event.index];
            ValidationError detail{candidate->operationIndex ? "" : measure.id, event.index, "",
                                   event.offset, candidate->operationIndex, candidate->measureIndex};
            if (singleNoteConnectionArticulation(scoreNote.articulation) &&
                (!previous || previous->kind != "singleNote" ||
                 scoreBeat <= previous->onsetBeat || previous->endBeat <= scoreBeat))
            {
                detail.reason = "connection requires an adjacent overlapping single note";
                if (previous) detail.conflictingWith = location(previous->detail);
                addDiagnostic(detail);
            }
            const auto onset = rounded(rangeOrigin ? elapsed - *rangeOrigin : elapsed);
            const auto actions = converter.convert(scoreNote);
            std::int64_t first = 0;
            bool hasSelection = false;
            std::optional<std::pair<std::chrono::microseconds, std::int64_t>> previousStage;
            for (const auto& action : actions)
                if (action.anchor == MidiAnchor::onset)
                {
                    const auto offset = offsetSamples(action.offset, sampleRate);
                    if (previousStage && action.offset > previousStage->first && offset <= previousStage->second)
                        throw ScoreError("PlaybackLimitReached", "sample rate cannot separate MIDI stages");
                    previousStage = std::make_pair(action.offset, offset);
                    if (action.role == MidiRole::selection || action.role == MidiRole::shape)
                    {
                        hasSelection = true;
                        first = std::min(first, offset);
                    }
                }
            const auto separation = previous ? (rangeOrigin
                ? rounded(elapsed - *rangeOrigin) - rounded(previous->elapsed - *rangeOrigin)
                : minimumSeparation(previous->elapsed, elapsed, previous->elapsed).samples) : 0;
            if (previous && (previous->hasSelection || hasSelection) && separation <= -first)
            {
                auto earlier = previous->detail;
                earlier.reason = detail.reason = "overlapping MIDI selection sequences";
                earlier.requiredIntervalSamples = detail.requiredIntervalSamples = -first;
                earlier.actualIntervalSamples = detail.actualIntervalSamples = separation;
                earlier.sampleRate = detail.sampleRate = sampleRate;
                addPair(std::move(earlier), detail);
                hasScheduleConflict = true;
            }
            const auto resolveEnd = [&](Voice& voice) {
                if (voice.endExact) return;
                auto time = elapsed;
                auto at = scoreBeat;
                auto barStart = measureStart;
                auto rate = perBeat;
                const CandidateMeasure* window = &*candidate;
                std::optional<CandidateMeasure> owned;
                for (;;)
                {
                    std::vector<TempoPoint> points = window->tempoPoints;
                    for (const auto& point : points)
                        validateTempoPointPosition(point, window->measure.data.timeSignature);
                    std::sort(points.begin(), points.end(), [](const TempoPoint& a, const TempoPoint& b) {
                        return compareOffsets(a.position.beatOffset, b.position.beatOffset) < 0;
                    });
                    for (const auto& point : points)
                    {
                        const auto position = barStart + BeatFraction::parse(point.position.beatOffset);
                        if (position <= at) continue;
                        if (voice.endBeat <= position)
                        {
                            voice.endExact = time + (voice.endBeat - at) * rate;
                            return;
                        }
                        time = time + (position - at) * rate;
                        at = position;
                        rate = samplesPerBeat(sampleRate, point.bpm);
                    }
                    const auto end = barStart + BeatFraction::parse(window->measure.data.timeSignature) *
                        BeatFraction(Integer(4), Integer(1));
                    if (voice.endBeat <= end)
                    {
                        voice.endExact = time + (voice.endBeat - at) * rate;
                        return;
                    }
                    time = time + (end - at) * rate;
                    at = end;
                    barStart = end;
                    const auto successor = next(window->measure.orderKey);
                    if (!successor)
                    {
                        voice.endExact = time + (voice.endBeat - at) * rate;
                        return;
                    }
                    owned = successor;
                    window = &*owned;
                    for (const auto& point : window->tempoPoints)
                    {
                        validateTempoPointPosition(point, window->measure.data.timeSignature);
                        if (compareOffsets(point.position.beatOffset, "0/1") == 0)
                            rate = samplesPerBeat(sampleRate, point.bpm);
                    }
                }
            };
            for (const auto& action : actions)
                if (action.anchor == MidiAnchor::onset && action.message == MidiMessage::noteOn)
                {
                    auto& keyVoices = voices[(action.channel - 1) * 128 + action.number];
                    const auto offset = offsetSamples(action.offset, sampleRate);
                    for (auto& voice : keyVoices)
                    {
                        resolveEnd(voice);
                        const bool reversed = voice.sourceMeasureId == measure.id && voice.detail.noteIndex &&
                            event.index < *voice.detail.noteIndex;
                        bool overlap;
                        if (*voice.endExact <= elapsed)
                        {
                            const auto gap = rangeOrigin
                                ? SampleInterval{rounded(elapsed - *rangeOrigin) -
                                                 rounded(*voice.endExact - *rangeOrigin), *rangeOrigin}
                                : minimumSeparation(*voice.endExact, elapsed, voice.onsetExact);
                            overlap = gap.samples < -offset || (gap.samples == -offset && reversed);
                            if (overlap) rejectKey(voice, detail, elapsed, offset, gap.origin);
                        }
                        else
                        {
                            const auto gap = rangeOrigin
                                ? SampleInterval{rounded(*voice.endExact - *rangeOrigin) -
                                                 rounded(elapsed - *rangeOrigin), *rangeOrigin}
                                : maximumSeparation(elapsed, *voice.endExact, voice.onsetExact);
                            overlap = gap.samples > offset || (gap.samples == offset && reversed);
                            if (overlap) rejectKey(voice, detail, elapsed, offset, gap.origin);
                        }
                    }
                }
            const auto trigger = std::find_if(actions.begin(), actions.end(), [](const MidiAction& action) {
                return action.role == MidiRole::trigger && action.message == MidiMessage::noteOn;
            });
            if (trigger == actions.end()) throw ScoreError("InvalidScore", "missing MIDI trigger");
            voices[(trigger->channel - 1) * 128 + trigger->number].push_back(
                Voice{scoreBeat + BeatFraction::parse(measure.data.notes[event.index].duration), onset, std::nullopt,
                      elapsed, std::nullopt, detail, measure.id});
            previous = PreviousNote{elapsed, std::move(detail), hasSelection, scoreBeat,
                                    scoreBeat + BeatFraction::parse(scoreNote.duration), scoreNote.kind};
            const auto earliestFutureOnset = elapsed +
                BeatFraction(Integer(earliestPreRollSamples), Integer(1));
            for (auto& keyVoices : voices)
                std::erase_if(keyVoices, [&](const Voice& voice) {
                    return voice.endExact && *voice.endExact <= earliestFutureOnset;
                });
        }
        const auto end = BeatFraction::parse(measure.data.timeSignature) *
            BeatFraction(Integer(4), Integer(1));
        measureStart = measureStart + end;
        advance(measureStart);
    }
    for (const auto& keyVoices : voices)
        for (const auto& voice : keyVoices)
            if (!voice.endSample) advance(voice.endBeat);
    if (!diagnostics.empty())
    {
        const auto unsupported = std::any_of(diagnostics.begin(), diagnostics.end(), [](const ValidationError& error) {
            return error.failure == ValidationFailure::unsupportedNotation;
        });
        const auto code = hasScheduleConflict ? "PlaybackScheduleConflict" :
            unsupported ? "UnsupportedNotation" : "InvalidScore";
        ScoreError failure(code, "candidate score has playability violations", std::move(diagnostics));
        if (start)
            for (auto it = failure.details.rbegin(); it != failure.details.rend(); ++it)
                if (!it->measureId.empty() && it->beatOffset)
                {
                    failure.position = ScorePosition{it->measureId, *it->beatOffset};
                    break;
                }
        throw failure;
    }
}
}
