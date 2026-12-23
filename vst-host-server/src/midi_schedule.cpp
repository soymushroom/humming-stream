#include "midi_schedule.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace humming
{
namespace
{
std::int64_t offsetSamples(std::chrono::microseconds offset, std::int64_t sampleRate)
{
    const long double value = static_cast<long double>(offset.count()) *
                              static_cast<long double>(sampleRate) / 1000000.0L;
    if (value <= static_cast<long double>(std::numeric_limits<std::int64_t>::min()) ||
        value >= static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
        throw std::invalid_argument("MIDI offset exceeds sample range");
    const auto result = static_cast<std::int64_t>(std::round(value));
    if (offset.count() != 0 && result == 0)
        throw std::invalid_argument("sample rate cannot represent MIDI stage gap");
    return result;
}

std::int64_t add(std::int64_t a, std::int64_t b)
{
    if ((b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
        (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b))
        throw std::invalid_argument("MIDI sample position overflow");
    return a + b;
}
}

std::int64_t requiredMidiPreRoll(const HummingbirdMidi& converter, std::span<const TimedScoreNote> notes,
                                std::int64_t sampleRate)
{
    if (sampleRate <= 0) throw std::invalid_argument("invalid sample rate");
    std::int64_t minimum = 0;
    for (const auto& note : notes)
        for (const auto& action : converter.convert(note.note))
        {
            const auto anchor = action.anchor == MidiAnchor::onset ? note.onsetSample : note.endSample;
            minimum = std::min(minimum, add(anchor, offsetSamples(action.offset, sampleRate)));
        }
    if (minimum == std::numeric_limits<std::int64_t>::min())
        throw std::invalid_argument("MIDI pre-roll exceeds sample range");
    return -minimum;
}

std::int64_t maximumMidiLeadSamples(const HummingbirdMidi& converter, std::int64_t sampleRate)
{
    if (sampleRate <= 0) throw std::invalid_argument("invalid sample rate");
    const auto capabilities = converter.capabilities();
    std::int64_t minimum = 0;
    const auto inspect = [&](const ScoreNote& note) {
        for (const auto& action : converter.convert(note))
            minimum = std::min(minimum, offsetSamples(action.offset, sampleRate));
    };
    for (const auto& articulation : capabilities.singleNoteArticulations)
    {
        const auto restricted = capabilities.singleNoteArticulationNotes.find(articulation);
        const auto& notations = restricted == capabilities.singleNoteArticulationNotes.end() ?
            capabilities.singleNotes : restricted->second;
        for (const auto& notation : notations)
            inspect({"0/1", "1/1", "singleNote", notation, articulation});
    }
    for (const auto& [notation, articulations] : capabilities.chords)
        for (const auto& articulation : articulations)
        {
            ScoreNote note{"0/1", "1/1", "chord", notation, articulation};
            if (!capabilities.chordAllowedShapeArticulations.empty())
            {
                const auto& shapes = capabilities.chordAllowedShapeArticulations.at(notation);
                const auto shape = std::find_if(shapes.begin(), shapes.end(),
                    [&](const auto& entry) { return entry.second.contains(articulation); });
                if (shape == shapes.end()) throw std::invalid_argument("missing allowed chord shape");
                note.shape = shape->first;
            }
            inspect(note);
        }
    if (minimum == std::numeric_limits<std::int64_t>::min())
        throw std::invalid_argument("MIDI lead exceeds sample range");
    return -minimum;
}

std::int64_t midiSelectionLeadSamples(const HummingbirdMidi& converter, const ScoreNote& note,
                                     std::int64_t sampleRate)
{
    if (sampleRate <= 0) throw std::invalid_argument("invalid sample rate");
    std::int64_t minimum = 0;
    for (const auto& action : converter.convert(note))
        if (action.anchor == MidiAnchor::onset &&
            (action.role == MidiRole::selection || action.role == MidiRole::shape))
            minimum = std::min(minimum, offsetSamples(action.offset, sampleRate));
    if (minimum == std::numeric_limits<std::int64_t>::min())
        throw std::invalid_argument("MIDI lead exceeds sample range");
    return -minimum;
}

MidiSchedule::MidiSchedule(const HummingbirdMidi& converter,
                           std::span<const TimedScoreNote> notes,
                           std::int64_t sampleRate, std::size_t maxEvents)
{
    if (sampleRate <= 0 || maxEvents == 0)
        throw std::invalid_argument("invalid schedule limits");
    struct Selection { std::int64_t start, onset; bool hasSelection; };
    std::vector<Selection> selections;
    for (const auto& note : notes)
    {
        if (note.onsetSample < 0 || note.endSample <= note.onsetSample)
            throw std::invalid_argument("invalid note sample range");
        const auto actions = converter.convert(note.note);
        if (actions.size() > maxEvents - events_.size())
            throw MidiScheduleCapacityError("MIDI schedule capacity exceeded");
        auto selectionStart = note.onsetSample;
        bool hasSelection = false;
        std::optional<std::pair<std::chrono::microseconds, std::int64_t>> previousStage;
        for (const auto& action : actions)
        {
            const auto anchor = action.anchor == MidiAnchor::onset ? note.onsetSample : note.endSample;
            const auto sample = add(anchor, offsetSamples(action.offset, sampleRate));
            if (sample < 0) throw std::invalid_argument("insufficient MIDI pre-roll");
            if (action.anchor == MidiAnchor::onset)
            {
                if (previousStage && action.offset > previousStage->first &&
                    sample <= previousStage->second)
                    throw std::invalid_argument("sample rate cannot separate MIDI stages");
                previousStage = std::make_pair(action.offset, sample);
            }
            if (action.role == MidiRole::selection || action.role == MidiRole::shape)
            {
                hasSelection = true;
                selectionStart = std::min(selectionStart, sample);
            }
            events_.push_back({sample, action.message, action.role, action.channel,
                               action.number, action.value});
        }
        selections.push_back({selectionStart, note.onsetSample, hasSelection});
    }

    std::sort(selections.begin(), selections.end(), [](const auto& a, const auto& b) {
        return std::tie(a.start, a.onset, a.hasSelection) < std::tie(b.start, b.onset, b.hasSelection);
    });
    for (std::size_t i = 1; i < selections.size(); ++i)
        if ((selections[i].hasSelection || selections[i - 1].hasSelection) &&
            selections[i].start <= selections[i - 1].onset)
            throw std::invalid_argument("overlapping MIDI selection sequences");

    std::stable_sort(events_.begin(), events_.end(),
                     [](const auto& a, const auto& b) { return a.sample < b.sample; });
    bool active[16][128]{};
    for (const auto& event : events_)
    {
        auto& key = active[event.channel - 1][event.number];
        if (event.message == MidiMessage::noteOn)
        {
            if (key) throw std::invalid_argument("overlapping MIDI keys");
            key = true;
        }
        else if (event.message == MidiMessage::noteOff)
        {
            if (!key) throw std::invalid_argument("unmatched MIDI note off");
            key = false;
        }
    }
}

std::int64_t MidiSchedule::safeSelectionCut(std::int64_t candidate) const noexcept
{
    auto selection = std::int64_t{-1};
    for (const auto& event : events_)
    {
        if ((event.role == MidiRole::selection || event.role == MidiRole::shape) && selection < 0)
            selection = event.sample;
        if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
        {
            if (selection >= 0 && selection < candidate && candidate <= event.sample)
                return selection;
            selection = -1;
        }
    }
    return candidate;
}

MidiScheduleCursor::MidiScheduleCursor(const MidiSchedule& schedule) noexcept
    : events_(schedule.events()) {}

bool MidiScheduleCursor::render(std::int64_t blockStart, std::int64_t blockLength,
                                std::span<ScheduledMidi> output, std::size_t& written) noexcept
{
    written = 0;
    if (blockStart != nextBlockStart_ || blockLength <= 0 ||
        blockStart > std::numeric_limits<std::int64_t>::max() - blockLength)
        return false;
    const auto end = blockStart + blockLength;
    auto last = next_;
    while (last < events_.size() && events_[last].sample < end) ++last;
    if (last - next_ > output.size()) return false;
    while (next_ < last) output[written++] = events_[next_++];
    nextBlockStart_ = end;
    return true;
}
}
