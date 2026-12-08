#pragma once

#include "hummingbird_midi.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace humming
{
class MidiScheduleCapacityError : public std::invalid_argument
{
public:
    using std::invalid_argument::invalid_argument;
};

// The control thread resolves musical positions and tempo to absolute sample
// positions, including enough pre-roll before the first onset.
struct TimedScoreNote
{
    ScoreNote note;
    std::int64_t onsetSample;
    std::int64_t endSample;
};

struct ScheduledMidi
{
    std::int64_t sample;
    MidiMessage message;
    MidiRole role;
    int channel;
    int number;
    int value;
};

// Additional preparation needed without shortening any configured MIDI stage.
std::int64_t requiredMidiPreRoll(const HummingbirdMidi& converter, std::span<const TimedScoreNote> notes,
                                std::int64_t sampleRate);
// Conservative bound across every action exposed by the profile.
std::int64_t maximumMidiLeadSamples(const HummingbirdMidi& converter, std::int64_t sampleRate);
std::int64_t midiSelectionLeadSamples(const HummingbirdMidi& converter, const ScoreNote& note,
                                     std::int64_t sampleRate);

// Built and destroyed off the render thread; immutable after construction.
class MidiSchedule
{
public:
    MidiSchedule(const HummingbirdMidi& converter, std::span<const TimedScoreNote> notes,
                 std::int64_t sampleRate, std::size_t maxEvents);
    std::span<const ScheduledMidi> events() const noexcept { return events_; }
    // Worker only. For a nonnegative candidate, keep every selection and its
    // trigger on one side of the half-open cut. The caller must separately
    // prove that unread notes cannot cross it and reject a non-progressing cut.
    std::int64_t safeSelectionCut(std::int64_t candidate) const noexcept;
private:
    std::vector<ScheduledMidi> events_;
};

// Non-owning: the producer must keep the schedule alive until the consumer has
// stopped using it. No allocation, locks, I/O, or reference-count destruction.
class MidiScheduleCursor
{
public:
    explicit MidiScheduleCursor(const MidiSchedule& schedule) noexcept;
    // Blocks are half-open. If output is too small, nothing is consumed.
    bool render(std::int64_t blockStart, std::int64_t blockLength,
                std::span<ScheduledMidi> output, std::size_t& written) noexcept;
private:
    std::span<const ScheduledMidi> events_;
    std::size_t next_ = 0;
    std::int64_t nextBlockStart_ = 0;
};
}
