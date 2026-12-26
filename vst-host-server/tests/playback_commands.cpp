#include "score_commands.h"
#include "score_playback_control.h"
#include "mcp_adapter.h"
#include "realtime_voices.h"

#include <array>
#include <algorithm>
#include <cstdlib>
#include <iostream>

using namespace humming;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

// Single-threaded synthetic owner, not a production render-thread adapter.
class TestBoundary : public PlaybackBoundary
{
public:
    explicit TestBoundary(ScoreStream& stream) : control(stream) {}
    std::unique_ptr<PlaybackLease> acquireEditLease() override
    {
        auto lease = std::make_unique<PlaybackLease>();
        lease->guard = control.editGuard();
        return lease;
    }
    PlaybackStatus status() override
    {
        const char* name = "WaitingForData";
        switch (control.state())
        {
            case PlaybackState::Playing: name = "Playing"; break;
            case PlaybackState::Paused: name = "Paused"; break;
            case PlaybackState::Stopped: name = "Stopped"; break;
            case PlaybackState::WaitingForData: break;
        }
        return {name, control.position()};
    }
    void start(const ScorePosition& position) override { pendingSilence = control.start(position).endNotes; }
    void pause() override { if (!control.pause()) throw ScoreError("InvalidPlaybackState", "cannot pause"); }
    void resume() override
    {
        PlaybackEffects effects;
        if (!control.resume(effects)) throw ScoreError("InvalidPlaybackState", "cannot resume");
    }
    void stop() override { pendingSilence = control.stop().endNotes; }
    void skip(SkipDirection direction, std::size_t count) override { pendingSilence = control.skip(direction, count).endNotes; }
    void seek(const ScorePosition& position) override { pendingSilence = control.seek(position).endNotes; }
    ScorePosition nextUnrenderedPosition() override
    {
        if (!control.position()) throw ScoreError("InvalidPosition", "no position");
        return *control.position();
    }
    std::int64_t setPlaybackTempo(double bpm, std::int64_t expectedRevision) override
    {
        return control.setPlaybackTempo(bpm, expectedRevision);
    }
    void scoreChanged() noexcept override {}
    void scoreMeasuresDeleted(const std::vector<std::string>& ids, std::optional<ScorePosition> position,
                              std::optional<ScorePosition>, std::optional<ScorePosition>,
                              std::optional<ScorePosition>) noexcept override
    {
        if (control.position() && std::find(ids.begin(), ids.end(), control.position()->measureId) != ids.end())
            control.resetDeletedPosition(std::move(position));
    }
    std::vector<VoiceEvent> render(std::span<const VoiceStart> starts = {})
    {
        std::array<VoiceEvent, 256> events{};
        std::vector<VoiceEvent> result;
        std::size_t written = 0;
        if (pendingSilence)
        {
            require(voices.render(PlaybackState::Stopped, 512, {}, events, written), "synthetic silence");
            result.insert(result.end(), events.begin(), events.begin() + written);
            pendingSilence = false;
        }
        require(voices.render(control.state(), 512, starts, events, written), "synthetic block");
        result.insert(result.end(), events.begin(), events.begin() + written);
        return result;
    }
    ScorePlaybackControl control;
    RealtimeVoices voices;
    bool pendingSilence = false;
};

int main()
{
    ScoreStream stream(":memory:", {});
    auto score = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"3/4", {}}, {"4/4", {}}}}}, 0);
    auto id0 = score.inserted[0].id, id1 = score.inserted[1].id, id2 = score.inserted[2].id;
    TestBoundary boundary(stream);
    ScoreCommands api(stream, {}, boundary, nullptr, true);
    auto call = [&](const std::string& value) { return api.executeJson(value); };
    auto status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "WaitingForData" && status["position"].isVoid(), "startup does not replay");
    call(R"({"type":"startPlayback","position":{"measureId":")" + id0 + R"(","beatOffset":"0/1"}})");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Playing" && status["position"]["measureId"].toString().toStdString() == id0, "start visible");
    auto seek = call(R"({"type":"seekPlayback","position":{"measureId":")" + id1 + R"(","beatOffset":"3/2"}})");
    require(seek["error"].isVoid(), "seek command accepted");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"].toString().toStdString() == id1 &&
            status["position"]["beatOffset"] == "3/2", "playing seek selects exact position");
    seek = call(R"({"type":"seekPlayback","position":{"measureId":")" + id1 + R"(","beatOffset":"3/1"}})");
    require(seek["error"]["code"] == "InvalidPosition" &&
            call(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "3/2",
            "invalid seek leaves playback position unchanged");
    const std::array initial{VoiceStart{0, 1024, 5, 40, 96}};
    auto emitted = boundary.render(initial);
    require(emitted.size() == 1 && emitted[0].message == MidiMessage::noteOn, "synthetic render starts note");
    call(R"({"type":"pausePlayback"})");
    require(boundary.render().empty(), "paused command freezes held note");
    call(R"({"type":"resumePlayback"})");
    boundary.control.reachedEnd();
    require(call(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData", "waiting visible");
    require(boundary.render().empty(), "waiting holds note until end");
    emitted = boundary.render();
    require(emitted.size() == 1 && emitted[0].sampleOffset == 0 &&
            emitted[0].message == MidiMessage::noteOff, "waiting renders note end");
    call(R"({"type":"startPlayback","position":{"measureId":")" + id2 + R"(","beatOffset":"0/1"}})");
    boundary.control.reachedEnd();
    call(R"({"type":"skipPlayback","direction":"previous","measureCount":1})");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"].toString().toStdString() == id1 &&
            status["position"]["beatOffset"] == "0/1",
            "rewinding while waiting starts immediately at the selected position");
    call(R"({"type":"startPlayback","position":{"measureId":")" + id0 + R"(","beatOffset":"0/1"}})");
    call(R"({"type":"skipPlayback","direction":"next","measureCount":4})");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["position"]["measureId"].toString().toStdString() == id2, "skip clamps at last");
    call(R"({"type":"pausePlayback"})");
    call(R"({"type":"skipPlayback","direction":"previous","measureCount":1})");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Paused" && status["position"]["measureId"].toString().toStdString() == id1, "paused skip");
    call(R"({"type":"resumePlayback"})");
    boundary.control.acknowledgeNextUnrendered({id1, "1/2"});
    auto result = call(R"({"type":"setPlaybackTempo","bpm":96,"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 1 && result["position"]["beatOffset"] == "1/2",
            "next-unrendered tempo position");
    result = call(R"({"type":"setPlaybackTempo","bpm":100,"expectedRevision":0})");
    require(result["error"]["code"] == "RevisionConflict", "stale tempo rejected");
    result = call(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
                  id2 + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(result["error"]["code"] == "PlaybackConflict", "guard survives backwards skip");
    call(R"({"type":"stopPlayback"})");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Stopped" && status["position"]["measureId"].toString().toStdString() == id0 &&
            static_cast<int>(status["revision"]) == 1, "stop visible without revision change");
    seek = call(R"({"type":"seekPlayback","position":{"measureId":")" + id2 + R"(","beatOffset":"3/2"}})");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(seek["error"].isVoid() && status["state"] == "Paused" &&
            status["position"]["measureId"].toString().toStdString() == id2 &&
            status["position"]["beatOffset"] == "3/2", "stopped seek enters paused without playback");
    emitted = boundary.render();
    require(std::none_of(emitted.begin(), emitted.end(), [](const VoiceEvent& event) {
                return event.message == MidiMessage::noteOn;
            }), "stopped seek emits no transient note");
    call(R"({"type":"stopPlayback"})");
    result = call(R"({"type":"resumePlayback"})");
    require(result["error"]["code"] == "InvalidPlaybackState", "cannot resume stopped");
    McpAdapter mcp(api);
    const auto tools = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    const auto toolListResponse = juce::JSON::parse(*tools);
    const auto listedTools = toolListResponse["result"]["tools"].getArray();
    require(listedTools && std::any_of(listedTools->begin(), listedTools->end(), [](const juce::var& tool) {
                return tool["name"].toString() == "seekPlayback";
            }), "MCP publishes the seek tool");
    auto answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"seekPlayback","arguments":{"position":{"measureId":")" +
                                id1 + R"(","beatOffset":"1/2"}}}})");
    require(answer && !static_cast<bool>(juce::JSON::parse(*answer)["result"]["isError"]), "MCP seek");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Paused" && status["position"]["measureId"].toString().toStdString() == id1 &&
            status["position"]["beatOffset"] == "1/2", "MCP seek shares state");
    call(R"({"type":"stopPlayback"})");
    answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"skipPlayback","arguments":{"direction":"next","measureCount":1}}})");
    require(answer && !static_cast<bool>(juce::JSON::parse(*answer)["result"]["isError"]), "MCP skip");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Stopped" && status["position"]["measureId"].toString().toStdString() == id1, "MCP shares state");
    const auto deleted = call(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + id1 + R"(","measureCount":1}]})");
    require(static_cast<int>(deleted["revision"]) == 2, "stopped deletion succeeds");
    status = call(R"({"type":"getPlaybackStatus"})");
    require(status["position"]["measureId"].toString().toStdString() == id0, "deleted stopped position resets to first survivor");
    const auto emptied = call(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + id0 + R"(","measureCount":2}]})");
    require(static_cast<int>(emptied["revision"]) == 3 && call(R"({"type":"getPlaybackStatus"})")["position"].isVoid(),
            "deleting all measures clears stopped position");
}
