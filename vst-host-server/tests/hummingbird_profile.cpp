#include "hummingbird_profile.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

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

int main() try
{
    const HummingbirdMidi target(loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH));
    const auto init = target.initialization();
    require(init.size() == 2 && init[1].number == 54 && init[1].value == 127, "target initialization");
    const auto capabilities = target.capabilities();
    std::size_t chordCombinations = 0;
    for (const auto& [chordName, shapes] : capabilities.chordAllowedShapeArticulations)
        for (const auto& [shape, names] : shapes)
            chordCombinations += names.size();
    require(capabilities.chords.size() == 336 && chordCombinations == 20832 &&
            capabilities.singleNotes.size() == 45 &&
            capabilities.singleNoteArticulations ==
                std::set<std::string>{"normal", "legatoSlide", "hammerOn", "pullOff", "trill",
                                      "naturalHarmonics"} &&
            !capabilities.singleNoteArticulationNotes.contains("trill") &&
            capabilities.singleNoteArticulationNotes.at("naturalHarmonics").size() == 42 &&
            capabilities.singleNoteArticulationNotes.at("naturalHarmonics").contains("E3") &&
            capabilities.singleNoteArticulationNotes.at("naturalHarmonics").contains("A6") &&
            !capabilities.singleNoteArticulationNotes.at("naturalHarmonics").contains("C7") &&
            capabilities.chordShapes == std::set<std::string>{"shape1", "shape2", "shape3", "shape4", "shape5"} &&
            capabilities.playKeys == std::set<std::string>{"fingerReleaseFretNoise", "glissDown",
                                                          "fretPositionChangeNoise", "pickingNoise",
                                                          "mutedBrush"},
            "target exposes 20832 chord combinations and the five approved Play Keys");
    require(capabilities.fx.size() == 4 &&
            capabilities.fx.at("harmonicsFx").size() == 16 &&
            capabilities.fx.at("harmonicsFx").contains("64") &&
            capabilities.fx.at("harmonicsFx").contains("79") &&
            !capabilities.fx.at("harmonicsFx").contains("80") &&
            capabilities.fx.at("percussionFx").size() == 34 &&
            capabilities.fx.at("percussionFx").contains("64") &&
            capabilities.fx.at("percussionFx").contains("97") &&
            !capabilities.fx.at("percussionFx").contains("98") &&
            capabilities.fx.at("glissFx").size() == 18 &&
            capabilities.fx.at("glissFx").contains("64") &&
            capabilities.fx.at("glissFx").contains("81") &&
            !capabilities.fx.at("glissFx").contains("82") &&
            capabilities.fx.at("noiseFx").size() == 20 &&
            capabilities.fx.at("noiseFx").contains("64") &&
            capabilities.fx.at("noiseFx").contains("83") &&
            !capabilities.fx.at("noiseFx").contains("84") &&
            !capabilities.fx.contains("brushStrokeFx"),
            "target publishes only the user-approved profile-mapped FX ranges");
    const auto firstSingle = target.convert({"0/1", "1/1", "singleNote", "E3", "normal"});
    const auto lastSingle = target.convert({"0/1", "1/1", "singleNote", "C7", "normal"});
    require(firstSingle.size() == 4 && firstSingle[0].number == 40 &&
            firstSingle[0].offset == std::chrono::milliseconds(-50) &&
            firstSingle[2].message == MidiMessage::noteOn && firstSingle[2].number == 64 &&
            firstSingle[2].channel == 1 && firstSingle[2].value == 100 &&
            firstSingle[3].message == MidiMessage::noteOff && firstSingle[3].number == 64 &&
            firstSingle[3].anchor == MidiAnchor::end &&
            lastSingle[2].number == 108 && lastSingle[3].number == 108,
            "Normal Key boundaries map to their profile MIDI input values");
    const auto slide = target.convert({"0/1", "1/1", "singleNote", "E3", "legatoSlide"});
    const auto hammer = target.convert({"0/1", "1/1", "singleNote", "E3", "hammerOn"});
    const auto pull = target.convert({"0/1", "1/1", "singleNote", "E3", "pullOff"});
    require(slide.size() == 4 && slide[0].number == 24 &&
            slide[2].number == firstSingle[2].number &&
            slide[3].number == firstSingle[3].number &&
            hammer.size() == 4 && hammer[0].number == 38 &&
            hammer[2].number == firstSingle[2].number &&
            pull.size() == 4 && pull[0].number == 38 &&
            pull[2].number == firstSingle[2].number,
            "single-note articulations select their documented instrument modes");
    const auto trillLow = target.convert({"0/1", "1/1", "singleNote", "E3", "trill"});
    const auto trillHigh = target.convert({"0/1", "1/1", "singleNote", "C7", "trill"});
    require(trillLow.size() == 4 && trillLow[0].number == 38 &&
            trillLow[0].role == MidiRole::selection && trillLow[0].offset == -50ms &&
            trillLow[2].number == 64 && trillLow[2].role == MidiRole::trigger &&
            trillLow[3].anchor == MidiAnchor::end &&
            trillHigh[0].number == 38 && trillHigh[2].number == 108,
            "Trill shares selection key 38 and maps the whole E3-C7 Normal Key range");
    const auto naturalHarmonicsLow =
        target.convert({"0/1", "1/1", "singleNote", "E3", "naturalHarmonics"});
    const auto naturalHarmonicsHigh =
        target.convert({"0/1", "1/1", "singleNote", "A6", "naturalHarmonics"});
    require(naturalHarmonicsLow.size() == 4 && naturalHarmonicsLow[0].number == 37 &&
            naturalHarmonicsLow[0].role == MidiRole::selection &&
            naturalHarmonicsLow[0].offset == -50ms &&
            naturalHarmonicsLow[1].message == MidiMessage::noteOff &&
            naturalHarmonicsLow[2].number == 64 && naturalHarmonicsLow[2].role == MidiRole::trigger &&
            naturalHarmonicsLow[3].anchor == MidiAnchor::end &&
            naturalHarmonicsHigh[0].number == 37 && naturalHarmonicsHigh[2].number == 105,
            "Natural Harmonics uses note-label notation, selection key 37, and mapped 64–105 inputs");
    const auto fx1 = target.convert({"0/1", "1/1", "fx", "79", "harmonicsFx"});
    const auto fx2 = target.convert({"0/1", "1/1", "fx", "97", "percussionFx"});
    const auto fx3 = target.convert({"0/1", "1/1", "fx", "81", "glissFx"});
    const auto fx4 = target.convert({"0/1", "1/1", "fx", "83", "noiseFx"});
    require(fx1[0].number == 35 && fx1[2].number == 79 &&
            fx2[0].number == 39 && fx2[2].number == 97 &&
            fx3[0].number == 34 && fx3[2].number == 81 &&
            fx4[0].number == 33 && fx4[2].number == 83,
            "FX1–4 use the approved selection keys and boundary input mappings");
    rejects([&] { target.convert({"0/1", "1/1", "singleNote", "A#6", "naturalHarmonics"}); },
            "Natural Harmonics above A6 is rejected");
    rejects([&] { target.convert({"0/1", "1/1", "singleNote", "D#3", "naturalHarmonics"}); },
            "Natural Harmonics below E3 is rejected");
    rejects([&] { target.convert({"0/1", "1/1", "fx", "80", "harmonicsFx"}); },
            "FX1 keys outside its approved range are rejected");
    rejects([&] { target.convert({"0/1", "1/1", "fx", "98", "percussionFx"}); },
            "FX2 keys outside its approved range are rejected");
    rejects([&] { target.convert({"0/1", "1/1", "fx", "82", "glissFx"}); },
            "FX3 keys outside its approved range are rejected");
    rejects([&] { target.convert({"0/1", "1/1", "fx", "84", "noiseFx"}); },
            "FX4 keys outside its approved range are rejected");
    const auto existingPlayKey = target.convert({"0/1", "1/1", "playKey", "glissDown", ""});
    require(existingPlayKey.size() == 2 && existingPlayKey[0].number == 30,
            "existing general Play Keys remain independently playable");
    const auto cStrum = target.convert({"0/1", "1/1", "chord", "C", "strumDown"});
    const auto gStrum = target.convert({"0/1", "1/1", "chord", "G", "strumDown"});
    require(cStrum.size() == 10 && cStrum[0].number == 0 && cStrum[0].offset == -20ms &&
            cStrum[3].number == 0 && cStrum[3].offset == -10ms &&
            cStrum[6].number == 113 && cStrum[6].offset == -10ms &&
            cStrum[8].number == 48 && cStrum[8].offset == 0us &&
            cStrum[9].number == 48 && cStrum[9].anchor == MidiAnchor::end &&
            gStrum.size() == 10 && gStrum[0].number == 7 &&
            gStrum[1].number == 11 && gStrum[2].number == 14 &&
            gStrum[8].number == 48,
            "verified C/G down-strums use the recorded ordered MIDI sequence");
    rejects([&] { target.convert({"0/1", "1/1", "singleNote", "E2", "normal"}); },
            "label below supported range");
    rejects([&] { target.convert({"0/1", "1/1", "singleNote", "C#7", "normal"}); },
            "label above supported range");
    require(target.convert({"0/1", "1/1", "chord", "Am", "strumDown"})[8].number == 48 &&
            target.convert({"0/1", "1/1", "chord", "C", "strumUp"})[8].number == 49,
            "new chord and strum use the documented MIDI triggers");
    rejects([&] { target.convert({"0/1", "1/1", "chord", "Cm", "arpeggioString5", {}, "shape3"}); },
            "failed chord-shape-arpeggio combination is not released");
    rejects([&] { target.convert({"0/1", "1/1", "chord", "C RUSH", "arpeggioString1"}); },
            "an excluded default-shape articulation is not released when shape is omitted");
    rejects([&] { target.convert({"0/1", "1/1", "chord", "C RUSH", "arpeggioString6", {}, "shape4"}); },
            "an arpeggio failing the middle-window measurement is not released");
    const auto picking = target.convert({"0/1", "1/1", "playKey", "pickingNoise", ""});
    const auto muted = target.convert({"0/1", "1/1", "playKey", "mutedBrush", ""});
    require(picking.size() == 2 && picking[0].number == 44 && picking[0].role == MidiRole::trigger &&
            muted.size() == 2 && muted[0].number == 45 && muted[0].role == MidiRole::trigger,
            "approved Picking Noise and Muted Brush use Play Keys 44 and 45");
    rejects([&] { target.convert({"0/1", "1/1", "playKey", "mutedBrushNoise", ""}); },
            "the unrelated verification-only mutedBrushNoise name is not a production Play Key");
    rejects([&] { target.convert({"0/1", "1/1", "playKey", "repeatSameNote", ""}); },
            "a Play Key failing the middle-window measurement is not released");
    rejects([&] { target.convert({"0/1", "1/1", "chord", "C", "normal"}); },
            "unconfigured normal chord key");
    rejects([&] { target.convert({"0/1", "1/1", "singleNote", "E3", "strumDown"}); },
            "single-note strum is not released");
    rejects([] { loadHummingbirdProfile("missing-profile.yaml"); }, "missing file");

    const std::string fixture = R"yaml(
schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: 5
  velocity: 96
  stageGapMs: 10
  chordStageGapMs: 20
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
fxMappings:
  harmonicsFx: {selectionKey: 13, noteMappings: {"35": 55}}
  percussionFx: {selectionKey: 14, noteMappings: {"40": 56}}
  glissFx: {selectionKey: 15, noteMappings: {"41": 57}}
  noiseFx: {selectionKey: 16, noteMappings: {"42": 58}}
)yaml";
    const HummingbirdMidi synthetic(parseHummingbirdProfile(fixture));
    require(synthetic.capabilities().fx ==
                std::map<std::string, std::set<std::string>>{
                    {"noiseFx", {"42"}}, {"glissFx", {"41"}},
                    {"harmonicsFx", {"35"}}, {"percussionFx", {"40"}}},
            "profile mappings define supported FX notation by articulation");
    const auto fx = synthetic.convert({"0/1", "1/2", "fx", "35", "harmonicsFx", 83});
    require(fx.size() == 4 && fx[0].message == MidiMessage::noteOn &&
            fx[0].role == MidiRole::selection && fx[0].number == 13 &&
            fx[0].channel == 5 && fx[0].offset == -10ms &&
            fx[1].message == MidiMessage::noteOff && fx[1].number == 13 &&
            fx[2].message == MidiMessage::noteOn && fx[2].role == MidiRole::trigger &&
            fx[2].number == 55 && fx[2].value == 83 &&
            fx[3].message == MidiMessage::noteOff && fx[3].number == 55 &&
            fx[3].anchor == MidiAnchor::end,
            "FX selects the profile instrument before its mapped note and preserves velocity");
    require(synthetic.convert({"0/1", "1/1", "fx", "40", "percussionFx"})[2].number == 56 &&
            synthetic.convert({"0/1", "1/1", "fx", "41", "glissFx"})[2].number == 57 &&
    synthetic.convert({"0/1", "1/1", "fx", "42", "noiseFx"})[2].number == 58,
            "each configured FX articulation uses its own profile key");
    rejects([&] { synthetic.convert({"0/1", "1/1", "fx", "43", "glissFx"}); },
            "unmapped numeric FX key is rejected");
    rejects([&] { synthetic.convert({"0/1", "1/1", "fx", "35", "pickingNoise"}); },
            "unverified picking noise is not an FX articulation");
    rejects([&] { synthetic.convert({"0/1", "1/1", "fx", "42", "brushStrokeFx"}); },
            "the deprecated FX4 name is not an FX articulation");
    auto invalidFxProfile = parseHummingbirdProfile(fixture);
    invalidFxProfile.fxMappings["pickingNoise"] = {16, {{"35", 55}}};
    rejects([&] { HummingbirdMidi invalid(invalidFxProfile); },
            "profile cannot configure picking noise as an FX articulation");
    invalidFxProfile = parseHummingbirdProfile(fixture);
    invalidFxProfile.fxMappings["harmonicsFx"].noteMappings["thirty-five"] = 55;
    rejects([&] { HummingbirdMidi invalid(invalidFxProfile); },
            "profile cannot configure nonnumeric FX notation");
    const auto chord = synthetic.convert({"0/1", "1/1", "chord", "C", "strumDown"});
    require(chord.size() == 10 && chord[0].number == 18 && chord[6].number == 19 &&
            chord[8].number == 25 && chord[0].channel == 5 &&
            chord[0].offset == -40ms && chord[3].offset == -20ms,
            "chord timing is independently configured from single-note timing");

    auto arpeggioFixture = fixture;
    arpeggioFixture.replace(arpeggioFixture.find("strumKeys: {fullDown: 25}"), 25,
                            "strumKeys: {fullDown: 25, string6: 52}");
    arpeggioFixture.insert(arpeggioFixture.find("fxMappings:"),
                           "  arpeggioString6: {triggerKey: string6}\n");
    const HummingbirdMidi arpeggio(parseHummingbirdProfile(arpeggioFixture));
    const auto arpeggioActions = arpeggio.convert({"0/1", "1/1", "chord", "C", "arpeggioString6"});
    require(arpeggioActions[8].number == 52 && arpeggioActions[8].role == MidiRole::trigger,
            "configured arpeggio selects its string key");
    require(target.convert({"0/1", "1/1", "chord", "C", "arpeggioString6"})[8].number == 52,
            "released arpeggio uses its string key");

    const HummingbirdMidi candidates(loadHummingbirdProfile(VERIFICATION_PROFILE_PATH));
    require(candidates.capabilities().singleNotes == capabilities.singleNotes,
            "verification profile preserves existing Normal Key labels");
    const auto gm = candidates.convert({"0/1", "1/1", "chord", "Gm", "arpeggioString5", {}, "shape2"});
    require(gm[0].number == 19 && gm[1].number == 22 && gm[2].number == 26 &&
            gm[6].number == 114 && gm[8].number == 53,
            "documented Gm recognition, shape and arpeggio keys are mapped");
    const auto g9sus4 = candidates.convert({"0/1", "1/1", "chord", "G9sus4", "strumUp"});
    require(g9sus4[0].number == 7 && g9sus4[1].number == 9 &&
            g9sus4[2].number == 12 && g9sus4[3].number == 17 &&
            g9sus4[10].number == 49, "documented G9sus4 recognition and up-strum are mapped");
    const auto brush = candidates.convert({"0/1", "1/1", "playKey", "mutedBrushNoise", ""});
    require(brush.size() == 2 && brush[0].number == 33, "muted brush Play Key is mapped");
    rejects([&] { candidates.convert({"0/1", "1/1", "chord", "Am", "strumDown"}); },
            "unidentified chord recognition is not guessed");
    rejects([&] { candidates.convert({"0/1", "1/1", "chord", "Gm", "arpeggioString5", {}, "shape5"}); },
            "an unidentified chord and shape combination is rejected");
    rejects([&] { candidates.convert({"0/1", "1/1", "chord", "Gm", "arpeggioString6", {}, "shape2"}); },
            "an unidentified chord and arpeggio combination is rejected");
    rejects([&] { parseHummingbirdProfile(fixture + "\nchordAllowedShapes: {C: [shape1]}\n"); },
            "shape restrictions require articulation restrictions");
    rejects([&] { parseHummingbirdProfile(fixture + "\nchordAllowedShapes: {}\n"); },
            "explicit empty restrictions cannot disable validation");
    auto invalidFxMappings = fixture;
    const auto fxMappingsStart = invalidFxMappings.find("fxMappings:");
    invalidFxMappings.replace(fxMappingsStart, invalidFxMappings.size() - fxMappingsStart, "fxMappings: []\n");
    rejects([&] { parseHummingbirdProfile(invalidFxMappings); }, "FX mappings must be a mapping");

    auto shapeSpecific = fixture;
    shapeSpecific.replace(shapeSpecific.find("chordShapeKeys: {shape1: 19}"), 28,
                          "chordShapeKeys: {shape1: 19, shape2: 20}");
    shapeSpecific.replace(shapeSpecific.find("strumKeys: {fullDown: 25}"), 25,
                          "strumKeys: {fullDown: 25, string5: 53}");
    shapeSpecific.insert(shapeSpecific.find("fxMappings:"),
                         "  arpeggioString5: {triggerKey: string5}\n");
    shapeSpecific += "chordAllowedShapeArticulations:\n"
                     "  C:\n"
                     "    shape1: [strumDown, arpeggioString5]\n"
                     "    shape2: [strumDown]\n";
    const HummingbirdMidi matrix(parseHummingbirdProfile(shapeSpecific));
    require(matrix.convert({"0/1", "1/1", "chord", "C", "arpeggioString5"})[8].number == 53 &&
            matrix.convert({"0/1", "1/1", "chord", "C", "strumDown", {}, "shape2"})[6].number == 20,
            "shape-specific restrictions preserve allowed articulations and default shape");
    rejects([&] { matrix.convert({"0/1", "1/1", "chord", "C", "arpeggioString5", {}, "shape2"}); },
            "an articulation excluded only for this shape must be rejected");
    auto invalidMatrix = shapeSpecific;
    invalidMatrix.replace(invalidMatrix.find("shape2: [strumDown]"), 19, "shape2: []");
    rejects([&] { parseHummingbirdProfile(invalidMatrix); }, "empty shape articulation list");
    rejects([&] { parseHummingbirdProfile(shapeSpecific + "chordAllowedShapes: {C: [shape1, shape2]}\n"); },
            "conflicting restriction formats are rejected");

    // Synthetic input keys, not measurements or Hummingbird assignments.
    auto mapped = fixture;
    mapped.replace(mapped.find("singleNoteMappings: {}"), 22, "singleNoteMappings: {C4: 11, Db4: 12}");
    const HummingbirdMidi explicitNotes(parseHummingbirdProfile(mapped));
    const auto mappedCapabilities = explicitNotes.capabilities();
    require(mappedCapabilities.singleNotes == std::set<std::string>{"C4", "Db4"} &&
            mappedCapabilities.singleNoteArticulations == std::set<std::string>{"normal"},
            "only explicitly mapped key labels are supported");
    const auto single = explicitNotes.convert({"0/1", "1/1", "singleNote", "C4", "normal"});
    require(single.size() == 4 && single[0].role == MidiRole::selection && single[0].number == 17 &&
            single[0].offset == std::chrono::milliseconds(-10) &&
            single[2].message == MidiMessage::noteOn && single[2].role == MidiRole::trigger &&
            single[2].number == 11 && single[2].channel == 5 &&
            single[3].message == MidiMessage::noteOff && single[3].number == 11 &&
            single[3].anchor == MidiAnchor::end, "mapped input key is used without an octave inference");
    require(explicitNotes.convert({"0/1", "1/1", "singleNote", "Db4", "normal"})[2].number == 12,
            "mapped accidental uses its explicit input key");
    rejects([&] { explicitNotes.convert({"0/1", "1/1", "singleNote", "C#4", "normal"}); },
            "an unmapped enharmonic spelling is not inferred");
    rejects([&] { explicitNotes.convert({"0/1", "1/1", "singleNote", "D4", "normal"}); },
            "missing key-label mapping");
    rejects([&] { explicitNotes.convert({"0/1", "1/1", "singleNote", "C4", "strumDown"}); },
            "mapped single-note strum");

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
    invalid.replace(invalid.find("singleNoteMappings: {}"), 22, "singleNoteMappings: {C4: 128}");
    rejects([&] { parseHummingbirdProfile(invalid); }, "invalid mapped MIDI key");
    invalid = fixture;
    invalid.replace(invalid.find("singleNoteMappings: {}"), 22, "singleNoteMappings: {invalid: 11}");
    rejects([&] { parseHummingbirdProfile(invalid); }, "invalid mapped key-label notation");
    invalid = fixture;
    invalid.erase(invalid.find("  singleNoteMappings: {}\n"), 25);
    rejects([&] { parseHummingbirdProfile(invalid); }, "missing pitch mapping must not default");
    rejects([&] { parseHummingbirdProfile(fixture + "\n---\n{}\n"); }, "multiple documents");
    rejects([] { parseHummingbirdProfile("schemaVersion: ["); }, "invalid YAML");
}
catch (const std::exception& error)
{
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return 1;
}
