#pragma once

#include "midi_schedule.h"
#include "realtime_voices.h"

#include <array>

namespace humming
{
struct RenderMidiEvent
{
    std::uint32_t sampleOffset;
    MidiMessage message;
    MidiRole role;
    int channel;
    int number;
    int value;
};

// Prepared and destroyed off the render thread.
class MidiRenderPlan
{
public:
    explicit MidiRenderPlan(const MidiSchedule& schedule);
    std::size_t eventCount() const noexcept { return events_.size(); }
private:
    struct Event { ScheduledMidi midi; std::uint64_t duration = 0; };
    std::vector<Event> events_;
    friend class RealtimeMidi;
};

// Single owner at a time; ownership may transfer at an exclusive block fence.
// Attached plans must outlive the renderer's reference and be reclaimed off-thread.
// No allocation, locks, or I/O here.
class RealtimeMidi
{
public:
    bool attach(const MidiRenderPlan& plan) noexcept;
    bool detach() noexcept;
    // At a fenced block boundary, discard future starts and release any
    // in-flight selection keys without ending active trigger voices.
    bool cancelPending(std::span<RenderMidiEvent> output, std::size_t& written) noexcept;
    std::int64_t planSample() const noexcept { return sample_; }
    bool canContinuePreparation(const MidiRenderPlan& plan) const noexcept;
    bool continuePreparation(const MidiRenderPlan& plan) noexcept;
    bool drained() const noexcept;
    bool retime(std::span<const VoiceRetime> changes) noexcept { return voices_.retime(changes); }
    bool snapshotVoices(std::span<VoiceRetime> output, std::size_t& written) const noexcept
    {
        return voices_.snapshot(output, written);
    }
    bool render(PlaybackState state, std::uint32_t frames, std::span<RenderMidiEvent> output,
                std::size_t& written) noexcept;
private:
    const MidiRenderPlan* plan_ = nullptr;
    std::size_t next_ = 0;
    std::int64_t sample_ = 0;
    RealtimeVoices voices_;
    std::array<std::array<bool, 128>, 16> keys_{};
};
}
