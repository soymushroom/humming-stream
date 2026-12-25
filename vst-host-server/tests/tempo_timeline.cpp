#include "tempo_timeline.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

using namespace humming;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
template<typename F> void expect(const char* code, F action)
{
    try { action(); } catch (const ScoreError& e) { require(e.code == code, "unexpected error"); return; }
    require(false, "expected error");
}

int main()
{
    {
        ScoreStream localTempo(":memory:", {});
        const auto measure = localTempo.applyScoreBatch({AppendMeasures{{
            {"4/4", {}, std::vector<TempoChange>{{"2/1", 60.0}, {"0/1", 120.0}}}
        }}}, 0).inserted[0].id;
        const auto snapshot = localTempo.readAhead(measure, 1);
        TempoTimeline timeline(*snapshot, 48000);
        require(timeline.samplesBetween({measure, "0/1"}, {measure, "2/1"}) == 48000 &&
                timeline.samplesBetween({measure, "2/1"}, {measure, "3/1"}) == 48000,
                "measure-local tempo events drive playback time from the bar head through intra-bar changes");
    }

    ScoreStream stream(":memory:", {});
    auto score = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"3/4", {}}}}}, 0);
    auto a = score.inserted[0].id, b = score.inserted[1].id;
    stream.updateTempoMap(120, {{{a, "2/1"}, 60}, {{b, "1/1"}, 120}}, {}, 1);
    const auto snapshot = stream.readAhead(a, 2);
    TempoTimeline timeline(*snapshot, 48000);
    require(timeline.revision() == 2, "timeline revision");
    require(timeline.samplesBetween({a, "0/1"}, {a, "1/3"}) == 8000, "fractional beat");
    require(timeline.samplesForDuration({a, "0/1"}, "1/48000") == 1 &&
            timeline.samplesForDuration({a, "0/1"}, "1/48001") == 0,
            "round half-sample once after exact integration");
    require(timeline.samplesForDuration({a, "0/1"}, "1/" + std::string("1") + std::string(128, '0')) == 0,
            "internal fractions can exceed external component length");
    require(timeline.samplesBetween({a, "0/1"}, {a, "3/1"}) == 96000, "tempo change");
    require(timeline.durationForSamples({a, "0/1"}, 96000) == "3/1",
            "remaining sample duration is inverted across tempo changes");
    expect("ReadAheadLimitReached", [&] { timeline.durationForSamples({a, "0/1"}, 264000); });
    require(timeline.durationForSamples({a, "0/1"}, 264000, true) == "8/1",
            "sample duration extrapolation requires confirmed score end");
    require(timeline.samplesBetween({a, "3/1"}, {b, "2/1"}) == 120000, "cross-bar tempo changes");
    const auto atChange = timeline.positionAtSample({a, "0/1"}, 48000);
    const auto atBar = timeline.positionAtSample({a, "0/1"}, 144000);
    const auto afterChange = timeline.positionAtSample({a, "0/1"}, 216000);
    require(atChange && atChange->measureId == a && atChange->beatOffset == "2/1" &&
            atBar && atBar->measureId == b && atBar->beatOffset == "0/1" &&
            afterChange && afterChange->measureId == b && afterChange->beatOffset == "2/1",
            "inverse clock crosses tempo and measure boundaries");
    require(timeline.samplesToWindowEnd({a, "0/1"}) == 240000 &&
            !timeline.positionAtSample({a, "0/1"}, 240000), "inverse clock stops at window end");
    require(timeline.lastRenderedMeasure({a, "0/1"}, 144000) == a &&
            timeline.lastRenderedMeasure({a, "0/1"}, 144001) == b,
            "started measure guard respects a half-open render boundary");
    expect("InvalidArgument", [&] { timeline.positionAtSample({a, "0/1"}, -1); });
    require(timeline.samplesForDuration({a, "3/1"}, "4/1") == 144000, "duration through window end");
    expect("ReadAheadLimitReached", [&] { timeline.samplesForDuration({a, "3/1"}, "5/1"); });
    require(timeline.samplesForDuration({a, "3/1"}, "5/1", true) == 168000,
            "waiting extrapolates current tempo");
    expect("InvalidPosition", [&] { timeline.samplesBetween({b, "0/1"}, {a, "0/1"}); });
    expect("InvalidPosition", [&] { timeline.samplesBetween({a, "4/1"}, {b, "0/1"}); });
    expect("InvalidArgument", [&] { timeline.samplesForDuration({a, "0/1"}, "0/1"); });
    stream.updateTempoMap(120, {{{a, "1/1"}, 240}}, {}, 2);
    TempoTimeline updated(*stream.readAhead(a, 2), 48000);
    require(timeline.samplesBetween({a, "0/1"}, {a, "2/1"}) == 48000 &&
            updated.samplesBetween({a, "0/1"}, {a, "2/1"}) == 36000,
            "immutable snapshots isolate tempo revisions");

    ScoreStream ends(":memory:", {});
    const auto tail = ends.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    ends.updateTempoMap(120, {{{tail, "4/1"}, 60}}, {}, 1);
    const auto next = ends.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 2).inserted[0].id;
    auto inherited = ends.readAhead(next, 1);
    require(inherited->initialBpm == 60 &&
            TempoTimeline(*inherited, 48000).samplesForDuration({next, "0/1"}, "1/1") == 48000,
            "end tempo persists and is inherited by appended measures");
    ends.updateTempoMap(120, {{{next, "0/1"}, 180}}, {}, 3);
    auto reversed = *ends.readAhead(tail, 2);
    std::reverse(reversed.tempoPoints.begin(), reversed.tempoPoints.end());
    TempoTimeline boundary(reversed, 48000);
    require(boundary.samplesForDuration({next, "0/1"}, "1/1") == 16000,
            "next bar's zero point wins at shared boundary regardless of input order");
    expect("InvalidScore", [&] {
        ends.applyScoreBatch({ReplaceMeasureRange{tail, 1, {{"3/4", {}}}}}, 4);
    });
    require(ends.revision() == 4 && ends.getMeasure(tail).data.timeSignature == "4/4",
            "shortening a measure with an end tempo rolls back");

    const std::array voices{VoiceRetime{5, 40, 60000}, VoiceRetime{5, 41, 0}};
    expect("ReadAheadLimitReached", [&] {
        prepareWaitingContinuationRetimes(voices, 60, boundary, {next, "3/1"}, false);
    });
    const auto future = prepareWaitingContinuationRetimes(voices, 60, boundary, {next, "0/1"}, true);
    require(future[0].remainingSamples == 20000 && future[1].remainingSamples == 0,
            "continuation retiming maps waiting beats and preserves due notes");

    ScoreStream fractional(":memory:", {});
    const auto tiny = fractional.applyScoreBatch({AppendMeasures{{
        {"1/400000", {}}, {"1/400000", {}}, {"1/400000", {}}}}}, 0).inserted[0].id;
    const auto tinyWindow = fractional.readAhead(tiny, 1);
    require(samplesForScoreDuration(fractional, *tinyWindow, 1, {tiny, "0/1"}, "3/100000", 48000) == 1,
            "fractional samples round once across bounded windows");
    require(durationForScoreSamples(fractional, *tinyWindow, 1, {tiny, "0/1"}, 1, 48000) == "1/24000",
            "sample inversion traverses windows and the score tail");
    fractional.updateTempoMap(120, {{{tiny, "0/1"}, 60}}, {}, 1);
    expect("RevisionConflict", [&] {
        samplesForScoreDuration(fractional, *tinyWindow, 1, {tiny, "0/1"}, "3/100000", 48000);
    });
    expect("RevisionConflict", [&] {
        durationForScoreSamples(fractional, *tinyWindow, 1, {tiny, "0/1"}, 0, 48000);
    });

    ScoreStream rounded(":memory:", {});
    const auto bars = rounded.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}}}}, 0);
    const auto first = bars.inserted[0].id, second = bars.inserted[1].id;
    rounded.updateTempoMap(140, {{{second, "0/1"}, 90}}, {}, 1);
    const auto window = rounded.readAhead(first, 1);
    const ScorePosition origin{first, "0/1"}, onset{first, "1/2"};
    require(samplesToScoreNoteEnd(rounded, *window, 1, origin, onset, "1/2", 48000).samples == 20571,
            "adjacent note end rounds from plan origin, not rounded onset plus rounded duration");
    require(samplesToScoreNoteEnd(rounded, *window, 1, origin, onset, "3/2", 48000).samples == 52571,
            "absolute note end integrates a tempo change across bounded read-ahead windows");
    require(samplesToScoreNoteEnd(rounded, *window, 1, origin, onset, "5/2", 48000).samples == 84571,
            "absolute note end extrapolates only after traversing the score tail");

    ScoreStream phased(":memory:", {});
    const auto phasedBars = phased.applyScoreBatch({AppendMeasures{{
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
    phased.updateTempoMap(140, {}, {}, 1);
    const auto p = phasedBars.inserted[0].id, q = phasedBars.inserted[1].id,
               r = phasedBars.inserted[2].id;
    TempoTimeline firstWindow(*phased.readAhead(p, 1), 48000);
    TempoTimeline secondWindow(*phased.readAhead(q, 1), 48000,
                               firstWindow.samplePhaseAtWindowEnd({p, "0/1"}));
    TempoTimeline thirdWindow(*phased.readAhead(r, 1), 48000,
                              secondWindow.samplePhaseAtWindowEnd({q, "0/1"}));
    require(firstWindow.samplesToWindowEnd({p, "0/1"}) == 20571 &&
            secondWindow.samplesToWindowEnd({q, "0/1"}) == 20572 &&
            thirdWindow.samplesToWindowEnd({r, "0/1"}) == 20571,
            "bounded windows share the sample rounding phase instead of accumulating rounding error");
    const auto beforeHalf = secondWindow.positionAtSample({q, "0/1"}, 10286);
    const auto afterHalf = thirdWindow.positionAtSample({r, "0/1"}, 10286);
    require(beforeHalf && beforeHalf->beatOffset == "71999/144000" &&
            afterHalf && afterHalf->beatOffset == "24001/48000",
            "inverse clock accounts for phases on both sides of the half-sample threshold");
}
