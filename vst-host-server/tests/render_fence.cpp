#include "playback_boundary.h"
#include "realtime_midi.h"
#include "score_plan_handoff.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace humming;
using namespace std::chrono_literals;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

void waitingTempoIntegration()
{
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
    ScoreStream stream(":memory:", converter.capabilities());
    const auto tail = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "6/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    RenderFence fence;
    ScorePlaybackBoundary boundary(stream, fence);
    ScoreCommands api(stream, converter.capabilities(), boundary, nullptr, true);
    require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + tail +
                            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start waiting tempo test");
    auto initial = prepareScorePlan(stream, converter, {tail, "0/1"}, 1, 48000, 96, 8, PlanMode::startOrSeek);
    RealtimeMidi renderer;
    std::array<RenderMidiEvent, 16> output{};
    std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
    std::size_t written = 0, count = 0;
    bool ok = false;
    boundary.configureClock(*stream.readAhead(tail, 1), {tail, "0/1"}, 48000, 96);
    std::thread start([&] {
        ok = fence.tryBeginMaintenance() && installScorePlan(renderer, initial, 1, output, written);
        if (ok) fence.finishMaintenance();
        ok = ok && fence.tryBeginBlock(96096) && renderer.render(PlaybackState::Playing, 96096, output, written);
        if (ok) fence.finishBlock();
    });
    start.join();
    require(ok && written == 3 && output[2].number == 40, "held note starts in rendered score");
    boundary.reachedEnd();
    std::thread wait([&] {
        ok = fence.tryBeginWaitingBlock(12000) && renderer.render(PlaybackState::WaitingForData, 12000, output, written);
        if (ok) fence.finishBlock(false);
    });
    wait.join();
    require(ok && written == 0, "held note continues during waiting");
    auto response = api.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        tail + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"6/1","kind":"singleNote","notation":"E1","articulation":"normal"}],"tempoChanges":[{"beatOffset":"3/1","bpm":90}]}]}]})");
    require(response["error"]["code"] == "PlaybackConflict" && stream.revision() == 1,
            "waiting tempo guard rejects already rendered positions");
    response = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":0})");
    require(response["error"]["code"] == "RevisionConflict" && stream.revision() == 1,
            "stale waiting tempo rejected");
    response = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
    require(static_cast<int>(response["revision"]) == 1 && response["position"]["beatOffset"] == "4/1" &&
            boundary.takeScoreChange() && !fence.tryBeginWaitingBlock(1),
            "waiting tempo command fences rendering at score end");
    std::thread snapshot([&] {
        ok = fence.tryBeginMaintenance() && renderer.snapshotVoices(voices, count);
        if (ok) fence.finishMaintenance();
    });
    snapshot.join();
    require(ok && count == 1 && voices[0].remainingSamples == 36000, "snapshot reflects elapsed waiting time");
    const auto retimes = prepareWaitingRetimes(std::span(voices).first(count), 120, 60);
    std::thread apply([&] {
        ok = fence.tryBeginMaintenance() && renderer.retime(retimes);
        if (ok) fence.finishMaintenance();
    });
    apply.join();
    require(ok && boundary.completeWaitingTempo(1), "install waiting tempo and resume wait");
    std::thread moreWait([&] {
        ok = fence.tryBeginWaitingBlock(12000) && renderer.render(PlaybackState::WaitingForData, 12000, output, written);
        if (ok) fence.finishBlock(false);
    });
    moreWait.join();
    require(ok && written == 0, "retimed voice survives continued wait");

    response = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(response["revision"]) == 2 && boundary.takeScoreChange(), "append during waiting");
    const auto candidate = boundary.findAppended();
    require(candidate && candidate->position, "find appended measure");
    const auto first = *candidate->position;
    const auto staleSnapshot = stream.readAhead(first.measureId, 1);
    auto stale = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, first, 1, 48000, 0, 8, PlanMode::continuation, "0/1", 60));
    ScorePlanHandoff handoff(16);
    require(handoff.publish(stale), "queue original lookahead");
    response = api.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        first.measureId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}],"tempoChanges":[{"beatOffset":"1/2","bpm":120}]}]}]})");
    require(static_cast<int>(response["revision"]) == 3 && boundary.takeScoreChange() &&
            !boundary.completeWaitingTempo(3), "new successor prevents waiting refresh from resuming");
    ScorePlanHandoff::View view{};
    std::thread reject([&] {
        ok = fence.tryBeginMaintenance();
        if (!ok) return;
        view = handoff.take();
        ok = view.plan && !installScorePlan(renderer, *view.plan, 3, output, written) &&
             renderer.snapshotVoices(voices, count);
        fence.finishMaintenance();
    });
    reject.join();
    require(ok && count == 1 && voices[0].remainingSamples == 60000 && handoff.release(view) &&
            !boundary.completeAppended(*staleSnapshot, first, 48000) && !fence.tryBeginBlock(1),
            "stale queued plan rejected without modifying voice or resuming");
    const auto freshSnapshot = stream.readAhead(first.measureId, 1);
    TempoTimeline timeline(*freshSnapshot, 48000, first, 60);
    auto fresh = std::make_unique<PreparedScorePlan>(prepareScorePlan(
        stream, converter, first, 1, 48000, 0, 8, PlanMode::continuation, "0/1", 60));
    fresh->retimes = prepareWaitingContinuationRetimes(std::span(voices).first(count), 60, timeline, first, true);
    require(fresh->retimes[0].remainingSamples == 42000 && handoff.publish(fresh),
            "new lookahead retimes held voice through future tempo point");
    std::thread install([&] {
        ok = fence.tryBeginMaintenance();
        if (!ok) return;
        view = handoff.take();
        ok = view.plan && installScorePlan(renderer, *view.plan, 3, output, written);
        fence.finishMaintenance();
    });
    install.join();
    require(ok && boundary.completeAppended(*freshSnapshot, first, 48000), "install current continuation and resume");
    std::thread resumed([&] {
        ok = fence.tryBeginBlock(60500) && renderer.render(PlaybackState::Playing, 60500, output, written);
        if (ok) fence.finishBlock();
    });
    resumed.join();
    require(ok && written == 5 && output[2].message == MidiMessage::noteOn &&
            output[2].number == 41 && output[2].sampleOffset == 36000 &&
            output[3].message == MidiMessage::noteOff && output[3].number == 40 &&
            output[3].sampleOffset == 42000 && output[4].message == MidiMessage::noteOff &&
            output[4].number == 41 && output[4].sampleOffset == 60000,
            "mock receives re-timed continuation and held note");
    require(fence.tryBeginMaintenance() && renderer.render(PlaybackState::Stopped, 1, output, written),
            "detach continuation");
    fence.finishMaintenance();
    require(handoff.release(view), "release continuation");
}

void waitingTempoExpiry()
{
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
    ScoreStream stream(":memory:", converter.capabilities());
    const auto tail = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "9/2", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    RenderFence fence;
    ScorePlaybackBoundary boundary(stream, fence);
    ScoreCommands api(stream, converter.capabilities(), boundary, nullptr, true);
    require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + tail +
                            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start waiting expiry");
    auto plan = prepareScorePlan(stream, converter, {tail, "0/1"}, 1, 48000, 96, 8, PlanMode::startOrSeek);
    boundary.configureClock(*stream.readAhead(tail, 1), {tail, "0/1"}, 48000, 96);
    RealtimeMidi renderer;
    std::array<RenderMidiEvent, 16> output{};
    std::array<VoiceRetime, RealtimeVoices::capacity> voices{};
    std::size_t written = 0, count = 0;
    bool ok = false;
    std::thread start([&] {
        ok = fence.tryBeginMaintenance() && installScorePlan(renderer, plan, 1, output, written);
        if (ok) fence.finishMaintenance();
        ok = ok && fence.tryBeginBlock(96096) && renderer.render(PlaybackState::Playing, 96096, output, written);
        if (ok) fence.finishBlock();
    });
    start.join();
    require(ok, "render to waiting expiry");
    boundary.reachedEnd();
    std::thread before([&] {
        ok = fence.tryBeginWaitingBlock(6000) && renderer.render(PlaybackState::WaitingForData, 6000, output, written);
        if (ok) fence.finishBlock(false);
    });
    before.join();
    require(ok && written == 0 &&
            static_cast<int>(api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})")["revision"]) == 1 &&
            boundary.takeScoreChange(), "waiting expiry tempo command");
    std::thread snapshot([&] {
        ok = fence.tryBeginMaintenance() && renderer.snapshotVoices(voices, count);
        if (ok) fence.finishMaintenance();
    });
    snapshot.join();
    require(ok && count == 1 && voices[0].remainingSamples == 6000, "waiting expiry snapshot");
    const auto retimes = prepareWaitingRetimes(std::span(voices).first(count), 120, 60);
    std::thread apply([&] {
        ok = fence.tryBeginMaintenance() && renderer.retime(retimes);
        if (ok) fence.finishMaintenance();
    });
    apply.join();
    require(ok && boundary.completeWaitingTempo(1), "waiting expiry refreshed");
    std::thread after([&] {
        ok = fence.tryBeginWaitingBlock(12001) && renderer.render(PlaybackState::WaitingForData, 12001, output, written);
        if (ok) fence.finishBlock(false);
    });
    after.join();
    require(ok && written == 1 && output[0].message == MidiMessage::noteOff &&
            output[0].number == 40 && output[0].sampleOffset == 12000,
            "mock receives retimed note-off while still waiting");
}

int main()
{
    waitingTempoIntegration();
    waitingTempoExpiry();
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}});
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"4/4", {}}}}}, 0);
    const auto first = batch.inserted[0].id, second = batch.inserted[1].id;
    RenderFence fence;
    ScorePlaybackBoundary boundary(stream, fence);
    ScoreCommands api(stream, converter.capabilities(), boundary, nullptr, true);
    auto result = api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                  R"(","beatOffset":"0/1"}})");
    require(result["error"].isVoid(), "start command");
    PlaybackNotice notice{};
    require(boundary.takeNotice(notice), "initial notice");
    boundary.configureClock(*stream.readAhead(first, 2), {first, "0/1"}, 48000, 0);
    RealtimeMidi renderer;
    std::atomic<bool> inBlock{false}, release{false}, entered{false}, done{false};
    bool rendered = false;
    std::thread audio([&] {
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        rendered = fence.tryBeginBlock(96032) &&
                   renderer.render(PlaybackState::Playing, 96032, output, written);
        inBlock.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        if (rendered) fence.finishBlock();
    });
    while (!inBlock.load(std::memory_order_acquire)) std::this_thread::yield();
    juce::var edit;
    std::thread command([&] {
        entered.store(true, std::memory_order_release);
        edit = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
                               second + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
        done.store(true, std::memory_order_release);
    });
    while (!entered.load(std::memory_order_acquire)) std::this_thread::yield();
    std::this_thread::sleep_for(30ms);
    require(!done.load(std::memory_order_acquire), "edit waits for in-flight block");
    release.store(true, std::memory_order_release);
    audio.join();
    command.join();
    require(rendered && edit["error"]["code"] == "PlaybackConflict", "guard includes rendered measure");
    result = api.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        first + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":90}]}]}]})");
    require(result["error"]["code"] == "PlaybackConflict" && stream.revision() == 1,
            "tempo event cannot rewrite rendered score");
    result = api.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        first + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":120}]}]}]})");
    require(result["error"]["code"] == "PlaybackConflict", "another tempo event cannot rewrite rendered score");

    inBlock = false; release = false; entered = false; done = false;
    std::thread nextAudio([&] {
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        rendered = fence.tryBeginBlock(64) &&
                   renderer.render(PlaybackState::Playing, 64, output, written);
        inBlock.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        if (rendered) fence.finishBlock();
    });
    while (!inBlock.load(std::memory_order_acquire)) std::this_thread::yield();
    juce::var tempo;
    std::thread tempoCommand([&] {
        entered.store(true, std::memory_order_release);
        tempo = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
        done.store(true, std::memory_order_release);
    });
    while (!entered.load(std::memory_order_acquire)) std::this_thread::yield();
    std::this_thread::sleep_for(30ms);
    require(!done.load(std::memory_order_acquire), "tempo waits for in-flight block");
    release.store(true, std::memory_order_release);
    nextAudio.join();
    tempoCommand.join();
    require(rendered && static_cast<int>(tempo["revision"]) == 1 &&
            tempo["position"]["measureId"].toString().toStdString() == second &&
            tempo["position"]["beatOffset"] == "1/250", "tempo uses exact next unrendered position");
    require(!fence.tryBeginBlock(128) && boundary.takeScoreChange(), "write suspends stale render plan");
    boundary.configureClock(*stream.readAhead(second, 1), {second, "1/250"}, 48000, 0);
    std::thread after([&] {
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        rendered = fence.tryBeginBlock(128) &&
                   renderer.render(PlaybackState::Playing, 128, output, written);
        if (rendered) fence.finishBlock();
    });
    after.join();
    { auto lease = boundary.acquireEditLease(); }
    result = api.executeJson(R"({"type":"getPlaybackStatus"})");
    require(rendered && result["position"]["beatOffset"] == "1/150", "worker-synchronized clock uses new tempo");

    fence.acquire();
    const auto left = fence.remaining();
    fence.release();
    require(left <= UINT32_MAX && fence.tryBeginBlock(static_cast<std::uint32_t>(left)), "render to window end");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    require(renderer.render(PlaybackState::Playing, static_cast<std::uint32_t>(left), output, written),
            "render final score block");
    fence.finishBlock();
    require(api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Playing",
            "status remains readable at an exhausted window");
    boundary.reachedEnd();
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::WaitingForData,
            "score end enters waiting");
    result = api.executeJson(R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 1 && result["position"]["measureId"].toString().toStdString() == second &&
            result["position"]["beatOffset"] == "4/1" && boundary.takeScoreChange(),
            "waiting tempo is anchored at the exact end of the score");
    require(boundary.completeWaitingTempo(1), "worker completes waiting tempo refresh");
    require(fence.tryBeginWaitingBlock(512) &&
            renderer.render(PlaybackState::WaitingForData, 512, output, written), "waiting block does not advance score");
    fence.finishBlock(false);

    ScorePlanHandoff handoff(16);
    std::atomic<int> stage{0};
    std::shared_ptr<const ReadAhead> appendedSnapshot;
    ScorePosition appendedPosition;
    bool workerOk = false;
    std::thread worker([&] {
        while (!boundary.takeScoreChange()) std::this_thread::yield();
        const auto candidate = boundary.findAppended();
        if (!candidate || !candidate->position) { stage.store(-1); return; }
        appendedPosition = *candidate->position;
        appendedSnapshot = stream.readAhead(appendedPosition.measureId, 1);
        auto prepared = std::make_unique<PreparedScorePlan>(prepareScorePlan(
            stream, converter, appendedPosition, 1, 48000, 0, 8, PlanMode::continuation, "0/1", 90));
        if (!handoff.publish(prepared)) { stage.store(-1); return; }
        stage.store(1, std::memory_order_release);
        while (stage.load(std::memory_order_acquire) == 1) std::this_thread::yield();
        if (stage.load() != 2) return;
        workerOk = boundary.completeAppended(*appendedSnapshot, appendedPosition, 48000);
    });
    result = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(result["revision"]) == 2, "append accepted");
    while (stage.load(std::memory_order_acquire) == 0) std::this_thread::yield();
    require(stage.load() == 1 && !fence.tryBeginBlock(512), "append worker suspends stale plan");
    ScorePlanHandoff::View view{};
    std::thread maintenance([&] {
        rendered = fence.tryBeginMaintenance();
        if (!rendered) return;
        view = handoff.take();
        rendered = view.plan && installScorePlan(renderer, *view.plan, 2, output, written);
        fence.finishMaintenance();
    });
    maintenance.join();
    require(rendered, "render maintenance installs continuation");
    stage.store(2, std::memory_order_release);
    worker.join();
    require(workerOk && boundary.takeNotice(notice) && notice.state == PlaybackState::Playing,
            "score-change worker detects successor and resumes");
    std::thread resumed([&] {
        rendered = fence.tryBeginBlock(48100) &&
                   renderer.render(notice.state, 48100, output, written);
        if (rendered) fence.finishBlock();
    });
    resumed.join();
    require(rendered && written == 3 && output[2].message == MidiMessage::noteOn &&
            output[2].number == 40 && output[2].sampleOffset == 32000,
            "appended note reaches mock renderer");
    require(fence.tryBeginMaintenance() && renderer.render(PlaybackState::Stopped, 1, output, written),
            "detach rendered continuation");
    fence.finishMaintenance();
    require(handoff.release(view), "release continuation after detach");

    ScoreStream staleStream(":memory:", converter.capabilities());
    const auto staleTail = staleStream.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    RenderFence staleFence;
    ScorePlaybackBoundary staleBoundary(staleStream, staleFence);
    ScoreCommands staleApi(staleStream, converter.capabilities(), staleBoundary, nullptr, true);
    staleApi.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + staleTail +
                         R"(","beatOffset":"0/1"}})");
    staleBoundary.configureClock(*staleStream.readAhead(staleTail, 1), {staleTail, "0/1"}, 48000, 0);
    require(staleFence.tryBeginBlock(96000), "stale test reaches score end");
    staleFence.finishBlock();
    staleBoundary.reachedEnd();
    const auto append = R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})";
    require(static_cast<int>(staleApi.executeJson(append)["revision"]) == 2, "stale test append");
    const auto candidate = staleBoundary.findAppended();
    require(candidate && candidate->position, "worker finds candidate");
    const auto staleSnapshot = staleStream.readAhead(candidate->position->measureId, 1);
    require(static_cast<int>(staleApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})")["revision"]) == 3,
            "candidate invalidated by later write");
    require(!staleBoundary.completeAppended(*staleSnapshot, *candidate->position, 48000) &&
            !staleFence.tryBeginBlock(1) &&
            staleApi.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData",
            "stale continuation stays suspended and waiting");

    ScoreStream edgeStream(":memory:", converter.capabilities());
    const auto edges = edgeStream.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"4/4", {}}}}}, 0);
    const auto edgeFirst = edges.inserted[0].id, edgeNext = edges.inserted[1].id;
    RenderFence edgeFence;
    ScorePlaybackBoundary edgeBoundary(edgeStream, edgeFence);
    ScoreCommands edgeApi(edgeStream, converter.capabilities(), edgeBoundary, nullptr, true);
    edgeApi.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + edgeFirst +
                        R"(","beatOffset":"0/1"}})");
    edgeBoundary.configureClock(*edgeStream.readAhead(edgeFirst, 2), {edgeFirst, "0/1"}, 48000, 0);
    require(edgeFence.tryBeginBlock(96000), "render exactly to next measure");
    edgeFence.finishBlock();
    {
        const auto lease = edgeBoundary.acquireEditLease();
        const auto status = edgeBoundary.status();
        require(lease->guard.currentMeasureId && *lease->guard.currentMeasureId == edgeFirst &&
                status.position && status.position->measureId == edgeNext &&
                status.position->beatOffset == "0/1",
                "first unrendered measure remains editable at boundary");
    }
    result = edgeApi.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        edgeNext + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"1/1","bpm":90}]}]}]})");
    require(static_cast<int>(result["revision"]) == 2 && !edgeFence.tryBeginBlock(1),
            "future tempo edit succeeds and suspends the stale plan");
}
