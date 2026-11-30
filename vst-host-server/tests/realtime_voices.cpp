#include "realtime_voices.h"

#include <array>
#include <cstdlib>
#include <iostream>

using namespace humming;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main()
{
    RealtimeVoices voices;
    std::array<VoiceEvent, 8> out{};
    std::size_t written = 0;
    const std::array initial{VoiceStart{0, 1024, 5, 40, 96}};
    require(!voices.render(PlaybackState::Playing, 512, initial, std::span(out).first(0), written),
            "insufficient output rejected atomically");
    require(voices.render(PlaybackState::Playing, 512, initial, out, written) && written == 1 &&
            out[0].message == MidiMessage::noteOn, "start");
    require(voices.render(PlaybackState::Paused, 512, {}, out, written) && written == 0, "pause holds");
    require(voices.render(PlaybackState::WaitingForData, 512, {}, out, written) && written == 0,
            "waiting advances to boundary without retrigger");
    require(voices.render(PlaybackState::WaitingForData, 512, {}, out, written) && written == 1 &&
            out[0].sampleOffset == 0 && out[0].message == MidiMessage::noteOff,
            "waiting finishes held note");
    require(!voices.render(PlaybackState::WaitingForData, 512, initial, out, written), "waiting rejects starts");

    const std::array starts{VoiceStart{100, 800, 5, 40, 96}, VoiceStart{300, 1000, 5, 41, 96}};
    require(voices.render(PlaybackState::Playing, 512, starts, out, written) && written == 2 &&
            out[0].sampleOffset == 100 && out[1].sampleOffset == 300, "appended starts");
    const std::array retimes{VoiceRetime{5, 40, 100}, VoiceRetime{5, 41, 300}};
    require(voices.retime(retimes), "tempo retimes at boundary");
    const std::array invalid{VoiceRetime{5, 40, 1}, VoiceRetime{5, 42, 1}};
    require(!voices.retime(invalid), "invalid retime is atomic");
    require(voices.render(PlaybackState::WaitingForData, 512, {}, out, written) && written == 2 &&
            out[0].sampleOffset == 100 && out[1].sampleOffset == 300, "retimed ends preserved in wait");

    const std::array duplicate{VoiceStart{0, 100, 5, 40, 96}, VoiceStart{1, 100, 5, 40, 96}};
    require(!voices.render(PlaybackState::Playing, 512, duplicate, out, written), "same-key overlap rejected");
    require(voices.render(PlaybackState::Playing, 512, initial, out, written) && written == 1,
            "failed render did not start a voice");
    require(voices.render(PlaybackState::Stopped, 512, {}, out, written) && written == 1 &&
            out[0].sampleOffset == 0 && out[0].message == MidiMessage::noteOff, "stop silences");

    const std::array boundary{VoiceStart{0, 512, 5, 40, 96}};
    require(voices.render(PlaybackState::Playing, 512, boundary, out, written) && written == 1, "boundary start");
    require(voices.render(PlaybackState::Paused, 512, {}, out, written) && written == 1 &&
            out[0].message == MidiMessage::noteOff, "pause emits already-due end");

    const std::array longNote{VoiceStart{0, 1536, 5, 40, 96}};
    const std::array appended{VoiceStart{0, 512, 5, 41, 96}};
    require(voices.render(PlaybackState::Playing, 512, longNote, out, written) && written == 1,
            "long note starts");
    require(voices.render(PlaybackState::WaitingForData, 512, {}, out, written) && written == 0,
            "long note sustains while waiting");
    require(voices.render(PlaybackState::Playing, 512, appended, out, written) && written == 1 &&
            out[0].note == 41 && out[0].message == MidiMessage::noteOn,
            "append starts without retriggering held note");
    require(voices.render(PlaybackState::Playing, 512, {}, out, written) && written == 2 &&
            out[0].message == MidiMessage::noteOff && out[1].message == MidiMessage::noteOff,
            "both notes end after append");
}
