#include "hummingbird_profile.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace humming;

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

int main()
{
    const HummingbirdMidi target(loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH));
    const auto init = target.initialization();
    require(init.size() == 2 && init[1].number == 54 && init[1].value == 127, "target initialization");
    const auto capabilities = target.capabilities();
    require(capabilities.chords.empty() && capabilities.singleNotes.empty(), "target capabilities");
    rejects([&] { target.convert({"0/1", "1/1", "singleNote", "E3", "normal"}); },
            "unverified single pitch");
    rejects([&] { target.convert({"0/1", "1/1", "chord", "C", "strumDown"}); }, "unverified chord");
    rejects([] { loadHummingbirdProfile("missing-profile.yaml"); }, "missing file");

    const std::string fixture = R"yaml(
schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: 5
  velocity: 96
  stageGapMs: 10
  singleNoteMappings: {}
  chordShapeKeys: {shape1: 19}
  strumKeys: {fullDown: 25}
  controllers: {autoSustain: 54}
  controllerValues: {autoSustainOff: 127}
notationMappings:
  chords: {C: major}
logicalActions:
  singleNote:
    instrumentSelection: {method: instrumentSelectKey, midiNote: 17}
  major:
    chordSelection: {method: chordRecognition, midiNotes: [18, 21, 25]}
    shapeSelection: {method: keySwitch, midiNote: 19}
articulations:
  normal: {trigger: normalKey}
  strumDown: {triggerKey: fullDown}
)yaml";
    const HummingbirdMidi synthetic(parseHummingbirdProfile(fixture));
    const auto chord = synthetic.convert({"0/1", "1/1", "chord", "C", "strumDown"});
    require(chord.size() == 10 && chord[0].number == 18 && chord[6].number == 19 &&
            chord[8].number == 25 && chord[0].channel == 5, "synthetic chord conversion");

    auto invalid = fixture;
    invalid.replace(invalid.find("autoSustainOff: 127"), 19, "autoSustainOff: 0");
    rejects([&] { parseHummingbirdProfile(invalid); }, "invalid sustain off");
    invalid = fixture + "\nschemaVersion: 2\n";
    rejects([&] { parseHummingbirdProfile(invalid); }, "duplicate profile field");
    invalid = fixture + "\nunexpected: 1\n";
    rejects([&] { parseHummingbirdProfile(invalid); }, "unknown profile field");
    invalid = fixture;
    invalid.replace(invalid.find("triggerKey: fullDown"), 20, "triggerKey: missing");
    rejects([&] { parseHummingbirdProfile(invalid); }, "undefined trigger key");
    invalid = fixture;
    invalid.replace(invalid.find("midiNotes: [18, 21, 25]"), 23, "midiNotes: [18, 18]");
    rejects([&] { parseHummingbirdProfile(invalid); }, "duplicate recognition note");
    invalid = fixture;
    invalid.replace(invalid.find("shape1: 19"), 10, "shape1: 128");
    rejects([&] { parseHummingbirdProfile(invalid); }, "invalid unused MIDI key");
    invalid = fixture;
    invalid.replace(invalid.find("schemaVersion: 2"), 16, "schemaVersion: 1");
    rejects([&] { parseHummingbirdProfile(invalid); }, "legacy profile version");
    invalid = fixture;
    invalid.replace(invalid.find("singleNoteMappings: {}"), 22, "singleNoteMappings: {E3: 64}");
    rejects([&] { parseHummingbirdProfile(invalid); }, "unimplemented pitch mapping");
    invalid = fixture;
    invalid.erase(invalid.find("  singleNoteMappings: {}\n"), 25);
    rejects([&] { parseHummingbirdProfile(invalid); }, "missing pitch mapping must not default");
    rejects([&] { parseHummingbirdProfile(fixture + "\n---\n{}\n"); }, "multiple documents");
    rejects([] { parseHummingbirdProfile("schemaVersion: ["); }, "invalid YAML");
}
