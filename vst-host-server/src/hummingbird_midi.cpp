#include "hummingbird_midi.h"

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace humming
{
namespace
{
bool midiByte(int value) { return value >= 0 && value <= 127; }

void check(bool condition, const char* message)
{
    if (!condition) throw std::invalid_argument(message);
}
}

HummingbirdMidi::HummingbirdMidi(HummingbirdProfile profile) : profile_(std::move(profile))
{
    check(profile_.channel >= 1 && profile_.channel <= 16, "invalid MIDI channel");
    check(profile_.velocity >= 1 && profile_.velocity <= 127, "invalid velocity");
    check(midiByte(profile_.singleInstrumentKey) &&
          ((profile_.singleMinPitch == -1 && profile_.singleMaxPitch == -1) ||
           (midiByte(profile_.singleMinPitch) && midiByte(profile_.singleMaxPitch) &&
            profile_.singleMinPitch <= profile_.singleMaxPitch)),
          "invalid single-note configuration");
    check(profile_.singleNoteMappings.empty() ||
          (profile_.singleMinPitch == -1 && profile_.singleMaxPitch == -1),
          "cannot combine explicit pitch mappings with a synthetic range");
    for (const auto& [notation, key] : profile_.singleNoteMappings)
        check(singleNotePitch(notation).has_value() && midiByte(key), "invalid single-note mapping");
    check(midiByte(profile_.autoSustainOff), "missing or invalid Auto Sustain off value");
    check(profile_.stageGap.count() > 0 &&
          profile_.stageGap.count() <= std::numeric_limits<std::chrono::microseconds::rep>::max() / 2,
          "invalid stage gap");
    if (profile_.chordStageGap.count() == 0) profile_.chordStageGap = profile_.stageGap;
    check(profile_.chordStageGap.count() > 0 &&
          profile_.chordStageGap.count() <= std::numeric_limits<std::chrono::microseconds::rep>::max() / 2,
          "invalid chord stage gap");
    for (const auto& [name, action] : profile_.chordActions)
    {
        check(!name.empty() && name != "singleNote", "invalid chord action id");
        check(action.method == SelectionMethod::instrumentSelectKey ||
              action.method == SelectionMethod::chordRecognition, "invalid selection method");
        check(!action.selectionNotes.empty() &&
              (action.method != SelectionMethod::instrumentSelectKey || action.selectionNotes.size() == 1),
              "invalid chord selection");
        std::set<int> unique;
        for (const auto key : action.selectionNotes)
            check(midiByte(key) && unique.insert(key).second, "invalid or duplicate selection note");
        check(midiByte(action.shapeKey) && (!action.normalKey || midiByte(*action.normalKey)),
              "invalid chord key");
    }
    for (const auto& [symbol, id] : profile_.chordMappings)
        check(!symbol.empty() && profile_.chordActions.contains(id), "undefined chord action");
    for (const auto& [name, key] : profile_.strumKeys)
        check(name != "normal" && knownArticulation(name) && midiByte(key), "invalid strum key");
    for (const auto& name : profile_.singleNoteArticulations)
        check((name == "legatoSlide" || name == "hammerOn" || name == "pullOff" || name == "trill") &&
              !profile_.strumKeys.contains(name), "invalid single-note articulation");
    for (const auto& [name, key] : profile_.singleNoteArticulationSelectionKeys)
        check(profile_.singleNoteArticulations.contains(name) && midiByte(key),
              "invalid single-note articulation selection key");
    for (const auto& [name, key] : profile_.chordShapeKeys)
        check(!name.empty() && midiByte(key), "invalid shape key");
    for (const auto& [name, key] : profile_.playKeyMappings)
        check(!name.empty() && midiByte(key), "invalid Play Key mapping");
    static const std::set<std::string> fxArticulations{
        "harmonicsFx", "percussionFx", "glissFx", "noiseFx"
    };
    for (const auto& [articulation, action] : profile_.fxMappings)
    {
        check(fxArticulations.contains(articulation), "invalid FX articulation");
        check(midiByte(action.selectionKey), "invalid FX selection key");
        for (const auto& [notation, key] : action.noteMappings)
        {
            check(!notation.empty() && std::all_of(notation.begin(), notation.end(),
                      [](char c) { return c >= '0' && c <= '9'; }) && midiByte(key),
                  "invalid FX input mapping");
        }
    }
    for (const auto& [articulation, action] : profile_.singleNoteArticulationMappings)
    {
        check(articulation == "naturalHarmonics" && midiByte(action.selectionKey) &&
              !action.noteMappings.empty(), "invalid single-note articulation mapping");
        for (const auto& [notation, key] : action.noteMappings)
            check(singleNotePitch(notation).has_value() && midiByte(key),
                  "invalid single-note articulation input mapping");
    }
    if (!profile_.chordAllowedShapeArticulations.empty())
    {
        check(profile_.chordAllowedShapes.empty() && profile_.chordAllowedArticulations.empty(),
              "cannot combine chord restriction formats");
        check(profile_.chordAllowedShapeArticulations.size() == profile_.chordMappings.size(),
              "missing chord shape articulation restrictions");
        for (const auto& [symbol, shapes] : profile_.chordAllowedShapeArticulations)
        {
            check(profile_.chordMappings.contains(symbol) && !shapes.empty(),
                  "invalid chord shape articulation restrictions");
            auto& allowedShapes = profile_.chordAllowedShapes[symbol];
            auto& allowedArticulations = profile_.chordAllowedArticulations[symbol];
            for (const auto& [shape, names] : shapes)
            {
                check(!names.empty(), "empty chord shape articulations");
                allowedShapes.insert(shape);
                allowedArticulations.insert(names.begin(), names.end());
            }
        }
    }
    check(profile_.chordAllowedShapes.empty() == profile_.chordAllowedArticulations.empty(),
          "chord shape and articulation restrictions must be supplied together");
    if (!profile_.chordAllowedShapes.empty())
    {
        check(profile_.chordAllowedShapes.size() == profile_.chordMappings.size(),
              "missing chord shape restrictions");
        for (const auto& [symbol, shapes] : profile_.chordAllowedShapes)
        {
            const auto mapping = profile_.chordMappings.find(symbol);
            check(mapping != profile_.chordMappings.end() && !shapes.empty(), "invalid chord shape restrictions");
            bool includesDefault = false;
            for (const auto& shape : shapes)
            {
                const auto key = profile_.chordShapeKeys.find(shape);
                check(key != profile_.chordShapeKeys.end(), "undefined allowed chord shape");
                includesDefault |= key->second == profile_.chordActions.at(mapping->second).shapeKey;
            }
            check(includesDefault, "default chord shape is not allowed");
        }
    }
    if (!profile_.chordAllowedArticulations.empty())
    {
        check(profile_.chordAllowedArticulations.size() == profile_.chordMappings.size(),
              "missing chord articulation restrictions");
        for (const auto& [symbol, names] : profile_.chordAllowedArticulations)
        {
            const auto mapping = profile_.chordMappings.find(symbol);
            check(mapping != profile_.chordMappings.end() && !names.empty(), "invalid chord articulation restrictions");
            for (const auto& name : names)
                check(name == "normal" ? profile_.chordActions.at(mapping->second).normalKey.has_value() :
                      profile_.strumKeys.contains(name), "undefined allowed chord articulation");
        }
    }
    capabilities_ = buildCapabilities();
}

NotationCapabilities HummingbirdMidi::capabilities() const { return capabilities_; }

NotationCapabilities HummingbirdMidi::buildCapabilities() const
{
    NotationCapabilities result;
    result.chordAllowedShapes = profile_.chordAllowedShapes;
    result.chordAllowedShapeArticulations = profile_.chordAllowedShapeArticulations;
    if (!result.chordAllowedShapeArticulations.empty())
        for (const auto& [symbol, id] : profile_.chordMappings)
        {
            const auto key = profile_.chordActions.at(id).shapeKey;
            for (const auto& [shape, names] : result.chordAllowedShapeArticulations.at(symbol))
                if (profile_.chordShapeKeys.at(shape) == key)
                {
                    check(!result.chordDefaultShapes.contains(symbol), "ambiguous default chord shape");
                    result.chordDefaultShapes.emplace(symbol, shape);
                }
            check(result.chordDefaultShapes.contains(symbol), "missing default chord shape");
        }
    if (result.chordAllowedShapes.empty())
        for (const auto& [name, key] : profile_.chordShapeKeys)
            result.chordShapes.insert(name);
    else
        for (const auto& [symbol, shapes] : result.chordAllowedShapes)
            result.chordShapes.insert(shapes.begin(), shapes.end());
    for (const auto& [name, key] : profile_.playKeyMappings)
        result.playKeys.insert(name);
    for (const auto& [articulation, action] : profile_.fxMappings)
        for (const auto& [notation, key] : action.noteMappings)
            result.fx[articulation].insert(notation);
    result.singleNoteArticulations.insert("normal");
    result.singleNoteArticulations.insert(profile_.singleNoteArticulations.begin(),
                                          profile_.singleNoteArticulations.end());
    for (const auto& [notation, key] : profile_.singleNoteMappings)
        result.singleNotes.insert(notation);
    for (const char letter : std::string("ABCDEFG"))
        for (const auto* accidental : {"", "#", "b"})
            for (int octave = -3; octave <= 8; ++octave)
            {
                const auto name = std::string(1, letter) + accidental + std::to_string(octave);
                const auto pitch = singleNotePitch(name);
                if (pitch && *pitch >= profile_.singleMinPitch && *pitch <= profile_.singleMaxPitch)
                {
                    result.singleNotes.insert(name);
                    if (octave == 0)
                        result.singleNotes.insert(std::string(1, letter) + accidental + "-0");
                }
            }
    for (const auto& [articulation, action] : profile_.singleNoteArticulationMappings)
    {
        auto& notations = result.singleNoteArticulationNotes[articulation];
        result.singleNoteArticulations.insert(articulation);
        for (const auto& [notation, key] : action.noteMappings)
            notations.insert(notation);
    }
    for (const auto& [symbol, id] : profile_.chordMappings)
    {
        auto& articulations = result.chords[symbol];
        if (!profile_.chordAllowedArticulations.empty())
        {
            articulations = profile_.chordAllowedArticulations.at(symbol);
            continue;
        }
        if (profile_.chordActions.at(id).normalKey) articulations.insert("normal");
        for (const auto& [name, key] : profile_.strumKeys)
            articulations.insert(name);
    }
    return result;
}

std::vector<MidiAction> HummingbirdMidi::initialization() const
{
    return {
        {MidiMessage::controlChange, MidiRole::initialization, profile_.channel, 24, 0,
         MidiAnchor::onset, {}},
        {MidiMessage::controlChange, MidiRole::initialization, profile_.channel, 54,
         profile_.autoSustainOff, MidiAnchor::onset, {}}
    };
}

std::vector<MidiAction> HummingbirdMidi::convert(const ScoreNote& note) const
{
    // Measure bounds and beat placement belong to the caller.
    compareOffsets(note.beatOffset, "0/1");
    auto candidate = note;
    candidate.beatOffset = "0/1";
    const Measure measure{"", "", {"1/4", {candidate}}};
    const auto errors = validateMeasure(measure, capabilities_);
    if (!errors.empty()) throw std::invalid_argument(errors.front().reason);

    std::vector<MidiAction> out;
    const auto emit = [&](MidiMessage message, MidiRole role, int key, MidiAnchor anchor,
                          std::chrono::microseconds offset)
    {
        const auto velocity = message != MidiMessage::noteOn ? 0 :
            (role == MidiRole::trigger && note.velocity ? *note.velocity : profile_.velocity);
        out.push_back({message, role, profile_.channel, key,
                       velocity, anchor, offset});
    };
    const auto gap = note.kind == "singleNote" || note.kind == "fx" ?
        profile_.stageGap : profile_.chordStageGap;
    int trigger;
    if (note.kind == "playKey")
    {
        trigger = profile_.playKeyMappings.at(note.notation);
    }
    else if (note.kind == "fx")
    {
        const auto& action = profile_.fxMappings.at(note.articulation);
        emit(MidiMessage::noteOn, MidiRole::selection, action.selectionKey, MidiAnchor::onset, -gap);
        emit(MidiMessage::noteOff, MidiRole::selection, action.selectionKey, MidiAnchor::onset, {});
        trigger = action.noteMappings.at(note.notation);
    }
    else if (note.kind == "singleNote")
    {
        const auto articulation = profile_.singleNoteArticulationMappings.find(note.articulation);
        const auto selection = profile_.singleNoteArticulationSelectionKeys.find(note.articulation);
        const auto key = articulation != profile_.singleNoteArticulationMappings.end() ?
            articulation->second.selectionKey :
            (selection != profile_.singleNoteArticulationSelectionKeys.end() ?
                 selection->second : profile_.singleInstrumentKey);
        emit(MidiMessage::noteOn, MidiRole::selection, key, MidiAnchor::onset, -gap);
        emit(MidiMessage::noteOff, MidiRole::selection, key, MidiAnchor::onset, {});
        if (articulation != profile_.singleNoteArticulationMappings.end())
            trigger = articulation->second.noteMappings.at(note.notation);
        else
            trigger = profile_.singleNoteMappings.empty() ? *singleNotePitch(note.notation) :
                      profile_.singleNoteMappings.at(note.notation);
    }
    else
    {
        const auto& action = profile_.chordActions.at(profile_.chordMappings.at(note.notation));
        for (const auto key : action.selectionNotes)
            emit(MidiMessage::noteOn, MidiRole::selection, key, MidiAnchor::onset, -2 * gap);
        for (const auto key : action.selectionNotes)
            emit(MidiMessage::noteOff, MidiRole::selection, key, MidiAnchor::onset, -gap);
        const auto shapeKey = note.shape ? profile_.chordShapeKeys.at(*note.shape) : action.shapeKey;
        emit(MidiMessage::noteOn, MidiRole::shape, shapeKey, MidiAnchor::onset, -gap);
        emit(MidiMessage::noteOff, MidiRole::shape, shapeKey, MidiAnchor::onset, {});
        trigger = note.articulation == "normal" ? *action.normalKey : profile_.strumKeys.at(note.articulation);
    }
    emit(MidiMessage::noteOn, MidiRole::trigger, trigger, MidiAnchor::onset, {});
    emit(MidiMessage::noteOff, MidiRole::trigger, trigger, MidiAnchor::end, {});
    return out;
}
}
