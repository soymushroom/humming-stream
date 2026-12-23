#pragma once

#include "score_types.h"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace humming
{
enum class SelectionMethod { unspecified, instrumentSelectKey, chordRecognition };

struct ChordAction
{
    SelectionMethod method = SelectionMethod::unspecified;
    std::vector<int> selectionNotes;
    int shapeKey = -1;
    std::optional<int> normalKey;
};

struct FxAction
{
    int selectionKey = -1;
    std::map<std::string, int> noteMappings;
};

struct SingleNoteArticulationAction
{
    int selectionKey = -1;
    std::map<std::string, int> noteMappings;
};

// Values are supplied explicitly; this type does not imply hardware verification.
struct HummingbirdProfile
{
    int channel = -1;
    int velocity = -1;
    int singleInstrumentKey = -1;
    // Synthetic range fixtures only; YAML profiles use explicit mappings.
    int singleMinPitch = -1;
    int singleMaxPitch = -1;
    int autoSustainOff = -1;
    std::chrono::microseconds stageGap{};
    std::map<std::string, std::string> chordMappings;
    std::map<std::string, ChordAction> chordActions;
    std::map<std::string, int> strumKeys;
    std::map<std::string, int> singleNoteMappings;
    std::set<std::string> singleNoteArticulations;
    std::map<std::string, int> singleNoteArticulationSelectionKeys;
    // Zero uses stageGap for profiles constructed in code.
    std::chrono::microseconds chordStageGap{};
    std::map<std::string, int> chordShapeKeys;
    std::map<std::string, int> playKeyMappings;
    std::map<std::string, std::set<std::string>> chordAllowedShapes;
    std::map<std::string, std::set<std::string>> chordAllowedArticulations;
    std::map<std::string, std::map<std::string, std::set<std::string>>> chordAllowedShapeArticulations;
    std::map<std::string, FxAction> fxMappings;
    std::map<std::string, SingleNoteArticulationAction> singleNoteArticulationMappings;
};

enum class MidiMessage { noteOn, noteOff, controlChange };
enum class MidiRole { selection, shape, trigger, initialization };
enum class MidiAnchor { onset, end };

struct MidiAction
{
    MidiMessage message;
    MidiRole role;
    int channel;
    int number;
    int value;
    MidiAnchor anchor;
    std::chrono::microseconds offset;
};

class HummingbirdMidi
{
public:
    explicit HummingbirdMidi(HummingbirdProfile profile);
    NotationCapabilities capabilities() const;
    std::vector<MidiAction> initialization() const;
    // Onset is the score onset; end is onset plus score duration in musical time.
    // Pre-onset actions have negative offsets. The scheduler must preserve vector
    // order for equal timestamps and provide pre-roll instead of clamping them.
    std::vector<MidiAction> convert(const ScoreNote& note) const;

private:
    HummingbirdProfile profile_;
    NotationCapabilities capabilities_;
    NotationCapabilities buildCapabilities() const;
};
}
