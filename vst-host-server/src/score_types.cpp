#include "score_types.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace humming
{
namespace
{
struct Fraction
{
    bool negative = false;
    std::string numerator;
    std::string denominator;
};

bool decimal(std::string_view input, std::string& output, std::size_t maxDigits)
{
    if (input.empty() || input.size() > maxDigits || !std::all_of(input.begin(), input.end(),
        [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    const auto first = input.find_first_not_of('0');
    output = first == std::string_view::npos ? "0" : std::string(input.substr(first));
    return true;
}

bool fraction(std::string_view input, Fraction& value, std::size_t maxDigits = 128)
{
    const auto slash = input.find('/');
    if (slash == std::string_view::npos || input.find('/', slash + 1) != std::string_view::npos)
        return false;
    auto numerator = input.substr(0, slash);
    if (!numerator.empty() && numerator.front() == '-')
    {
        value.negative = true;
        numerator.remove_prefix(1);
    }
    if (!decimal(numerator, value.numerator, maxDigits) ||
        !decimal(input.substr(slash + 1), value.denominator, maxDigits) || value.denominator == "0")
        return false;
    if (value.numerator == "0")
        value.negative = false;
    return true;
}

// Decimal multiplication keeps comparisons exact without a machine-integer limit.
std::string multiply(const std::string& a, const std::string& b)
{
    std::vector<unsigned> digits(a.size() + b.size(), 0);
    for (std::size_t i = a.size(); i-- > 0;)
        for (std::size_t j = b.size(); j-- > 0;)
            digits[i + j + 1] += static_cast<unsigned>(a[i] - '0') *
                                 static_cast<unsigned>(b[j] - '0');
    for (std::size_t i = digits.size(); i-- > 1;)
    {
        digits[i - 1] += digits[i] / 10;
        digits[i] %= 10;
    }
    std::string result;
    bool leading = true;
    for (const auto digit : digits)
    {
        if (digit != 0 || !leading)
        {
            result.push_back(static_cast<char>('0' + digit));
            leading = false;
        }
    }
    return result.empty() ? "0" : result;
}

bool lessUnsigned(const std::string& a, const std::string& b)
{
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

std::optional<int> pitch(const std::string& input)
{
    if (input.size() < 2 || input.size() > 4)
        return std::nullopt;
    int semitone;
    switch (input[0])
    {
        case 'C': semitone = 0; break;
        case 'D': semitone = 2; break;
        case 'E': semitone = 4; break;
        case 'F': semitone = 5; break;
        case 'G': semitone = 7; break;
        case 'A': semitone = 9; break;
        case 'B': semitone = 11; break;
        default: return std::nullopt;
    }
    std::size_t pos = 1;
    if (input[pos] == '#' || input[pos] == 'b')
    {
        semitone += input[pos] == '#' ? 1 : -1;
        ++pos;
    }
    bool negative = false;
    if (pos < input.size() && input[pos] == '-')
    {
        negative = true;
        ++pos;
    }
    if (pos + 1 != input.size() || input[pos] < '0' || input[pos] > '9')
        return std::nullopt;
    const int octave = (input[pos] - '0') * (negative ? -1 : 1);
    const int value = (octave + 2) * 12 + semitone;
    if (value < 0 || value > 127) return std::nullopt;
    return value;
}
}

std::optional<int> singleNotePitch(const std::string& notation) { return pitch(notation); }

bool knownArticulation(const std::string& articulation)
{
    static const std::set<std::string> supported{
        "normal", "strumDown", "strumUp", "mutedStrumDown", "mutedStrumUp",
        "lowerStringsDown", "lowerStringsUp", "upperStringsDown", "upperStringsUp",
        "arpeggioString1", "arpeggioString2", "arpeggioString3",
        "arpeggioString4", "arpeggioString5", "arpeggioString6",
        "legatoSlide", "hammerOn", "pullOff", "trill"
    };
    return supported.contains(articulation);
}

bool singleNoteConnectionArticulation(const std::string& articulation)
{
    return articulation == "legatoSlide" || articulation == "hammerOn" || articulation == "pullOff" ||
           articulation == "trill";
}

bool fxArticulation(const std::string& articulation)
{
    return articulation == "harmonicsFx" || articulation == "percussionFx" || articulation == "glissFx" ||
           articulation == "noiseFx";
}

std::optional<std::string> legacyConnectedByArticulation(const std::string& connectedBy)
{
    if (connectedBy == "slide") return "legatoSlide";
    if (connectedBy == "hammerOn" || connectedBy == "pullOff") return connectedBy;
    return std::nullopt;
}

NotationCapabilities documentedHummingbirdCapabilities()
{
    return {};
}

bool validPositionOffset(const std::string& value, const std::string& timeSignature)
{
    Fraction offset, signature;
    return fraction(value, offset, maxPositionFractionDigits) && !offset.negative &&
           fraction(timeSignature, signature) && !signature.negative && signature.numerator != "0" &&
           lessUnsigned(multiply(offset.numerator, signature.denominator),
                        multiply(multiply(signature.numerator, "4"), offset.denominator));
}
bool validTempoPositionOffset(const std::string& value, const std::string& timeSignature)
{
    Fraction offset, signature;
    if (!fraction(value, offset, maxPositionFractionDigits) || offset.negative || !fraction(timeSignature, signature) ||
        signature.negative || signature.numerator == "0") return false;
    const auto left = multiply(offset.numerator, signature.denominator);
    const auto right = multiply(multiply(signature.numerator, "4"), offset.denominator);
    return left == right || lessUnsigned(left, right);
}

bool validNoteDuration(const std::string& value)
{
    Fraction duration;
    return fraction(value, duration) && !duration.negative && duration.numerator != "0";
}

int compareOffsets(const std::string& a, const std::string& b)
{
    Fraction left, right;
    if (!fraction(a, left, maxPositionFractionDigits) || left.negative ||
        !fraction(b, right, maxPositionFractionDigits) || right.negative)
        throw std::invalid_argument("invalid beat offset");
    const auto x = multiply(left.numerator, right.denominator);
    const auto y = multiply(right.numerator, left.denominator);
    return x == y ? 0 : (lessUnsigned(x, y) ? -1 : 1);
}

std::string validationSuggestion(const ValidationError& error)
{
    if (error.reason == "overlapping MIDI selection sequences" ||
        error.reason == "overlapping MIDI keys")
    {
        if (error.requiredIntervalSamples && error.actualIntervalSamples && error.sampleRate)
        {
            const auto difference = static_cast<long double>(*error.requiredIntervalSamples) -
                static_cast<long double>(*error.actualIntervalSamples);
            const auto increase = difference <= 0 ? std::int64_t{0} :
                difference >= static_cast<long double>(std::numeric_limits<std::int64_t>::max())
                    ? std::numeric_limits<std::int64_t>::max()
                    : static_cast<std::int64_t>(difference);
            return "Move one of the notes to increase the interval by at least " +
                std::to_string(increase) + " samples at " + std::to_string(*error.sampleRate) +
                " Hz (actual " + std::to_string(*error.actualIntervalSamples) +
                ", required " + std::to_string(*error.requiredIntervalSamples) + ").";
        }
        return "Move one of the notes so the conflicting MIDI keys no longer overlap.";
    }
    if (error.reason == "connection requires an adjacent overlapping single note")
        return "Change this note to normal articulation, or make the preceding event an overlapping single note.";
    if (error.reason.find("unsupported") != std::string::npos)
        return "Choose a notation and articulation supported by getNotationCapabilities().";
    if (error.reason == "invalid beat offset" || error.reason == "beat offset outside measure")
        return "Move the note to a valid beat offset within the measure.";
    if (error.reason == "invalid duration")
        return "Give the note a positive fractional duration.";
    if (error.reason == "invalid velocity")
        return "Set velocity to an integer from 1 through 127, or omit it.";
    if (error.reason == "invalid time signature")
        return "Use a time signature with positive integer numerator and denominator.";
    if (error.reason == "tempo point outside measure")
        return "Move the tempo change to a beat offset within the measure.";
    return "Correct the affected event so it is valid for the active Hummingbird profile.";
}

std::vector<ValidationError> validateMeasure(
    const Measure& measure, const NotationCapabilities& capabilities)
{
    std::vector<ValidationError> errors;
    Fraction signature;
    if (!fraction(measure.data.timeSignature, signature) || signature.negative ||
        signature.numerator == "0")
    {
        errors.push_back({measure.id, std::nullopt, "invalid time signature"});
        return errors;
    }

    for (std::size_t i = 0; i < measure.data.notes.size(); ++i)
    {
        const auto& note = measure.data.notes[i];
        const auto fail = [&](const char* reason, ValidationFailure failure = ValidationFailure::invalid) {
            ValidationError error{measure.id, i, reason};
            error.failure = failure;
            errors.push_back(std::move(error));
        };
        if (note.velocity && (*note.velocity < 1 || *note.velocity > 127))
            fail("invalid velocity");
        Fraction offset;
        if (!fraction(note.beatOffset, offset) || offset.negative)
            fail("invalid beat offset");
        else if (!validPositionOffset(note.beatOffset, measure.data.timeSignature))
            fail("beat offset outside measure");

        if (!validNoteDuration(note.duration))
            fail("invalid duration");

        if (note.kind == "chord")
        {
            const auto chord = capabilities.chords.find(note.notation);
            if (!knownArticulation(note.articulation) || chord == capabilities.chords.end() || !chord->second.contains(note.articulation))
                fail("unsupported chord or articulation", ValidationFailure::unsupportedNotation);
            if (note.shape && !capabilities.chordShapes.contains(*note.shape))
                fail("unsupported chord shape", ValidationFailure::unsupportedNotation);
            if (note.shape && !capabilities.chordAllowedShapes.empty())
            {
                const auto allowed = capabilities.chordAllowedShapes.find(note.notation);
                if (allowed == capabilities.chordAllowedShapes.end() || !allowed->second.contains(*note.shape))
                    fail("unsupported chord and shape combination", ValidationFailure::unsupportedNotation);
            }
            if (!capabilities.chordAllowedShapeArticulations.empty())
            {
                const auto matrix = capabilities.chordAllowedShapeArticulations.find(note.notation);
                const auto defaultShape = capabilities.chordDefaultShapes.find(note.notation);
                const auto selectedShape = note.shape ? *note.shape :
                    (defaultShape == capabilities.chordDefaultShapes.end() ? "" : defaultShape->second);
                if (matrix == capabilities.chordAllowedShapeArticulations.end() ||
                    !matrix->second.contains(selectedShape) ||
                    !matrix->second.at(selectedShape).contains(note.articulation))
                    fail("unsupported chord, shape and articulation combination", ValidationFailure::unsupportedNotation);
            }
        }
        else if (note.kind == "singleNote")
        {
            if (note.shape) fail("shape is only valid for chords");
            const auto articulationNotes =
                capabilities.singleNoteArticulationNotes.find(note.articulation);
            const auto& allowedNotes = articulationNotes == capabilities.singleNoteArticulationNotes.end() ?
                capabilities.singleNotes : articulationNotes->second;
            if (!singleNotePitch(note.notation) || !allowedNotes.contains(note.notation) ||
                !capabilities.singleNoteArticulations.contains(note.articulation) ||
                (note.articulation != "normal" &&
                 !singleNoteConnectionArticulation(note.articulation) &&
                 articulationNotes == capabilities.singleNoteArticulationNotes.end()))
                fail("unsupported single note or articulation", ValidationFailure::unsupportedNotation);
        }
        else if (note.kind == "playKey")
        {
            if (note.shape || !note.articulation.empty()) fail("invalid Play Key fields");
            if (!capabilities.playKeys.contains(note.notation))
                fail("unsupported Play Key", ValidationFailure::unsupportedNotation);
        }
        else if (note.kind == "fx")
        {
            if (note.shape) fail("shape is only valid for chords");
            if (note.notation.empty() || !std::all_of(note.notation.begin(), note.notation.end(),
                [](char c) { return c >= '0' && c <= '9'; }))
                fail("FX notation must be a numeric string", ValidationFailure::unsupportedNotation);
            const auto mapped = capabilities.fx.find(note.articulation);
            if (mapped == capabilities.fx.end() || !mapped->second.contains(note.notation))
                fail("unsupported FX input or articulation", ValidationFailure::unsupportedNotation);
        }
        else
            fail("unsupported note kind");
    }
    return errors;
}
}
