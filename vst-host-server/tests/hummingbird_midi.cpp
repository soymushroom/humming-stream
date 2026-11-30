#include "hummingbird_midi.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace humming;
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

template<typename F>
void rejects(F fn, const char* message)
{
    try { fn(); }
    catch (const std::invalid_argument&) { return; }
    require(false, message);
}

// All numbers in this fixture are synthetic, not Hummingbird assignments.
HummingbirdProfile fixture()
{
    return {5, 96, 17, 40, 100, 23, 1000us,
            {{"C", "major"}, {"Dm", "minor"}},
            {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}},
             {"minor", {SelectionMethod::chordRecognition, {21, 22, 23}, 24, std::nullopt}}},
            {{"strumDown", 25}, {"strumUp", 26}}};
}

void event(const MidiAction& actual, MidiMessage message, MidiRole role, int key,
           MidiAnchor anchor, std::chrono::microseconds offset)
{
    require(actual.message == message && actual.role == role && actual.channel == 5 &&
            actual.number == key && actual.anchor == anchor && actual.offset == offset &&
            actual.value == (message == MidiMessage::noteOn ? 96 : 0), "unexpected MIDI action");
}

int main()
{
    const HummingbirdMidi converter(fixture());
    const Measure score{"synthetic", "1", {"4/4", {
        {"0/1", "1/8", "chord", "C", "strumDown"},
        {"1/2", "1/2", "singleNote", "E1", "normal"},
        {"3/1", "5/1", "chord", "C", "strumUp"}
    }}};
    require(validateMeasure(score, converter.capabilities()).empty(), "profile capabilities validate mixed score");
    const auto init = converter.initialization();
    require(init.size() == 2 && init[0].message == MidiMessage::controlChange &&
            init[0].channel == 5 && init[0].number == 24 && init[0].value == 0 &&
            init[1].message == MidiMessage::controlChange && init[1].channel == 5 &&
            init[1].number == 54 && init[1].value == 23, "initialization CCs");

    ScoreNote note{"3/1", "5/1", "chord", "C", "strumDown"};
    auto actions = converter.convert(note);
    require(actions.size() == 6, "chord action count");
    event(actions[0], MidiMessage::noteOn, MidiRole::selection, 18, MidiAnchor::onset, -2000us);
    event(actions[1], MidiMessage::noteOff, MidiRole::selection, 18, MidiAnchor::onset, -1000us);
    event(actions[2], MidiMessage::noteOn, MidiRole::shape, 19, MidiAnchor::onset, -1000us);
    event(actions[3], MidiMessage::noteOff, MidiRole::shape, 19, MidiAnchor::onset, 0us);
    event(actions[4], MidiMessage::noteOn, MidiRole::trigger, 25, MidiAnchor::onset, 0us);
    event(actions[5], MidiMessage::noteOff, MidiRole::trigger, 25, MidiAnchor::end, 0us);
    note.articulation = "strumUp";
    actions = converter.convert(note);
    event(actions[4], MidiMessage::noteOn, MidiRole::trigger, 26, MidiAnchor::onset, 0us);
    event(actions[5], MidiMessage::noteOff, MidiRole::trigger, 26, MidiAnchor::end, 0us);
    require(actions[5].anchor == MidiAnchor::end && note.duration == "5/1",
            "cross-measure note ends at duration, not measure boundary");
    note.articulation = "normal";
    actions = converter.convert(note);
    event(actions[4], MidiMessage::noteOn, MidiRole::trigger, 20, MidiAnchor::onset, 0us);

    note.notation = "Dm";
    note.articulation = "strumDown";
    actions = converter.convert(note);
    require(actions.size() == 10, "recognition chord count");
    for (int i = 0; i < 3; ++i)
    {
        event(actions[i], MidiMessage::noteOn, MidiRole::selection, 21 + i, MidiAnchor::onset, -2000us);
        event(actions[i + 3], MidiMessage::noteOff, MidiRole::selection, 21 + i, MidiAnchor::onset, -1000us);
    }
    event(actions[6], MidiMessage::noteOn, MidiRole::shape, 24, MidiAnchor::onset, -1000us);
    event(actions[8], MidiMessage::noteOn, MidiRole::trigger, 25, MidiAnchor::onset, 0us);
    note.articulation = "normal";
    rejects([&] { converter.convert(note); }, "unconfigured chord normal key");

    note = {"0/1", "1/2", "singleNote", "E1", "normal"};
    actions = converter.convert(note);
    require(actions.size() == 4, "single action count");
    event(actions[0], MidiMessage::noteOn, MidiRole::selection, 17, MidiAnchor::onset, -1000us);
    event(actions[1], MidiMessage::noteOff, MidiRole::selection, 17, MidiAnchor::onset, 0us);
    event(actions[2], MidiMessage::noteOn, MidiRole::trigger, 40, MidiAnchor::onset, 0us);
    event(actions[3], MidiMessage::noteOff, MidiRole::trigger, 40, MidiAnchor::end, 0us);
    note.notation = "C4";
    require(converter.convert(note)[2].number == 72, "absolute octave mapping");
    note.notation = "Db4";
    require(converter.convert(note)[2].number == 73, "flat pitch mapping");
    note.notation = "D#-1";
    rejects([&] { converter.convert(note); }, "out of configured range");
    note.notation = "E1";
    note.articulation = "strumDown";
    rejects([&] { converter.convert(note); }, "single-note strum");
    note.articulation = "normal";
    note.duration = "0/1";
    rejects([&] { converter.convert(note); }, "invalid duration");
    note.duration = "1/1";
    note.beatOffset = "-1/1";
    rejects([&] { converter.convert(note); }, "invalid beat offset");
    note.beatOffset = "0/1";
    note.notation = "bad";
    rejects([&] { converter.convert(note); }, "invalid pitch");
    note = {"0/1", "1/1", "chord", "unknown", "strumDown"};
    rejects([&] { converter.convert(note); }, "unknown chord");
    note.notation = "C";
    note.articulation = "mutedStrumDown";
    rejects([&] { converter.convert(note); }, "unconfigured articulation");

    auto bad = fixture();
    bad.autoSustainOff = -1;
    rejects([&] { HummingbirdMidi invalid(bad); }, "missing off value");
    bad = fixture();
    bad.chordMappings["C"] = "missing";
    rejects([&] { HummingbirdMidi invalid(bad); }, "undefined action");
    bad = fixture();
    bad.chordActions["minor"].selectionNotes = {21, 21};
    rejects([&] { HummingbirdMidi invalid(bad); }, "duplicate recognition note");
    bad = fixture();
    bad.stageGap = 0us;
    rejects([&] { HummingbirdMidi invalid(bad); }, "zero timing gap");
    bad = fixture();
    bad.channel = 0;
    rejects([&] { HummingbirdMidi invalid(bad); }, "invalid channel");
    bad = fixture();
    bad.strumKeys["invented"] = 25;
    rejects([&] { HummingbirdMidi invalid(bad); }, "unknown articulation profile");
    auto wide = fixture();
    wide.singleMinPitch = 0;
    const HummingbirdMidi wideConverter(wide);
    note = {"0/1", "1/1", "singleNote", "C-0", "normal"};
    require(wideConverter.convert(note)[2].number == 24, "negative-zero octave notation");
    note.notation = "B#-3";
    require(wideConverter.convert(note)[2].number == 0, "enharmonic lower MIDI bound");
}
