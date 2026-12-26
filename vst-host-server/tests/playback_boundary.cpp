#include "playback_boundary.h"
#include "realtime_midi.h"
#include "tempo_timeline.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>

using namespace humming;
using namespace std::chrono_literals;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main()
{
    HummingbirdMidi converter({5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "major"}}, {{"major", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}}},
        {{"strumDown", 25}}});
    const ScoreNote note{"0/1", "2/1", "singleNote", "E1", "normal"};
    const ScoreNote upcoming{"1/1", "1/1", "singleNote", "F1", "normal"};
    ScoreStream stream(":memory:", converter.capabilities());
    const auto score = stream.applyScoreBatch({AppendMeasures{{{"4/4", {note, upcoming}}}}}, 0);
    const auto id = score.inserted.front().id;
    ScorePlaybackBoundary boundary(stream);
    ScoreCommands api(stream, converter.capabilities(), boundary, nullptr, true);
    auto call = [&](const std::string& command) { return api.executeJson(command); };
    auto result = call(R"({"type":"startPlayback","position":{"measureId":")" + id + R"(","beatOffset":"0/1"}})");
    require(result["error"].isVoid(), "command starts");
    PlaybackNotice notice{};
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::Playing &&
            notice.endNotes && !notice.restoreNotes, "render receives start without restoring notes");

    const std::array notes{TimedScoreNote{note, 96, 48096}};
    MidiSchedule schedule(converter, notes, 48000, 4);
    MidiRenderPlan plan(schedule);
    RealtimeMidi render;
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    require(render.attach(plan) && render.render(notice.state, 128, output, written) &&
            written == 3 && output[2].number == 40, "mock plugin receives synthetic MIDI");

    // The test host fences the render callback before acknowledging its next
    // position: 32 samples after onset at 120 BPM is 1/750 quarter note.
    boundary.acknowledgeNextUnrendered({id, "1/750"});
    result = call(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 1 && result["position"]["beatOffset"] == "1/750" &&
            boundary.takeScoreChange(), "tempo change updates runtime state at acknowledged boundary");
    result = call(R"({"type":"setPlaybackTempo","bpm":80,"expectedRevision":0})");
    require(result["error"]["code"] == "RevisionConflict" && !boundary.takeScoreChange(), "stale tempo rejected");

    TempoTimeline timeline(*stream.readAhead(id, 1), 48000, {id, "1/750"}, 60);
    const auto remaining = timeline.samplesForDuration({id, "1/750"}, "1499/750");
    require(remaining == 95936, "new tempo recomputes remaining samples");
    const std::array changes{VoiceRetime{5, 40, static_cast<std::uint64_t>(remaining)}};
    require(render.retime(changes), "apply at next unrendered block");
    const auto nextOnset = timeline.samplesBetween({id, "1/750"}, {id, "1/1"});
    const auto nextLength = timeline.samplesForDuration({id, "1/1"}, upcoming.duration);
    require(nextOnset == 47936 && nextLength == 48000, "future note uses updated tempo");
    const std::array futureNotes{TimedScoreNote{upcoming, nextOnset, nextOnset + nextLength}};
    MidiSchedule futureSchedule(converter, futureNotes, 48000, 4);
    MidiRenderPlan futurePlan(futureSchedule);
    require(render.attach(futurePlan), "replace drained future schedule at boundary");

    call(R"({"type":"pausePlayback"})");
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::Paused, "pause notice");
    require(render.render(notice.state, 512, output, written) && written == 0, "paused block");
    call(R"({"type":"resumePlayback"})");
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::Playing, "resume notice");
    std::int64_t elapsed = 0, end = -1, futureOnset = -1;
    for (int i = 0; i < 188; ++i)
    {
        require(render.render(notice.state, 512, output, written), "mock render block");
        for (std::size_t j = 0; j < written; ++j)
        {
            require(!(output[j].message == MidiMessage::noteOn &&
                      output[j].role == MidiRole::trigger && output[j].number == 40),
                    "resume must not retrigger held note");
            if (output[j].message == MidiMessage::noteOn &&
                output[j].role == MidiRole::trigger && output[j].number == 41)
                futureOnset = elapsed + output[j].sampleOffset;
            if (output[j].message == MidiMessage::noteOff && output[j].number == 40)
                end = elapsed + output[j].sampleOffset;
        }
        elapsed += 512;
    }
    require(end == 95936 && futureOnset == 47936, "tempo changes held end and future onset");

    call(R"({"type":"stopPlayback"})");
    require(boundary.takeNotice(notice) && notice.state == PlaybackState::Stopped && notice.endNotes,
            "stop delivered");
    require(render.render(notice.state, 512, output, written), "mock stop block");
    result = call(R"({"type":"getPlaybackStatus"})");
    require(result["state"] == "Stopped" && static_cast<int>(result["revision"]) == 1, "status visible");
    result = call(R"({"type":"seekPlayback","position":{"measureId":")" + id +
                  R"(","beatOffset":"1/2"}})");
    require(result["error"].isVoid() && boundary.takeNotice(notice) &&
            notice.state == PlaybackState::Paused && notice.endNotes && !notice.restoreNotes,
            "stopped seek moves to paused and ends notes without restoration");
    require(render.render(PlaybackState::Paused, 512, output, written) && written == 0,
            "stopped seek does not emit a transient note");
    result = call(R"({"type":"getPlaybackStatus"})");
    require(result["state"] == "Paused" && result["position"]["beatOffset"] == "1/2",
            "paused seek position is published");
    result = call(R"({"type":"seekPlayback","position":{"measureId":")" + id +
                  R"(","beatOffset":"4/1"}})");
    require(result["error"]["code"] == "InvalidPosition" &&
            call(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "1/2",
            "invalid seek leaves state and position unchanged");

    {
        ScoreStream deletionStream(":memory:", converter.capabilities());
        const auto batch = deletionStream.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"4/4", {}}, {"4/4", {}}}}}, 0);
        const auto first = batch.inserted[0].id;
        const auto second = batch.inserted[1].id;
        ScorePlaybackBoundary deletionBoundary(deletionStream);
        ScoreCommands deletionApi(deletionStream, converter.capabilities(), deletionBoundary, nullptr, true);
        require(static_cast<int>(deletionApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + batch.inserted[2].id + R"(","measureCount":1}]})")["revision"]) == 2 &&
                deletionApi.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData",
                "initial waiting playback can delete");
        deletionApi.executeJson(R"({"type":"stopPlayback"})");
        deletionApi.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})");
        require(deletionApi.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(second),
                "stopped seek selects second measure");
        const auto deleted = deletionApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + second + R"(","measureCount":1}]})");
        require(static_cast<int>(deleted["revision"]) == 3 &&
                deletionApi.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(first),
                "production playback boundary resets a deleted position");
    }

    ScorePlaybackBoundary bounded(stream);
    ScoreCommands other(stream, converter.capabilities(), bounded, nullptr, true);
    for (int i = 0; i < 32; ++i)
        require(other.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "bounded notice enqueue");
    result = other.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id + R"(","beatOffset":"0/1"}})");
    require(result["error"]["code"] == "PlaybackLimitReached", "full queue rejects command");
    require(other.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped", "rejection leaves state unchanged");

    ScorePlaybackBoundary failed(stream);
    ScoreCommands failedApi(stream, converter.capabilities(), failed, nullptr, true);
    failed.notifyHostFailure();
    const auto failure = failedApi.executeJson(R"({"type":"getPlaybackStatus"})");
    require(failure["state"] == "Stopped" && failure["lastError"]["code"] == "InternalError",
            "host failure is visible before worker publication");
    result = failedApi.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                   R"(","beatOffset":"0/1"}})");
    require(result["error"]["code"] == "InvalidPlaybackState", "host failure immediately rejects start");
    require(failedApi.executeJson(R"({"type":"resumePlayback"})")["error"]["code"] == "InvalidPlaybackState" &&
            failedApi.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"]["code"] ==
                "InvalidPlaybackState",
            "host failure immediately rejects resume and skip");
    for (int i = 0; i < 80; ++i)
        require(failedApi.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "stop remains available before worker publication");
    require(failedApi.executeJson(R"({"type":"getPlaybackStatus"})")["lastError"]["code"] == "InternalError",
            "stop cannot acknowledge an unconfirmed host failure");

    ScoreStream appendStream(":memory:", converter.capabilities());
    const auto initial = appendStream.applyScoreBatch({AppendMeasures{{{"4/4", {note}}}}}, 0);
    ScorePlaybackBoundary appendBoundary(appendStream);
    ScoreCommands appendApi(appendStream, converter.capabilities(), appendBoundary, nullptr, true);
    appendApi.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                          initial.inserted[0].id + R"(","beatOffset":"0/1"}})");
    require(appendBoundary.takeNotice(notice), "initial start notice");
    appendBoundary.reachedEnd();
    require(appendBoundary.takeNotice(notice) && notice.state == PlaybackState::WaitingForData, "wait notice");
    result = appendApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(static_cast<int>(result["revision"]) == 2 && appendBoundary.takeScoreChange(), "append notifies worker");
    const auto newId = result["inserted"][0]["id"].toString().toStdString();
    require(appendBoundary.notifyAppended({newId, "0/1"}) && appendBoundary.takeNotice(notice) &&
            notice.state == PlaybackState::Playing, "worker resumes appended range");
    require(appendApi.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"].toString().toStdString() == newId,
            "appended range visible");

    ScoreStream detectionStream(":memory:", converter.capabilities());
    const auto tail = detectionStream.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    ScorePlaybackBoundary detection(detectionStream);
    ScoreCommands detectionApi(detectionStream, converter.capabilities(), detection, nullptr, true);
    detectionApi.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + tail +
                             R"(","beatOffset":"0/1"}})");
    require(detection.takeNotice(notice), "detect start notice");
    detection.reachedEnd();
    require(detection.takeNotice(notice), "detect waiting notice");
    result = detectionApi.executeJson(R"({"type":"updateTempoMap","defaultBpm":120,"upsertPoints":[],"deletePoints":[],"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 2 && detection.takeScoreChange() &&
            !detection.detectAppended(), "tempo notification does not simulate an append");
    result = detectionApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    const auto appendedId = result["inserted"][0]["id"].toString().toStdString();
    result = detectionApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"insertMeasuresBefore","beforeMeasureId":")" +
                                     appendedId + R"(","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    const auto insertedId = result["inserted"][0]["id"].toString().toStdString();
    require(detection.takeScoreChange() && detection.detectAppended() && detection.takeNotice(notice) &&
            notice.state == PlaybackState::Playing &&
            detectionApi.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"].toString().toStdString() == insertedId,
            "coalesced writes resume at actual successor, not first append result");
}
