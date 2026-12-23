#include "score_types.h"

#include <cstdlib>
#include <iostream>

using namespace humming;

void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

int main()
{
    const auto documented = documentedHummingbirdCapabilities();
    require(documented.singleNotes.empty() && documented.chords.empty(),
            "no unverified score pitches or chords");
    const NotationCapabilities capabilities{
        {{"C", {"strumDown", "invented"}}}, {"C4", "not-a-note", "C9", "Cb-2"}, {"normal"}
    };
    Measure measure{"id", "order", {"4/4", {{"3/1", "5/1", "singleNote", "C4", "normal"}}}};
    require(validateMeasure(measure, capabilities).empty(), "cross-bar duration must be valid");

    measure.data.notes[0].beatOffset = "4/1";
    auto errors = validateMeasure(measure, capabilities);
    require(errors.size() == 1 && errors[0].measureId == "id" &&
            errors[0].noteIndex == 0 && errors[0].reason == "beat offset outside measure",
            "end boundary must be rejected with location");
    measure.data.notes[0].beatOffset = "3999999999999999999999999999999/1000000000000000000000000000000";
    require(validateMeasure(measure, capabilities).empty(), "large fractions must compare exactly");
    measure.data.timeSignature = "3/4";
    require(!validateMeasure(measure, capabilities).empty(), "new signature must revalidate notes");
    measure.data.notes[0].beatOffset = "2/1";
    require(validateMeasure(measure, capabilities).empty(), "simultaneous valid note and signature");
    measure.data.notes[0].duration = "0/1";
    require(!validateMeasure(measure, capabilities).empty(), "zero duration must fail");
    measure.data.notes[0].duration = "1/0";
    require(!validateMeasure(measure, capabilities).empty(), "zero denominator must fail");
    measure.data.notes[0].duration = "1/1";
    measure.data.notes[0].beatOffset = "-1/4";
    require(!validateMeasure(measure, capabilities).empty(), "negative offset must fail");
    measure.data.notes[0].beatOffset = "0/1";
    measure.data.notes[0].notation = "D4";
    require(!validateMeasure(measure, capabilities).empty(), "unavailable pitch must fail");
    measure.data.notes[0].notation = "not-a-note";
    require(!validateMeasure(measure, capabilities).empty(), "capabilities cannot authorize invalid pitch syntax");
    measure.data.notes[0].notation = "C9";
    require(!validateMeasure(measure, capabilities).empty(), "capabilities cannot authorize out-of-MIDI-range pitch");
    measure.data.notes[0].notation = "Cb-2";
    require(!validateMeasure(measure, capabilities).empty(), "accidental crossing MIDI lower bound must fail");
    measure.data.notes[0].notation = "C4";
    const std::set<std::string> legatoArticulations{
        "normal", "legatoSlide", "hammerOn", "pullOff", "trill"
    };
    auto legatoCapabilities = capabilities;
    legatoCapabilities.singleNoteArticulations = legatoArticulations;
    for (const auto& articulation : {"legatoSlide", "hammerOn", "pullOff", "trill"})
    {
        measure.data.notes[0].articulation = articulation;
        require(validateMeasure(measure, legatoCapabilities).empty(),
                "supported single-note connection articulation must validate");
    }
    measure.data.notes[0].articulation = "strumDown";
    require(!validateMeasure(measure, capabilities).empty(), "single-note strum must fail");
    measure.data.notes[0] = {"0/1", "1/1", "chord", "Am", "strumDown"};
    require(!validateMeasure(measure, capabilities).empty(), "unknown chord must fail");
    measure.data.notes[0].notation = "C";
    require(validateMeasure(measure, capabilities).empty(), "explicit capability must pass");
    measure.data.notes[0].articulation = "invented";
    require(!validateMeasure(measure, capabilities).empty(), "unknown articulation cannot be authorized");
    measure.data.notes[0].articulation = "strumDown";
    measure.data.timeSignature = "0/4";
    errors = validateMeasure(measure, capabilities);
    require(errors.size() == 1 && !errors[0].noteIndex, "invalid signature has measure location");
    measure.data.timeSignature = "4/4";
    measure.data.notes[0].velocity = 1;
    require(validateMeasure(measure, capabilities).empty(), "minimum event velocity is valid");
    measure.data.notes[0].velocity = 127;
    require(validateMeasure(measure, capabilities).empty(), "maximum event velocity is valid");
    measure.data.notes[0].velocity = 0;
    errors = validateMeasure(measure, capabilities);
    require(errors.size() == 1 && errors[0].reason == "invalid velocity",
            "zero event velocity is rejected");
    measure.data.notes[0].velocity = 128;
    require(validateMeasure(measure, capabilities).size() == 1,
            "event velocity above MIDI range is rejected");
    measure.data.notes[0].velocity.reset();
    measure.data.notes[0].beatOffset = std::string(129, '0') + "/1";
    require(!validateMeasure(measure, capabilities).empty(), "oversized rational must fail");
    measure.data.notes[0].beatOffset = std::string(128, '0') + "/1";
    require(validateMeasure(measure, capabilities).empty(), "rational limit must be inclusive");

    NotationCapabilities fxCapabilities;
    fxCapabilities.fx["harmonicsFx"].insert("35");
    measure.data.notes[0] = {"0/1", "1/1", "fx", "35", "harmonicsFx"};
    require(validateMeasure(measure, fxCapabilities).empty(),
            "profile-supported numeric FX notation is valid");
    measure.data.notes[0].notation = "thirty-five";
    require(!validateMeasure(measure, fxCapabilities).empty(),
            "FX notation must be a numeric string");
    measure.data.notes[0].notation = "36";
    require(!validateMeasure(measure, fxCapabilities).empty(),
            "unmapped FX input is not inferred");
    measure.data.notes[0].notation = "35";
    measure.data.notes[0].articulation = "brushStrokeFx";
    require(!validateMeasure(measure, fxCapabilities).empty(),
            "FX input cannot be used with an unsupported articulation");
    measure.data.notes[0].articulation = "harmonicsFx";
    measure.data.notes[0].shape = "shape1";
    require(!validateMeasure(measure, fxCapabilities).empty(),
            "FX notation does not accept a chord shape");
}
