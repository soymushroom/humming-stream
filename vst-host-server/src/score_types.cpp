#include "score_types.h"

#include <algorithm>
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

bool decimal(std::string_view input, std::string& output)
{
    constexpr std::size_t maxDigits = 128;
    if (input.empty() || input.size() > maxDigits || !std::all_of(input.begin(), input.end(),
        [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    const auto first = input.find_first_not_of('0');
    output = first == std::string_view::npos ? "0" : std::string(input.substr(first));
    return true;
}

bool fraction(std::string_view input, Fraction& value)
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
    if (!decimal(numerator, value.numerator) ||
        !decimal(input.substr(slash + 1), value.denominator) || value.denominator == "0")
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
        "lowerStringsDown", "lowerStringsUp", "upperStringsDown", "upperStringsUp"
    };
    return supported.contains(articulation);
}

NotationCapabilities documentedHummingbirdCapabilities()
{
    NotationCapabilities result;
    result.singleNoteArticulations.insert("normal");
    for (char letter : std::string("ABCDEFG"))
        for (const auto* accidental : {"", "#", "b"})
            for (int octave = -2; octave <= 8; ++octave)
            {
                const auto name = std::string(1, letter) + accidental + std::to_string(octave);
                const auto p = singleNotePitch(name);
                // Manual p.16: Normal Key E3–C7; E1 = MIDI 40.
                if (p && *p >= 64 && *p <= 108) result.singleNotes.insert(name);
            }
    return result;
}

bool validPositionOffset(const std::string& value, const std::string& timeSignature)
{
    Fraction offset, signature;
    return fraction(value, offset) && !offset.negative &&
           fraction(timeSignature, signature) && !signature.negative && signature.numerator != "0" &&
           lessUnsigned(multiply(offset.numerator, signature.denominator),
                        multiply(multiply(signature.numerator, "4"), offset.denominator));
}
bool validTempoPositionOffset(const std::string& value, const std::string& timeSignature)
{
    Fraction offset, signature;
    if (!fraction(value, offset) || offset.negative || !fraction(timeSignature, signature) ||
        signature.negative || signature.numerator == "0") return false;
    const auto left = multiply(offset.numerator, signature.denominator);
    const auto right = multiply(multiply(signature.numerator, "4"), offset.denominator);
    return left == right || lessUnsigned(left, right);
}

int compareOffsets(const std::string& a, const std::string& b)
{
    Fraction left, right;
    if (!fraction(a, left) || left.negative || !fraction(b, right) || right.negative)
        throw std::invalid_argument("invalid beat offset");
    const auto x = multiply(left.numerator, right.denominator);
    const auto y = multiply(right.numerator, left.denominator);
    return x == y ? 0 : (lessUnsigned(x, y) ? -1 : 1);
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
        const auto fail = [&](const char* reason) { errors.push_back({measure.id, i, reason}); };
        Fraction offset;
        if (!fraction(note.beatOffset, offset) || offset.negative)
            fail("invalid beat offset");
        else if (!validPositionOffset(note.beatOffset, measure.data.timeSignature))
            fail("beat offset outside measure");

        Fraction duration;
        if (!fraction(note.duration, duration) || duration.negative || duration.numerator == "0")
            fail("invalid duration");

        if (note.kind == "chord")
        {
            const auto chord = capabilities.chords.find(note.notation);
            if (!knownArticulation(note.articulation) || chord == capabilities.chords.end() || !chord->second.contains(note.articulation))
                fail("unsupported chord or articulation");
        }
        else if (note.kind == "singleNote")
        {
            if (!singleNotePitch(note.notation) || !capabilities.singleNotes.contains(note.notation) ||
                !capabilities.singleNoteArticulations.contains(note.articulation) ||
                note.articulation != "normal")
                fail("unsupported single note or articulation");
        }
        else
            fail("unsupported note kind");
    }
    return errors;
}
}
