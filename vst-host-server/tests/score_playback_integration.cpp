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
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}}, {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}});
    const ScoreNote held{"0/1", "6/1", "singleNote", "E1", "normal"};
    const ScoreNote future{"1/1", "1/1", "singleNote", "F1", "normal"};
    ScoreStream stream(":memory:", converter.capabilities());
    const auto initial = stream.applyScoreBatch({AppendMeasures{{{"4/4", {held, future}}}}}, 0);
    const auto id = initial.inserted.front().id;
    ScorePlaybackBoundary boundary(stream);
    ScoreCommands api(stream, converter.capabilities(), boundary);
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

    bool rejected = false;
    try { prepareScorePlan(stream, converter, {id, "0/1"}, 2, 48000, 0, 16, PlanMode::startOrSeek); }
    catch (const ScoreError& e) { rejected = e.code == "PlaybackScheduleConflict"; }
    require(rejected, "insufficient preroll rejected");
    rejected = false;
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
