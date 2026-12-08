#pragma once

#include "midi_schedule.h"
#include "realtime_voices.h"

#include <array>
#include <memory>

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
    // Worker-side prototype: full selection sequences in [begin, end).
    // Trigger durations may end outside the range and remain in the voice ledger.
    MidiRenderPlan(const MidiSchedule& schedule, std::int64_t begin, std::int64_t end);
    std::size_t eventCount() const noexcept { return events_.size(); }
private:
    struct Event { ScheduledMidi midi; std::uint64_t duration = 0; };
    std::vector<Event> events_;
    std::size_t pendingPrefixCount_ = 0;
    friend class RealtimeMidi;
};

// Single owner at a time; ownership may transfer at an exclusive block fence.
// Attached plans must outlive the renderer's reference and be reclaimed off-thread.
// No allocation, locks, or I/O here.
class RealtimeMidi
{
public:
    struct Segment
    {
        // Null continues the currently attached plan.
        const MidiRenderPlan* plan;
        std::uint32_t frames;
    };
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
    bool pendingStart(VoiceRetime& voice) const noexcept;
    bool retimePendingStart(const VoiceRetime& voice) noexcept;
    std::unique_ptr<MidiRenderPlan> prependPending(const MidiRenderPlan& following,
                                                   const VoiceRetime& voice) const;
    bool replacePending(const MidiRenderPlan& plan) noexcept;
    bool snapshotVoices(std::span<VoiceRetime> output, std::size_t& written) const noexcept
    {
        return voices_.snapshot(output, written);
    }
    bool render(PlaybackState state, std::uint32_t frames, std::span<RenderMidiEvent> output,
                std::size_t& written) noexcept;
    // The entire block commits or none of it does. Plans remain caller-owned.
    bool renderSegments(std::span<const Segment> segments, std::span<RenderMidiEvent> output,
                        std::size_t& written) noexcept;
private:
    const MidiRenderPlan* plan_ = nullptr;
    std::size_t next_ = 0;
    std::int64_t sample_ = 0;
    std::uint64_t pendingDuration_ = 0;
    RealtimeVoices voices_;
    std::array<std::array<bool, 128>, 16> keys_{};
};
}
