#pragma once

#include "hummingbird_midi.h"
#include "playback_state.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace humming
{
struct VoiceStart
{
    std::uint32_t sampleOffset;
    std::uint64_t durationSamples;
    int channel;
    int note;
    int velocity;
};
struct VoiceRetime
{
    int channel;
    int note;
    std::uint64_t remainingSamples;
};
struct VoiceEvent
{
    std::uint32_t sampleOffset;
    MidiMessage message;
    int channel;
    int note;
    int velocity;
};

// Render-thread-only bounded ledger. Prevalidated selection/shape events are
// delivered separately. It neither owns snapshots nor touches external state.
class RealtimeVoices
{
public:
    static constexpr std::size_t capacity = 128;
    // Retime active notes at a block boundary after tempo changes. All-or-none.
    bool retime(std::span<const VoiceRetime> changes) noexcept;
    bool snapshot(std::span<VoiceRetime> output, std::size_t& written) const noexcept;
    bool active(int channel, int note) const noexcept;
    // Events are sorted by sample offset. Failure leaves the ledger unchanged;
    // callers must ignore output on failure. Waiting advances note ends without
    // accepting starts. Paused freezes ends. Stopped terminates all notes.
    bool render(PlaybackState state, std::uint32_t frames, std::span<const VoiceStart> starts,
                std::span<VoiceEvent> output, std::size_t& written) noexcept;
private:
    struct Voice { bool used = false; int channel = 0, note = 0; std::uint64_t remaining = 0; };
    std::array<Voice, capacity> voices_{};
};
}
