#include "playback_boundary.h"
#include "score_plan_handoff.h"
#include "unavailable_playback.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <utility>

using namespace humming;
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main() try
{
    {
        HummingbirdMidi singles({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
        ScoreStream localTempoStream(":memory:", singles.capabilities());
        const auto measure = localTempoStream.applyScoreBatch({AppendMeasures{{
            {"4/4",
             {{"0/1", "1/1", "singleNote", "E1", "normal"},
              {"3/1", "1/1", "singleNote", "F1", "normal"}},
             std::vector<TempoChange>{{"0/1", 120.0}, {"2/1", 60.0}}}
        }}}, 0).inserted.front().id;
        const ScorePosition origin{measure, "0/1"};
        const auto read = readContinuousScore(localTempoStream, singles, origin, 1, 48000, "0/1", 1,
                                              ScoreReadBudget(16));
        const auto plan = prepareContinuousScore(localTempoStream, read, singles, 1, 0, 96, true);
        std::vector<std::int64_t> triggerSamples;
        for (const auto& event : plan.schedule->events())
            if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
                triggerSamples.push_back(event.sample);
        require(triggerSamples.size() == 2 && triggerSamples[1] - triggerSamples[0] == 96000,
                "MIDI trigger timing follows measure-local tempo changes inside an appended measure");
    }

    {
        HummingbirdMidi singles({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
        ScoreStream shortStream(":memory:", singles.capabilities());
        const auto batch = shortStream.applyScoreBatch({AppendMeasures{{
            {"1/4000", {}}, {"1/4000", {}},
            {"1/4000", {{"0/1", "1/1000", "singleNote", "F1", "normal"}}},
            {"1/4000", {}}, {"1/4000", {}}, {"1/4000", {}}}}}, 0);
        const ScorePosition start{batch.inserted.front().id, "0/1"};
        const auto read = readContinuousScore(shortStream, singles, start, 1, 48000, "1/3", 24, ScoreReadBudget(16));
        require(read.leadSamples == 48 && read.safeSamples == 72 && !read.atTail &&
                read.snapshot->measures.size() == 5, "bounded read covers a crossing selection");
        TempoTimeline combined(*read.snapshot, 48000, "1/3");
        TempoTimeline reference(*shortStream.readAhead(start.measureId, 5), 48000, "1/3");
        const ScorePosition third{batch.inserted[2].id, "0/1"};
        require(combined.samplesBetween(start, third) == 48 &&
                combined.samplesBetween(start, third) == reference.samplesBetween(start, third),
                "combined windows preserve tempo phase");
        const auto end = combined.noteEnd(start, third, "1/1000", false);
        const auto previousEnd = samplesToScoreNoteEnd(shortStream, *read.snapshot, 1, start, third,
                                                       "1/1000", 48000, "1/3");
        require(end.samples == previousEnd.samples && end.phase == previousEnd.phase,
                "note end keeps the shared origin and phase");
        const auto advancing = prepareContinuousScore(shortStream, read, singles, 7, 1000, 96, true);
        require(advancing.absoluteEnd > 1096, "crossing selection does not prevent score progress");
        ScoreStream sparseStream(":memory:", singles.capabilities());
        const auto sparseBatch = sparseStream.applyScoreBatch({AppendMeasures{{
            {"1/4", {}}, {"1/4", {}}}}}, 0);
        const auto sparse = readContinuousScore(sparseStream, singles,
            {sparseBatch.inserted.front().id, "0/1"}, 1, 48000, "0/1", 23940, ScoreReadBudget(16, 1));
        require(sparse.safeSamples == 23952 && sparse.budget.windows() == 1,
                "safe empty window does not consume an unnecessary read");
        ScoreStream crossingStream(":memory:", singles.capabilities());
        const auto crossingBatch = crossingStream.applyScoreBatch({AppendMeasures{{
            {"1/4", {{"999/1000", "1/1000", "singleNote", "F1", "normal"}}},
            {"1/4", {}}}}}, 0);
        const auto crossing = readContinuousScore(crossingStream, singles,
            {crossingBatch.inserted.front().id, "0/1"}, 1, 48000, "0/1", 23900, ScoreReadBudget(16, 1));
        require(crossing.safeSamples == 23928 && crossing.budget.windows() == 1,
                "safe cut moves before a crossing selection without an unnecessary read");
        bool eventLimit = false;
        try { readContinuousScore(shortStream, singles, start, 1, 48000, "0/1", 24, ScoreReadBudget(3)); }
        catch (const ScoreError& error) { eventLimit = error.code == "PlaybackLimitReached"; }
        require(eventLimit, "continuous read enforces cumulative event limit");
        const auto tail = readContinuousScore(shortStream, singles, start, 1, 48000, "0/1", 1000, ScoreReadBudget(16));
        require(tail.atTail && tail.safeSamples == 144 && tail.snapshot->measures.size() == 6,
                "tail needs no unread-note lead");
        const auto plan = prepareContinuousScore(shortStream, tail, singles, 7, 1000, 96, true);
        require(plan.revision == 1 && plan.generation == 7 && plan.absoluteBegin == 1000 &&
                plan.absoluteEnd == 1240 && plan.schedule->events().size() == 4 &&
                plan.schedule->events()[0].sample == 96 && plan.schedule->events()[2].sample == 144,
                "continuous schedule owns selection across the two short windows");
        const MidiRenderPlan segment(*plan.schedule, 0, plan.absoluteEnd - plan.absoluteBegin);
        RealtimeMidi shortRenderer;
        std::array<RenderMidiEvent, 16> shortOutput{};
        std::size_t shortWritten = 0;
        require(shortRenderer.attach(segment) &&
                shortRenderer.render(PlaybackState::Playing, 120, shortOutput, shortWritten) &&
                shortWritten == 1 && shortOutput[0].role == MidiRole::selection &&
                shortOutput[0].sampleOffset == 96,
                "merged plan emits third-window selection in the first window");
        require(shortRenderer.render(PlaybackState::Playing, 24, shortOutput, shortWritten) &&
                shortWritten == 0, "selection is not repeated in the second window");
        require(shortRenderer.render(PlaybackState::Playing, 24, shortOutput, shortWritten) &&
                shortWritten == 2 && shortOutput[0].role == MidiRole::selection &&
                shortOutput[1].role == MidiRole::trigger && shortOutput[1].sampleOffset == 0,
                "third-window trigger follows the original selection");
        require(shortRenderer.render(PlaybackState::Playing, 1, shortOutput, shortWritten) &&
                shortWritten == 1 && shortOutput[0].role == MidiRole::trigger &&
                shortOutput[0].message == MidiMessage::noteOff && shortOutput[0].sampleOffset == 0,
                "merged plan retains the short note duration");
        shortStream.updateTempoMap(137, {}, {}, 1);
        const auto fractional = readContinuousScore(shortStream, singles, start, 1, 48000, "1/3", 20, ScoreReadBudget(16));
        TempoTimeline fractionalTimeline(*fractional.snapshot, 48000, "1/3");
        TempoTimeline fractionalReference(*shortStream.readAhead(start.measureId,
                                              fractional.snapshot->measures.size()), 48000, "1/3");
        require(fractionalTimeline.samplesBetween(start, third) ==
                    fractionalReference.samplesBetween(start, third) &&
                fractionalTimeline.samplePhaseAtWindowEnd(start) ==
                    fractionalReference.samplePhaseAtWindowEnd(start),
                "merged noninteger tempo keeps the exact end phase");
        const auto fractionalTail = readContinuousScore(shortStream, singles, start, 1, 48000, "1/3", 1000, ScoreReadBudget(16));
        const auto fractionalPlan = prepareContinuousScore(shortStream, fractionalTail, singles, 8, 0, 96, true);
        require(fractionalPlan.schedule->events()[2].sample ==
                    fractionalTimeline.samplesBetween(start, third) + 96,
                "continuous schedule rounds fractional onset against one origin");
        ScoreStream longStream(":memory:", singles.capabilities());
        std::vector<MeasureData> many(65, MeasureData{"1/4000", {}});
        many.front().notes.push_back({"0/1", "1/1", "singleNote", "E1", "normal"});
        const auto longBatch = longStream.applyScoreBatch({AppendMeasures{many}}, 0);
        const ScorePosition longStart{longBatch.inserted.front().id, "0/1"};
        const auto longRead = readContinuousScore(longStream, singles, longStart, 1, 48000, "0/1", 24, ScoreReadBudget(16));
        bool longVoiceLimit = false;
        try { prepareContinuousScore(longStream, longRead, singles, 1, 0, 96, true); }
        catch (const ScoreError& error) { longVoiceLimit = error.code == "ReadAheadLimitReached"; }
        require(longVoiceLimit, "held-note traversal shares the bounded window budget");
        bool windowLimit = false;
        try {
            readContinuousScore(longStream, singles, longStart, 1, 48000, "0/1", 100000, ScoreReadBudget(16));
        } catch (const ScoreError& error) { windowLimit = error.code == "ReadAheadLimitReached"; }
        require(windowLimit, "continuous read enforces cumulative window limit");
    }
    {
        HummingbirdMidi singles({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
        ScoreStream heldStream(":memory:", singles.capabilities());
        std::vector<MeasureData> bars(6, MeasureData{"1/4", {}});
        bars[0].notes = {{"0/1", "5/1", "singleNote", "E1", "normal"},
                         {"1/2", "4/1", "singleNote", "F1", "normal"}};
        const auto batch = heldStream.applyScoreBatch({AppendMeasures{bars}}, 0);
        heldStream.updateTempoMap(137, {{{batch.inserted[2].id, "0/1"}, 113},
                                        {{batch.inserted[4].id, "0/1"}, 97}}, {}, 1);
        const ScorePosition start{batch.inserted[0].id, "0/1"};
        const ScorePosition second{batch.inserted[0].id, "1/2"};
        std::uint64_t budgetBytes = heldStream.readAhead(start.measureId, 1)->bytes;
        for (std::size_t i = 1; i < 5; ++i) budgetBytes += 2 * heldStream.readAhead(batch.inserted[i].id, 1)->bytes;
        const auto read = readContinuousScore(heldStream, singles, start, 1, 48000, "1/3", 100,
                                              ScoreReadBudget(8, 9, budgetBytes));
        require(read.budget.windows() == 1 && read.budget.events() == 8,
                "initial coverage charges its shared budget");
        const auto firstEnd = samplesToScoreNoteEnd(heldStream, *read.snapshot, 1, start, start,
                                                     "5/1", 48000, "1/3");
        const auto secondEnd = samplesToScoreNoteEnd(heldStream, *read.snapshot, 1, start, second,
                                                      "4/1", 48000, "1/3");
        const auto plan = prepareContinuousScore(heldStream, read, singles, 3, 0, 96, true);
        require(plan.windowsRead == 9 && plan.bytesRead == budgetBytes && plan.events == 8 &&
                plan.voiceEnds.size() == 2 &&
                plan.voiceEnds[0].sample == static_cast<std::uint64_t>(firstEnd.samples + 96) &&
                plan.voiceEnds[0].phase == firstEnd.phase &&
                plan.voiceEnds[1].sample == static_cast<std::uint64_t>(secondEnd.samples + 96) &&
                plan.voiceEnds[1].phase == secondEnd.phase,
                "both long note ends retain tempo changes and share cumulative reads");
        const auto limitedWindows = readContinuousScore(heldStream, singles, start, 1, 48000, "1/3", 100,
                                                         ScoreReadBudget(8, 8, budgetBytes));
        bool windowsRejected = false;
        try { prepareContinuousScore(heldStream, limitedWindows, singles, 3, 0, 96, true); }
        catch (const ScoreError& error) { windowsRejected = error.code == "ReadAheadLimitReached"; }
        require(windowsRejected, "both note scans share the same window limit");
        const auto limitedBytes = readContinuousScore(heldStream, singles, start, 1, 48000, "1/3", 100,
                                                       ScoreReadBudget(8, 9, budgetBytes - 1));
        bool bytesRejected = false;
        try { prepareContinuousScore(heldStream, limitedBytes, singles, 3, 0, 96, true); }
        catch (const ScoreError& error) { bytesRejected = error.code == "ReadAheadLimitReached"; }
        require(bytesRejected, "both note scans share the same byte limit");
        ScoreReadBudget raceBudget(8, 9, budgetBytes);
        raceBudget.afterWindow([&](std::size_t window) {
            if (window == 3) heldStream.updateTempoMap(138, {}, {}, 2);
        });
        const auto stale = readContinuousScore(heldStream, singles, start, 1, 48000, "1/3", 100, raceBudget);
        bool staleRejected = false;
        try { prepareContinuousScore(heldStream, stale, singles, 3, 0, 96, true); }
        catch (const ScoreError& error) { staleRejected = error.code == "RevisionConflict"; }
        require(staleRejected && heldStream.revision() == 3,
                "revision change during long-note traversal discards the candidate");
    }
    {
        HummingbirdMidi singles({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
        ScoreStream tailStream(":memory:", singles.capabilities());
        const auto batch = tailStream.applyScoreBatch({AppendMeasures{{
            {"1/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}},
            {"1/4", {}}}}}, 0);
        tailStream.updateTempoMap(120, {{{batch.inserted[1].id, "1/1"}, 60}}, {}, 1);
        const ScorePosition start{batch.inserted[0].id, "0/1"};
        const auto read = readContinuousScore(tailStream, singles, start, 1, 48000, "1/3", 100,
                                              ScoreReadBudget(4, 2));
        const auto plan = prepareContinuousScore(tailStream, read, singles, 1, 0, 96, true);
        require(plan.windowsRead == 2 && plan.voiceEnds[0].sample == 96096,
                "held note beyond the score tail uses the tempo at the tail");
    }
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}}, {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}});
    const ScoreNote held{"0/1", "6/1", "singleNote", "E1", "normal"};
    const ScoreNote future{"1/1", "1/1", "singleNote", "F1", "normal"};
    ScoreStream stream(":memory:", converter.capabilities());
    const auto initial = stream.applyScoreBatch({AppendMeasures{{{"4/4", {held, future}}}}}, 0);
    const auto id = initial.inserted.front().id;
    ScorePlaybackBoundary boundary(stream);
    ScoreCommands api(stream, converter.capabilities(), boundary, nullptr, true);
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" + id +
                       R"(","beatOffset":"0/1"}})";
    require(api.executeJson(start)["error"].isVoid(), "start command");
    PlaybackNotice notice{};
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::Playing, "start notice");

    ScorePlanHandoff handoff(32);
    RealtimeMidi renderer;
    auto plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, {id, "0/1"}, 2, 48000, 96, 8, PlanMode::startOrSeek));
    require(plan->revision == 1 && handoff.publish(plan), "worker publishes initial readAhead");
    ScorePlanHandoff::View active{};
    bool ok = false;
    std::thread first([&] {
        active = handoff.take();
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        ok = active.plan && installScorePlan(renderer, *active.plan, 1, output, written) &&
             renderer.render(notice.state, 128, output, written) && written == 3 &&
             output[2].message == MidiMessage::noteOn && output[2].number == 40;
    });
    first.join();
    require(ok, "rendered synthetic initial note");

    // The test host joins the callback before acknowledging the exact fence.
    boundary.acknowledgeNextUnrendered({id, "1/750"});
    auto result = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 2 &&
            result["position"]["beatOffset"] == "1/750" && boundary.takeScoreChange(),
            "tempo command notifies worker at fenced position");
    plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, {id, "1/750"}, 2, 48000, 0, 8, PlanMode::tempoChange));
    require(handoff.publish(plan), "worker publishes tempo plan");
    std::thread tempo([&] {
        const auto next = handoff.take();
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        ok = next.plan && !installScorePlan(renderer, *next.plan, 1, output, written) &&
             installScorePlan(renderer, *next.plan, 2, output, written) && written == 0;
        if (ok) { handoff.release(active); active = next; }
    });
    tempo.join();
    require(ok, "stale plan rejected and current plan installed");

    std::int64_t elapsed = 0, futureOn = -1, futureOff = -1, heldOff = -1;
    std::thread untilEnd([&] {
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        ok = true;
        for (int i = 0; i < 375 && ok; ++i)
        {
            const auto frames = static_cast<std::uint32_t>(i == 374 ? 448 : 512);
            ok = renderer.render(PlaybackState::Playing, frames, output, written);
            for (std::size_t j = 0; j < written; ++j)
            {
                const auto& e = output[j];
                if (e.role != MidiRole::trigger) continue;
                if (e.number == 41 && e.message == MidiMessage::noteOn) futureOn = elapsed + e.sampleOffset;
                if (e.number == 41 && e.message == MidiMessage::noteOff) futureOff = elapsed + e.sampleOffset;
                if (e.number == 40 && e.message == MidiMessage::noteOff) heldOff = elapsed + e.sampleOffset;
            }
            elapsed += frames;
        }
    });
    untilEnd.join();
    require(ok && elapsed == 191936 && futureOn == 47936 && futureOff == 95936 && heldOff == -1,
            "tempo replans future note and sustains held note to score end");

    boundary.reachedEnd();
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::WaitingForData, "waiting notice");
    require(!boundary.detectAppended(), "waiting does not invent an appended measure");
    std::thread waiting([&] {
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        ok = renderer.render(notice.state, 512, output, written) && written == 0;
    });
    waiting.join();
    require(ok, "held voice survives waiting");

    result = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"G1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(result["revision"]) == 3 && boundary.takeScoreChange(), "append notifies worker");
    const auto newId = result["inserted"][0]["id"].toString().toStdString();
    require(boundary.detectAppended() && boundary.takeNotice(notice) &&
            notice.state == PlaybackState::Playing, "worker resumes appended measure");
    plan = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, {newId, "0/1"}, 2, 48000, 0, 8, PlanMode::continuation));
    require(handoff.publish(plan), "worker publishes continuation");
    std::int64_t nextOn = -1, nextOff = -1;
    elapsed = 0;
    heldOff = -1;
    std::thread continuation([&] {
        const auto next = handoff.take();
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        ok = next.plan && installScorePlan(renderer, *next.plan, 3, output, written);
        if (!ok) return;
        handoff.release(active);
        active = next;
        for (int i = 0; i < 188 && ok; ++i)
        {
            ok = renderer.render(notice.state, 512, output, written);
            for (std::size_t j = 0; j < written; ++j)
            {
                const auto& e = output[j];
                if (e.role != MidiRole::trigger) continue;
                if (e.number == 43 && e.message == MidiMessage::noteOn) nextOn = elapsed + e.sampleOffset;
                if (e.number == 43 && e.message == MidiMessage::noteOff) nextOff = elapsed + e.sampleOffset;
                if (e.number == 40 && e.message == MidiMessage::noteOff) heldOff = elapsed + e.sampleOffset;
            }
            elapsed += 512;
        }
        ok = ok && renderer.render(PlaybackState::Stopped, 1, output, written);
        handoff.release(active);
    });
    continuation.join();
    require(ok && nextOn == 48000 && nextOff == 96000 && heldOff == 95488,
            "continuation preserves waiting voice and renders appended note");

    UnavailablePlayback unavailable;
    ScoreCommands ordinary(stream, converter.capabilities(), unavailable);
    require(ordinary.executeJson(start)["error"]["code"] == "PlaybackUnavailable" &&
            ordinary.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData",
            "ordinary server does not pretend playback is available");

    const auto prepared = prepareScorePlan(stream, converter, {id, "0/1"}, 2, 48000, 0, 16, PlanMode::startOrSeek);
    require(prepared.preRollSamples == 48, "start derives missing preparation from MIDI actions");
    bool rejected = false;
    try { prepareScorePlan(stream, converter, {id, "4/1"}, 2, 48000, 0, 8, PlanMode::continuation); }
    catch (const ScoreError& e) { rejected = e.code == "InvalidPosition"; }
    require(rejected, "out-of-measure position rejected even for continuation");
    rejected = false;
    try { prepareScorePlan(stream, converter, {id, "0/1"}, 2, 48000, 96, 16, PlanMode::tempoChange); }
    catch (const ScoreError& e) { rejected = e.code == "InvalidArgument"; }
    require(rejected, "tempo changes cannot insert preroll at a running fence");
    ScorePlanHandoff bounded(32);
    auto one = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, {id, "0/1"}, 2, 48000, 96, 16, PlanMode::startOrSeek));
    auto two = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, {id, "0/1"}, 2, 48000, 96, 16, PlanMode::startOrSeek));
    require(bounded.publish(one) && !bounded.publish(two) && two, "pending handoff is bounded");
    const auto view = bounded.take();
    require(view.plan && bounded.publish(two), "second slot available while first view owned");
    bounded.release(view);
    const auto second = bounded.take();
    require(second.plan, "second view available");
    bounded.release(second);

    auto chordProfile = HummingbirdProfile{
        5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}},
        {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}
    };
    chordProfile.chordStageGap = 100ms;
    HummingbirdMidi chordConverter(std::move(chordProfile));
    ScoreStream chordStream(":memory:", chordConverter.capabilities());
    const auto chordId = chordStream.applyScoreBatch(
        {AppendMeasures{{{"4/4", {{"0/1", "1/1", "chord", "C", "strumDown"}}}}}}, 0)
        .inserted.front().id;
    const auto chordPlan = prepareScorePlan(
        chordStream, chordConverter, {chordId, "0/1"}, 1, 48000, 9600, 8, PlanMode::startOrSeek);
    RealtimeMidi chordRenderer;
    std::array<RenderMidiEvent, 16> chordOutput{};
    std::size_t chordWritten = 0;
    require(installScorePlan(chordRenderer, chordPlan, 1, chordOutput, chordWritten) &&
            chordRenderer.render(PlaybackState::Playing, 4800, chordOutput, chordWritten) &&
            chordWritten == 1 && chordOutput[0].number == 18 &&
            chordOutput[0].message == MidiMessage::noteOn,
            "playback plan begins chord selection at the configured pre-roll");
    require(chordRenderer.render(PlaybackState::Playing, 4800, chordOutput, chordWritten) &&
            chordWritten == 2 && chordOutput[0].number == 18 &&
            chordOutput[0].message == MidiMessage::noteOff &&
            chordOutput[1].number == 19 && chordOutput[1].role == MidiRole::shape,
            "playback plan preserves selection-before-shape ordering");
    require(chordRenderer.render(PlaybackState::Playing, 4800, chordOutput, chordWritten) &&
            chordWritten == 2 && chordOutput[0].number == 19 &&
            chordOutput[0].message == MidiMessage::noteOff &&
            chordOutput[1].number == 25 && chordOutput[1].role == MidiRole::trigger &&
            chordOutput[1].message == MidiMessage::noteOn,
            "playback plan triggers one configured down-strum");
}
catch (const std::exception& e)
{
    std::cerr << "unexpected exception: " << e.what() << '\n';
    return 1;
}
