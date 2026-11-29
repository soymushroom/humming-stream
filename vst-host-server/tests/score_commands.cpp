#include "score_commands.h"
#include "mcp_adapter.h"
#include "local_api.h"
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>

#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>

using namespace humming;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
class FakePlayback : public PlaybackBoundary
{
public:
    std::unique_ptr<PlaybackLease> acquireEditLease() override
    {
        auto lease = std::make_unique<PlaybackLease>();
        lease->guard = guard;
        return lease;
    }
    PlaybackStatus status() override { return {"WaitingForData", std::nullopt}; }
    void start(const ScorePosition& p) override { started = p; }
    ScorePosition nextUnrenderedPosition() override { return next; }
    void scoreChanged() noexcept override { ++changes; }
    EditGuard guard;
    ScorePosition next;
    ScorePosition started;
    int changes = 0;
};

int main()
{
    const NotationCapabilities capabilities{{{"C", {"strumDown"}}}, {"C4"}, {"normal"}};
    ScoreStream stream(":memory:", capabilities);
    FakePlayback playback;
    ScoreCommands api(stream, capabilities, playback);
    auto call = [&](const std::string& command) { return api.executeJson(command); };
    auto result = call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"5/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}]})");
    require(static_cast<int>(result["revision"]) == 1 && result["inserted"].isArray(), "append JSON");
    const auto id = (*result["inserted"].getArray())[0]["id"].toString().toStdString();
    require(!id.empty() && playback.changes == 1, "insert ID and publication notification");
    result = call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(result["error"]["code"] == "RevisionConflict", "shared revision check");
    result = call(R"({"type":"getMeasure","measureId":")" + id + R"(","requestId":"x"})");
    require(result["error"]["code"] == "InvalidArgument", "requestId not allowed in payload");
    result = call(R"({"type":"getMeasure","measureId":")" + id + R"("})");
    require(result["measure"]["notes"][0]["duration"] == "5/1", "compact score response");
    result = call(R"({"type":"updateTempoMap","defaultBpm":96,"upsertPoints":[{"position":{"measureId":")" + id + R"(","beatOffset":"1/2"},"bpm":120}],"deletePoints":[],"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 2, "tempo update JSON");
    playback.next = {id, "1/1"};
    result = call(R"({"type":"setPlaybackTempo","bpm":100,"expectedRevision":2})");
    require(static_cast<int>(result["revision"]) == 3 && result["position"]["beatOffset"] == "1/1", "tempo uses next unrendered position");
    result = call(R"({"type":"setPlaybackTempo","bpm":100,"expectedRevision":3,"requestId":"x"})");
    require(result["error"]["code"] == "InvalidArgument" && stream.revision() == 3, "tempo payload rejects requestId");
    result = call(R"({"type":"startPlayback","position":{"measureId":")" + id + R"(","beatOffset":"4/1"}})");
    require(result["error"]["code"] == "InvalidPosition", "invalid playback start rejected");
    result = call(R"({"type":"startPlayback","position":{"measureId":")" + id + R"(","beatOffset":"1/1"}})");
    require(playback.started.measureId == id, "playback boundary receives valid position");
    result = call(R"({"type":"getPlaybackStatus"})");
    require(result["state"] == "WaitingForData" && static_cast<int>(result["revision"]) == 3, "playback status revision");
    result = call(R"({"type":"getNotationCapabilities"})");
    require(result["chords"].isArray() && result["singleNotes"].isArray(), "capabilities");
    result = call(R"({"type":"getStorageMetrics"})");
    require(static_cast<juce::int64>(result["hotBytes"]) > 0 &&
            static_cast<juce::int64>(result["maxReadAheadBytes"]) == 8 * 1024 * 1024,
            "storage usage and read-ahead limits exposed");
    result = call(std::string(1024 * 1024 + 1, ' '));
    require(result["error"]["code"] == "InvalidArgument", "oversized command rejected");
    result = call(std::string(65, '[') + std::string(65, ']'));
    require(result["error"]["code"] == "InvalidArgument", "deep JSON rejected");

    McpAdapter mcp(api);
    auto answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"test","version":"1"}}})");
    require(answer && juce::JSON::parse(*answer)["result"]["protocolVersion"] == "2024-11-05", "MCP initialization");
    require(!mcp.handleLine(R"({"jsonrpc":"2.0","method":"notifications/initialized"})"), "MCP notification");
    answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})");
    require(answer && juce::JSON::parse(*answer)["result"]["tools"].isArray(), "MCP tools list");
    answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]}}})");
    auto rpc = juce::JSON::parse(*answer);
    require(!static_cast<bool>(rpc["result"]["isError"]), "MCP write");

    require(ix::initNetSystem(), "network initialization");
    {
        const auto port = ix::getFreePort();
        require(port > 0, "obtain test port");
        LocalApi server(api, port);
        require(server.start(), "bind local websocket");
        ix::WebSocket client;
        std::mutex mutex;
        std::condition_variable cv;
        bool opened = false, received = false;
        std::string reply;
        client.setUrl("ws://127.0.0.1:" + std::to_string(port));
        client.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
            std::lock_guard lock(mutex);
            if (message->type == ix::WebSocketMessageType::Open) opened = true;
            if (message->type == ix::WebSocketMessageType::Message) { reply = message->str; received = true; }
            cv.notify_all();
        });
        client.start();
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return opened; }), "websocket connection");
        }
        client.sendText(R"({"type":"getPlaybackStatus"})");
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return received; }), "websocket response");
        }
        require(static_cast<int>(juce::JSON::parse(reply)["revision"]) == 4, "MCP and websocket share stream");
        client.stop();
        server.stop();
    }
    ix::uninitNetSystem();
}
