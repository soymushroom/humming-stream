#include "hummingbird_profile.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

namespace humming
{
namespace
{
void keys(const YAML::Node& node, std::initializer_list<std::string_view> allowed)
{
    if (!node.IsMap()) throw std::invalid_argument("profile field must be a mapping");
    std::set<std::string> seen;
    for (const auto& entry : node)
    {
        const auto key = entry.first.as<std::string>();
        if (!seen.insert(key).second) throw std::invalid_argument("duplicate profile key: " + key);
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
            throw std::invalid_argument("unknown profile key: " + key);
    }
}

void uniqueKeys(const YAML::Node& node)
{
    if (!node.IsMap()) throw std::invalid_argument("profile field must be a mapping");
    std::set<std::string> seen;
    for (const auto& entry : node)
        if (!seen.insert(entry.first.as<std::string>()).second)
            throw std::invalid_argument("duplicate profile key");
}

void expect(const YAML::Node& node, const char* value)
{
    if (node.as<std::string>() != value) throw std::invalid_argument("unsupported profile value");
}

HummingbirdProfile parse(const YAML::Node& root)
{
    keys(root, {"schemaVersion", "instrumentId", "midi", "notationMappings",
                "logicalActions", "articulations", "chordAllowedShapes", "chordAllowedArticulations",
                "chordAllowedShapeArticulations", "fxMappings"});
    if (root["schemaVersion"].as<int>() != 2)
        throw std::invalid_argument("unsupported profile version; version 1 pitch ranges must not be migrated automatically");
    expect(root["instrumentId"], "hummingbird");

    const auto midi = root["midi"];
    keys(midi, {"channel", "velocity", "stageGapMs", "chordStageGapMs", "singleNoteMappings", "playKeyMappings",
                "chordShapeKeys", "strumKeys", "controllers", "controllerValues"});
    HummingbirdProfile result;
    result.channel = midi["channel"].as<int>();
    result.velocity = midi["velocity"].as<int>();
    const auto gap = midi["stageGapMs"].as<long long>();
    if (gap <= 0 || gap > std::numeric_limits<long long>::max() / 2000)
        throw std::invalid_argument("invalid stage gap");
    result.stageGap = std::chrono::microseconds(gap * 1000);
    const auto chordGap = midi["chordStageGapMs"]
        ? midi["chordStageGapMs"].as<long long>() : gap;
    if (chordGap <= 0 || chordGap > std::numeric_limits<long long>::max() / 2000)
        throw std::invalid_argument("invalid chord stage gap");
    result.chordStageGap = std::chrono::microseconds(chordGap * 1000);
    const auto pitches = midi["singleNoteMappings"];
    uniqueKeys(pitches);
    for (const auto& entry : pitches)
        result.singleNoteMappings.emplace(entry.first.as<std::string>(), entry.second.as<int>());
    if (midi["playKeyMappings"])
    {
        uniqueKeys(midi["playKeyMappings"]);
        for (const auto& entry : midi["playKeyMappings"])
            result.playKeyMappings.emplace(entry.first.as<std::string>(), entry.second.as<int>());
    }
    keys(midi["controllers"], {"autoSustain"});
    if (midi["controllers"]["autoSustain"].as<int>() != 54)
        throw std::invalid_argument("unsupported Auto Sustain controller");
    keys(midi["controllerValues"], {"autoSustainOff"});
    result.autoSustainOff = midi["controllerValues"]["autoSustainOff"].as<int>();
    if (result.autoSustainOff < 64 || result.autoSustainOff > 127)
        throw std::invalid_argument("Auto Sustain off must be 64..127");
    uniqueKeys(midi["chordShapeKeys"]);
    for (const auto& entry : midi["chordShapeKeys"])
        result.chordShapeKeys.emplace(entry.first.as<std::string>(), entry.second.as<int>());
    uniqueKeys(midi["strumKeys"]);

    const auto mappings = root["notationMappings"];
    keys(mappings, {"chords"});
    uniqueKeys(mappings["chords"]);
    for (const auto& item : mappings["chords"])
        result.chordMappings.emplace(item.first.as<std::string>(), item.second.as<std::string>());

    const auto actions = root["logicalActions"];
    uniqueKeys(actions);
    const auto single = actions["singleNote"];
    keys(single, {"instrumentSelection"});
    const auto select = single["instrumentSelection"];
    keys(select, {"method", "midiNote"});
    expect(select["method"], "instrumentSelectKey");
    result.singleInstrumentKey = select["midiNote"].as<int>();
    for (const auto& item : actions)
    {
        const auto id = item.first.as<std::string>();
        if (id == "singleNote") continue;
        const auto action = item.second;
        keys(action, {"chordSelection", "shapeSelection", "normalKey"});
        const auto chord = action["chordSelection"];
        keys(chord, {"method", "midiNotes"});
        const auto method = chord["method"].as<std::string>();
        ChordAction parsed;
        if (method == "instrumentSelectKey") parsed.method = SelectionMethod::instrumentSelectKey;
        else if (method == "chordRecognition") parsed.method = SelectionMethod::chordRecognition;
        else throw std::invalid_argument("unsupported chord selection method");
        if (!chord["midiNotes"].IsSequence()) throw std::invalid_argument("midiNotes must be a sequence");
        for (const auto& note : chord["midiNotes"]) parsed.selectionNotes.push_back(note.as<int>());
        const auto shape = action["shapeSelection"];
        keys(shape, {"method", "midiNote"});
        expect(shape["method"], "keySwitch");
        parsed.shapeKey = shape["midiNote"].as<int>();
        if (action["normalKey"]) parsed.normalKey = action["normalKey"].as<int>();
        result.chordActions.emplace(id, std::move(parsed));
    }

    const auto articulations = root["articulations"];
    uniqueKeys(articulations);
    keys(articulations["normal"], {"trigger"});
    expect(articulations["normal"]["trigger"], "normalKey");
    const std::set<std::string> singleNoteConnections{"legatoSlide", "hammerOn", "pullOff", "trill"};
    for (const auto& item : articulations)
    {
        const auto name = item.first.as<std::string>();
        if (name == "normal") continue;
        if (singleNoteConnections.contains(name))
        {
            keys(item.second, {"trigger", "selectionKey"});
            expect(item.second["trigger"], "normalKey");
            result.singleNoteArticulations.insert(name);
            result.singleNoteArticulationSelectionKeys.emplace(
                name, item.second["selectionKey"].as<int>());
            continue;
        }
        if (name == "naturalHarmonics")
        {
            keys(item.second, {"selectionKey", "noteMappings"});
            auto& action = result.singleNoteArticulationMappings[name];
            action.selectionKey = item.second["selectionKey"].as<int>();
            uniqueKeys(item.second["noteMappings"]);
            for (const auto& note : item.second["noteMappings"])
                action.noteMappings.emplace(note.first.as<std::string>(), note.second.as<int>());
            continue;
        }
        keys(item.second, {"triggerKey"});
        const auto key = item.second["triggerKey"].as<std::string>();
        if (!midi["strumKeys"][key]) throw std::invalid_argument("undefined strum key: " + key);
        result.strumKeys.emplace(name, midi["strumKeys"][key].as<int>());
    }
    const auto fxMappings = root["fxMappings"];
    if (fxMappings.IsDefined())
    {
        uniqueKeys(fxMappings);
        static const std::set<std::string> fxArticulations{
            "harmonicsFx", "percussionFx", "glissFx", "noiseFx"
        };
        for (const auto& articulation : fxMappings)
        {
            const auto name = articulation.first.as<std::string>();
            if (!fxArticulations.contains(name))
                throw std::invalid_argument("unknown FX articulation: " + name);
            keys(articulation.second, {"selectionKey", "noteMappings"});
            auto& action = result.fxMappings[name];
            action.selectionKey = articulation.second["selectionKey"].as<int>();
            uniqueKeys(articulation.second["noteMappings"]);
            for (const auto& input : articulation.second["noteMappings"])
                action.noteMappings.emplace(input.first.as<std::string>(), input.second.as<int>());
        }
    }
    for (const auto& mapping : {midi["strumKeys"], midi["chordShapeKeys"]})
        for (const auto& entry : mapping)
        {
            const auto value = entry.second.as<int>();
            if (value < 0 || value > 127) throw std::invalid_argument("invalid MIDI key");
        }
    if (root["chordAllowedShapes"])
    {
        const auto restrictions = root["chordAllowedShapes"];
        uniqueKeys(restrictions);
        if (restrictions.size() == 0) throw std::invalid_argument("empty chord shape restrictions");
        for (const auto& item : restrictions)
        {
            if (!item.second.IsSequence()) throw std::invalid_argument("allowed shapes must be a sequence");
            auto& shapes = result.chordAllowedShapes[item.first.as<std::string>()];
            for (const auto& shape : item.second)
                if (!shapes.insert(shape.as<std::string>()).second)
                    throw std::invalid_argument("duplicate allowed chord shape");
        }
    }
    if (root["chordAllowedArticulations"])
    {
        const auto restrictions = root["chordAllowedArticulations"];
        uniqueKeys(restrictions);
        if (restrictions.size() == 0) throw std::invalid_argument("empty chord articulation restrictions");
        for (const auto& item : restrictions)
        {
            if (!item.second.IsSequence()) throw std::invalid_argument("allowed articulations must be a sequence");
            auto& names = result.chordAllowedArticulations[item.first.as<std::string>()];
            for (const auto& name : item.second)
                if (!names.insert(name.as<std::string>()).second)
                    throw std::invalid_argument("duplicate allowed chord articulation");
        }
    }
    if (root["chordAllowedShapeArticulations"])
    {
        const auto restrictions = root["chordAllowedShapeArticulations"];
        uniqueKeys(restrictions);
        if (restrictions.size() == 0) throw std::invalid_argument("empty chord shape articulation restrictions");
        for (const auto& chord : restrictions)
        {
            uniqueKeys(chord.second);
            auto& shapes = result.chordAllowedShapeArticulations[chord.first.as<std::string>()];
            for (const auto& shape : chord.second)
            {
                if (!shape.second.IsSequence()) throw std::invalid_argument("allowed articulations must be a sequence");
                auto& names = shapes[shape.first.as<std::string>()];
                for (const auto& name : shape.second)
                    if (!names.insert(name.as<std::string>()).second)
                        throw std::invalid_argument("duplicate allowed chord shape articulation");
            }
        }
    }
    HummingbirdMidi validated(result);
    return result;
}
}

HummingbirdProfile parseHummingbirdProfile(std::string_view yaml)
{
    try
    {
        const auto documents = YAML::LoadAll(std::string(yaml));
        if (documents.size() != 1) throw std::invalid_argument("expected one profile document");
        return parse(documents.front());
    }
    catch (const YAML::Exception& e) { throw std::invalid_argument(e.what()); }
}

HummingbirdProfile loadHummingbirdProfile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::invalid_argument("cannot open Hummingbird profile");
    std::ostringstream content;
    content << input.rdbuf();
    if (input.bad()) throw std::invalid_argument("cannot read Hummingbird profile");
    return parseHummingbirdProfile(content.str());
}
}
