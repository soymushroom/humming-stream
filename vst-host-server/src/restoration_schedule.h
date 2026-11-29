#pragma once

#include "held_notes.h"
#include "midi_schedule.h"

#include <memory>

namespace humming
{
// The control thread supplies the tempo-resolved absolute end sample of each
// held note, in candidate order. The expected revision must match the score
// snapshot used for those calculations. The returned plan can be handed to the
// render thread through MidiScheduleHandoff.
std::unique_ptr<MidiSchedule> prepareRestorationSchedule(
    const HeldNotes& held, std::int64_t expectedRevision, const HummingbirdMidi& converter,
    std::int64_t onsetSample, std::span<const std::int64_t> endSamples,
    std::int64_t sampleRate, std::size_t maxEvents);
}
