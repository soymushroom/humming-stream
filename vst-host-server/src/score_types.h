#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace humming
{
inline constexpr std::size_t maxPositionFractionDigits = 1234;

struct ScoreNote
{
    std::string beatOffset;
    std::string duration;
    std::string kind;
    std::string notation;
    std::string articulation;
    std::optional<int> velocity;
    std::optional<std::string> shape;
    bool operator==(const ScoreNote&) const = default;
};

struct TempoChange
{
    std::string beatOffset;
    double bpm;
    bool operator==(const TempoChange&) const = default;
};

struct MeasureData
{
    std::string timeSignature;
    std::vector<ScoreNote> notes;
    std::optional<std::vector<TempoChange>> tempoChanges;
};

struct Measure
{
    std::string id;
    std::string orderKey;
    MeasureData data;
    std::string createdAt;
    std::string updatedAt;
    std::optional<std::string> memo;
};

struct ScorePosition
{
    std::string measureId;
    std::string beatOffset;
};

// Populated by the instrument profile; an empty set never implies support.
struct NotationCapabilities
{
    std::map<std::string, std::set<std::string>> chords;
    std::set<std::string> singleNotes;
    std::set<std::string> singleNoteArticulations;
    std::set<std::string> chordShapes;
    std::set<std::string> playKeys;
    std::map<std::string, std::set<std::string>> chordAllowedShapes;
    std::map<std::string, std::map<std::string, std::set<std::string>>> chordAllowedShapeArticulations;
    std::map<std::string, std::string> chordDefaultShapes;
    std::map<std::string, std::set<std::string>> fx;
    std::map<std::string, std::set<std::string>> singleNoteArticulationNotes;
};

enum class ValidationFailure { invalid, unsupportedNotation };
struct ValidationLocation
{
    std::string measureId;
    std::optional<std::size_t> noteIndex;
    std::optional<std::string> beatOffset;
    std::optional<std::size_t> operationIndex;
    std::optional<std::size_t> measureIndex;
};
struct ValidationError
{
    std::string measureId;
    std::optional<std::size_t> noteIndex;
    std::string reason;
    std::optional<std::string> beatOffset;
    std::optional<std::size_t> operationIndex;
    std::optional<std::size_t> measureIndex;
    std::optional<std::int64_t> requiredIntervalSamples;
    std::optional<std::int64_t> actualIntervalSamples;
    std::optional<std::int64_t> sampleRate;
    ValidationFailure failure = ValidationFailure::invalid;
    std::string suggestion;
    std::optional<ValidationLocation> conflictingWith;
};

std::vector<ValidationError> validateMeasure(
    const Measure& measure, const NotationCapabilities& capabilities);
std::string validationSuggestion(const ValidationError& error);
bool validPositionOffset(const std::string& offset, const std::string& timeSignature);
bool validNoteDuration(const std::string& duration);
// Tempo points may also be anchored exactly at a measure's end.
bool validTempoPositionOffset(const std::string& offset, const std::string& timeSignature);
// Both inputs must be valid nonnegative fractions.
int compareOffsets(const std::string& a, const std::string& b);
std::optional<int> singleNotePitch(const std::string& notation);
bool knownArticulation(const std::string& articulation);
bool singleNoteConnectionArticulation(const std::string& articulation);
bool fxArticulation(const std::string& articulation);
std::optional<std::string> legacyConnectedByArticulation(const std::string& connectedBy);
NotationCapabilities documentedHummingbirdCapabilities();
}
