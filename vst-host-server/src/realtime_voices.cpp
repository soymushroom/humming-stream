#include "realtime_voices.h"

#include <algorithm>

namespace humming
{
bool RealtimeVoices::active(int channel, int note) const noexcept
{
    return std::any_of(voices_.begin(), voices_.end(), [&](const Voice& voice) {
        return voice.used && voice.channel == channel && voice.note == note;
    });
}
bool RealtimeVoices::snapshot(std::span<VoiceRetime> output, std::size_t& written) const noexcept
{
    written = 0;
    const auto count = static_cast<std::size_t>(std::count_if(voices_.begin(), voices_.end(),
                                                              [](const Voice& v) { return v.used; }));
    if (count > output.size()) return false;
    for (const auto& voice : voices_)
        if (voice.used) output[written++] = {voice.channel, voice.note, voice.remaining};
    return true;
}

bool RealtimeVoices::retime(std::span<const VoiceRetime> changes) noexcept
{
    if (changes.size() > capacity) return false;
    auto next = voices_;
    for (std::size_t i = 0; i < changes.size(); ++i)
    {
        const auto& change = changes[i];
        for (std::size_t j = 0; j < i; ++j)
            if (changes[j].channel == change.channel && changes[j].note == change.note) return false;
        auto voice = std::find_if(next.begin(), next.end(), [&](const Voice& v) {
            return v.used && v.channel == change.channel && v.note == change.note;
        });
        if (voice == next.end() || (voice->remaining == 0 && change.remainingSamples != 0)) return false;
        voice->remaining = change.remainingSamples;
    }
    voices_ = next;
    return true;
}

bool RealtimeVoices::render(PlaybackState state, std::uint32_t frames,
                            std::span<const VoiceStart> starts, std::span<VoiceEvent> output,
                            std::size_t& written) noexcept
{
    written = 0;
    if (!frames || starts.size() > capacity || (state != PlaybackState::Playing && !starts.empty())) return false;
    for (std::size_t i = 0; i < starts.size(); ++i)
    {
        const auto& s = starts[i];
        if (s.sampleOffset >= frames || !s.durationSamples || s.channel < 1 || s.channel > 16 ||
            s.note < 0 || s.note > 127 || s.velocity < 1 || s.velocity > 127 ||
            (i && starts[i - 1].sampleOffset > s.sampleOffset)) return false;
    }
    auto next = voices_;
    std::size_t count = 0;
    const auto emit = [&](VoiceEvent event) {
        if (count >= output.size()) return false;
        output[count++] = event;
        return true;
    };
    if (state == PlaybackState::Stopped)
    {
        for (auto& voice : next)
            if (voice.used)
            {
                if (!emit({0, MidiMessage::noteOff, voice.channel, voice.note, 0})) return false;
                voice.used = false;
            }
    }
    else if (state == PlaybackState::Playing || state == PlaybackState::WaitingForData)
    {
        std::size_t startIndex = 0;
        std::uint32_t cursor = 0;
        while (cursor < frames)
        {
            std::uint64_t distance = frames - cursor;
            if (startIndex < starts.size()) distance = std::min<std::uint64_t>(distance, starts[startIndex].sampleOffset - cursor);
            for (const auto& voice : next) if (voice.used) distance = std::min(distance, voice.remaining);
            for (auto& voice : next) if (voice.used) voice.remaining -= distance;
            cursor += static_cast<std::uint32_t>(distance);
            if (cursor == frames) break;
            for (auto& voice : next)
                if (voice.used && voice.remaining == 0)
                {
                    if (!emit({cursor, MidiMessage::noteOff, voice.channel, voice.note, 0})) return false;
                    voice.used = false;
                }
            while (startIndex < starts.size() && starts[startIndex].sampleOffset == cursor)
            {
                const auto& start = starts[startIndex++];
                auto free = next.end();
                for (auto it = next.begin(); it != next.end(); ++it)
                {
                    if (it->used && it->channel == start.channel && it->note == start.note) return false;
                    if (!it->used && free == next.end()) free = it;
                }
                if (free == next.end() || !emit({cursor, MidiMessage::noteOn, start.channel, start.note, start.velocity}))
                    return false;
                *free = {true, start.channel, start.note, start.durationSamples};
            }
        }
    }
    else if (state == PlaybackState::Paused)
    {
        for (auto& voice : next)
            if (voice.used && voice.remaining == 0)
            {
                if (!emit({0, MidiMessage::noteOff, voice.channel, voice.note, 0})) return false;
                voice.used = false;
            }
    }
    else return false;
    voices_ = next;
    written = count;
    return true;
}
}
