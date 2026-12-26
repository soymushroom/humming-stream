#include "score_commands.h"
#include "mcp_adapter.h"
#include "local_api.h"
#include "hummingbird_profile.h"
#include "score_schedule_validation.h"
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXSocket.h>
#include <ixwebsocket/IXSocketFactory.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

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
    PlaybackStatus status() override { return {state, std::nullopt}; }
    void start(const ScorePosition& p) override { started = p; }
    void pause() override { ++pauses; }
    void resume() override { ++resumes; }
    void stop() override { ++stops; }
    void skip(SkipDirection direction, std::size_t count) override { skipDirection = direction; skipCount = count; }
    ScorePosition nextUnrenderedPosition() override { return next; }
    std::int64_t setPlaybackTempo(double, std::int64_t expectedRevision) override { return expectedRevision; }
    void scoreChanged() noexcept override { ++changes; }
    void scoreAppended(ScorePosition position) noexcept override { appended.push_back(std::move(position)); }
    EditGuard guard;
    std::string state = "WaitingForData";
    ScorePosition next;
    ScorePosition started;
    std::vector<ScorePosition> appended;
    int changes = 0;
    int pauses = 0, resumes = 0, stops = 0;
    SkipDirection skipDirection = SkipDirection::previous;
    std::size_t skipCount = 0;
};

int main(int argc, char** argv)
{
    {
        NotationCapabilities filterCapabilities;
        filterCapabilities.chords["C"].insert("strumDown");
        filterCapabilities.chords["C"].insert("strumUp");
        filterCapabilities.chords["Gm"].insert("arpeggioString5");
        filterCapabilities.singleNotes.insert("C4");
        filterCapabilities.singleNoteArticulations.insert("normal");
        filterCapabilities.chordShapes.insert("shape1");
        filterCapabilities.chordShapes.insert("shape2");
        filterCapabilities.playKeys.insert("mutedBrush");
        filterCapabilities.fx["harmonicsFx"].insert("35");
        filterCapabilities.chordAllowedShapes["C"] = {"shape1", "shape2"};
        filterCapabilities.chordAllowedShapes["Gm"] = {"shape2"};
        filterCapabilities.chordAllowedShapeArticulations["C"]["shape1"].insert("strumDown");
        filterCapabilities.chordAllowedShapeArticulations["C"]["shape2"].insert("strumUp");
        filterCapabilities.chordAllowedShapeArticulations["Gm"]["shape2"].insert("arpeggioString5");
        filterCapabilities.chordDefaultShapes["C"] = "shape1";
        filterCapabilities.chordDefaultShapes["Gm"] = "shape2";
        ScoreStream filterStream(":memory:", filterCapabilities);
        FakePlayback filterPlayback;
        ScoreCommands filterApi(filterStream, filterCapabilities, filterPlayback, nullptr, true);

        const auto filtered = filterApi.executeJson(
            R"({"type":"getNotationCapabilities","chords":["C","Missing","C"]})");
        require(filtered["chords"].getArray() && filtered["chords"].getArray()->size() == 1 &&
                filtered["chords"][0] == "C",
                "public capabilities filter known chord names");
        require(filtered["unknownChords"].getArray() &&
                filtered["unknownChords"].getArray()->size() == 1 &&
                filtered["unknownChords"][0] == "Missing",
                "public capabilities distinguish unknown chord names");
        require(filtered["chordAllowedShapes"]["C"].getArray() &&
                filtered["chordAllowedShapes"].getDynamicObject()->getProperties().size() == 1 &&
                filtered["chordAllowedShapeArticulations"]["C"]["shape2"][0] == "strumUp",
                "public capabilities filter shape and shape-specific articulation maps");
        require(filtered["chordDefaultShapes"]["C"] == "shape1" &&
                filtered["chordDefaultShapes"].getDynamicObject()->getProperties().size() == 1,
                "public capabilities filter chord defaults");
        require(filtered["singleNotes"][0] == "C4" &&
                filtered["playKeys"][0] == "mutedBrush" &&
                filtered["fx"]["harmonicsFx"][0] == "35",
                "filtered capabilities preserve non-chord notation information");

        McpAdapter filterMcp(filterApi);
        const auto mcpReply = filterMcp.handleLine(
            R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"getNotationCapabilities","arguments":{"chords":["Gm","Missing"]}}})");
        const auto mcpPayload = juce::JSON::parse(
            juce::JSON::parse(*mcpReply)["result"]["content"][0]["text"].toString());
        require(mcpPayload["chords"][0] == "Gm" &&
                mcpPayload["unknownChords"][0] == "Missing" &&
                mcpPayload["chordDefaultShapes"]["Gm"] == "shape2",
                "MCP capabilities pass chord filters through the public command");
    }
    {
        NotationCapabilities capabilities{{{"C", {"strumDown"}}}, {"C4"}, {"normal"}};
        ScoreStream stream(":memory:", capabilities);
        FakePlayback playback;
        playback.state = "Stopped";
        ScoreCommands api(stream, capabilities, playback, nullptr, true);
        api.setCandidateValidator([](double, const CandidateNext&) {});

        const auto valid = api.executeJson(
            R"({"type":"validateScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}]})");
        require(static_cast<bool>(valid["valid"]) && static_cast<std::int64_t>(valid["revision"]) == 1,
                "validateScoreBatch reports a valid target revision without saving");
        require(stream.revision() == 0,
                "validateScoreBatch leaves the score revision unchanged");
        require(api.executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty(),
                "validateScoreBatch does not insert measures");
        require(playback.started.measureId.empty() && playback.changes == 0,
                "validateScoreBatch does not start playback or notify score changes");
        const auto saved = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}]})");
        require(!saved.getDynamicObject()->hasProperty("error") &&
                static_cast<std::int64_t>(saved["revision"]) == 1,
                "the prevalidated candidate is accepted by applyScoreBatch");

        const auto stale = api.executeJson(
            R"({"type":"validateScoreBatch","expectedRevision":99,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
        require(stale["error"]["code"].toString() == "RevisionConflict" && stream.revision() == 1,
                "validateScoreBatch rejects stale revisions without saving");

        McpAdapter mcp(api);
        const auto mcpValid = mcp.handleLine(
            R"({"jsonrpc":"2.0","id":149,"method":"tools/call","params":{"name":"validateScoreBatch","arguments":{"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}]}}})");
        const auto mcpPayload = juce::JSON::parse(
            juce::JSON::parse(*mcpValid)["result"]["content"][0]["text"].toString());
        require(static_cast<bool>(mcpPayload["valid"]) && static_cast<std::int64_t>(mcpPayload["revision"]) == 2 &&
                stream.revision() == 1,
                "MCP exposes validateScoreBatch through the shared public command");

        const auto toolsReply = mcp.handleLine(R"({"jsonrpc":"2.0","id":150,"method":"tools/list"})");
        const auto parsedToolsReply = juce::JSON::parse(*toolsReply);
        const auto tools = parsedToolsReply["result"]["tools"].getArray();
        require(tools && std::find_if(tools->begin(), tools->end(), [](const auto& item) {
            return item["name"].toString() == "validateScoreBatch";
        }) != tools->end(), "MCP tool list advertises validateScoreBatch");
    }
    {
        const HummingbirdMidi converter(loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH));
        const auto capabilities = converter.capabilities();
        ScoreStream stream(":memory:", capabilities);
        FakePlayback playback;
        playback.state = "Stopped";
        ScoreCommands api(stream, capabilities, playback, nullptr, true);
        api.setCandidateValidator([&](double bpm, const CandidateNext& next) {
            validateScoreSchedule(bpm, next, converter, capabilities, 48000);
        });
        const std::string command =
            R"({"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[)"
            R"({"beatOffset":"0/1","duration":"1/16","kind":"chord","notation":"C","articulation":"strumDown"},)"
            R"({"beatOffset":"0/1","duration":"1/16","kind":"singleNote","notation":"C4","articulation":"normal"},)"
            R"({"beatOffset":"1/64","duration":"1/16","kind":"chord","notation":"C","articulation":"strumDown"},)"
            R"({"beatOffset":"1/32","duration":"1/16","kind":"singleNote","notation":"E4","articulation":"legatoSlide"})"
            R"(]}]}]})";
        const auto validate = api.executeJson(R"({"type":"validateScoreBatch",)" + command.substr(1));
        const auto details = validate["error"]["details"].getArray();
        require(validate["error"]["code"] == "PlaybackScheduleConflict" && details && details->size() >= 5,
                "validation returns every scheduling and connection violation in the candidate");
        bool simultaneousNotes = false;
        bool connectionError = false;
        bool denseSelectionError = false;
        for (const auto& detail : *details)
        {
            require(!detail["suggestion"].toString().isEmpty(),
                    "each playability diagnostic includes an actionable suggestion");
            require(static_cast<int>(detail["operationIndex"]) == 0 &&
                    static_cast<int>(detail["measureIndex"]) == 0,
                    "unsaved diagnostics identify their operation and measure");
            const auto reason = detail["reason"].toString();
            if (reason == "overlapping MIDI selection sequences" &&
                detail["beatOffset"] == "0/1" &&
                !detail["conflictingWith"]["noteIndex"].isVoid())
                simultaneousNotes = true;
            if (reason == "connection requires an adjacent overlapping single note")
                connectionError = static_cast<int>(detail["conflictingWith"]["noteIndex"]) == 2;
            if (reason == "overlapping MIDI selection sequences" &&
                detail["beatOffset"] == "1/64")
                denseSelectionError = true;
        }
        require(simultaneousNotes && connectionError && denseSelectionError,
                "diagnostics cover simultaneous chord and note, invalid connection, and dense selection");

        const auto saved = api.executeJson(R"({"type":"applyScoreBatch",)" + command.substr(1));
        require(saved["error"]["details"].getArray() &&
                saved["error"]["details"].getArray()->size() == details->size() &&
                stream.revision() == 0 &&
                api.executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty(),
                "applyScoreBatch returns the same full diagnostics without persisting the invalid batch");

        require(ix::initNetSystem(), "network initialization");
        const auto port = ix::getFreePort();
        LocalApi server(api, port);
        require(port > 0 && server.start(), "bind diagnostics websocket");
        ix::WebSocket client;
        std::mutex mutex;
        std::condition_variable cv;
        bool opened = false, received = false;
        std::string reply;
        client.setUrl("ws://127.0.0.1:" + std::to_string(port));
        client.setExtraHeaders({{"Origin", "http://localhost:5173"}});
        client.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
            std::lock_guard lock(mutex);
            if (message->type == ix::WebSocketMessageType::Open) opened = true;
            if (message->type == ix::WebSocketMessageType::Message) { reply = message->str; received = true; }
            cv.notify_all();
        });
        client.start();
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return opened; }),
                    "diagnostics websocket connection");
        }
        client.sendText(R"({"type":"validateScoreBatch",)" + command.substr(1));
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return received; }),
                    "diagnostics websocket response");
        }
        const auto websocketResult = juce::JSON::parse(reply);
        require(websocketResult["error"]["details"].getArray()->size() == details->size() &&
                !websocketResult["error"]["details"][0]["suggestion"].toString().isEmpty(),
                "WebSocket forwards all playability diagnostics and suggestions");
        {
            std::lock_guard lock(mutex);
            received = false;
        }
        client.sendText(R"({"type":"applyScoreBatch",)" + command.substr(1));
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return received; }),
                    "diagnostics websocket save response");
        }
        const auto websocketSave = juce::JSON::parse(reply);
        require(websocketSave["error"]["details"].getArray()->size() == details->size() &&
                !websocketSave["error"]["details"][0]["suggestion"].toString().isEmpty() &&
                stream.revision() == 0,
                "WebSocket applyScoreBatch returns all diagnostics without writing");
        client.stop();

        McpAdapter mcp(api);
        const auto mcpReply = mcp.handleLine(
            R"({"jsonrpc":"2.0","id":155,"method":"tools/call","params":{"name":"validateScoreBatch","arguments":)" +
            command + "}}");
        const auto mcpResult = juce::JSON::parse(*mcpReply);
        const auto mcpPayload = juce::JSON::parse(
            mcpResult["result"]["content"][0]["text"].toString());
        require(static_cast<bool>(mcpResult["result"]["isError"]) &&
                mcpPayload["error"]["details"].getArray()->size() == details->size() &&
                !mcpPayload["error"]["details"][0]["suggestion"].toString().isEmpty(),
                "stdio MCP forwards every validation diagnostic and suggestion");
        const auto mcpSaveReply = mcp.handleLine(
            R"({"jsonrpc":"2.0","id":156,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":)" +
            command + "}}");
        const auto mcpSaveResult = juce::JSON::parse(*mcpSaveReply);
        const auto mcpSavePayload = juce::JSON::parse(
            mcpSaveResult["result"]["content"][0]["text"].toString());
        require(static_cast<bool>(mcpSaveResult["result"]["isError"]) &&
                mcpSavePayload["error"]["details"].getArray()->size() == details->size() &&
                !mcpSavePayload["error"]["details"][0]["suggestion"].toString().isEmpty() &&
                stream.revision() == 0,
                "stdio MCP forwards all save diagnostics without writing");
    }
    {
        NotationCapabilities fxCapabilities;
        fxCapabilities.fx["harmonicsFx"].insert("35");
        ScoreStream fxStream(":memory:", fxCapabilities);
        FakePlayback stopped;
        stopped.state = "Stopped";
        ScoreCommands fxApi(fxStream, fxCapabilities, stopped, nullptr, true);
        fxApi.setCandidateValidator([](double, const CandidateNext&) {});
        const auto written = fxApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"fx","notation":"35","articulation":"harmonicsFx","velocity":83}]}]}]})");
        const auto measureId = written["inserted"][0]["id"].toString().toStdString();
        const auto read = fxApi.executeJson(R"({"type":"getMeasure","measureId":")" + measureId + R"("})");
        require(read["measure"]["notes"][0]["kind"] == "fx" &&
                read["measure"]["notes"][0]["notation"] == "35" &&
                read["measure"]["notes"][0]["articulation"] == "harmonicsFx" &&
                static_cast<int>(read["measure"]["notes"][0]["velocity"]) == 83,
                "score API persists and reads FX kind, numeric notation, articulation, and velocity");
        const auto rejected = fxApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"fx","notation":"36","articulation":"harmonicsFx"}]}]}]})");
        require(rejected["error"]["code"] == "UnsupportedNotation" && fxStream.revision() == 1,
                "score API rejects an unmapped FX combination atomically");
        const auto feature = fxApi.executeJson(R"({"type":"getNotationCapabilities"})");
        require(feature["fx"]["harmonicsFx"][0] == "35",
                "score API advertises profile-backed FX combinations");
        McpAdapter fxMcp(fxApi);
        const auto mcpReply = fxMcp.handleLine(
            R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"fx","notation":"35","articulation":"harmonicsFx"}]}]}]}}})");
        const auto mcpPayload = juce::JSON::parse(
            juce::JSON::parse(*mcpReply)["result"]["content"][0]["text"].toString());
        require(mcpPayload["inserted"][0]["notes"][0]["kind"] == "fx" &&
                mcpPayload["inserted"][0]["notes"][0]["notation"] == "35",
                "MCP persists and returns FX notation through the shared score API");

        const HummingbirdMidi bundled(loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH));
        const auto bundledCapabilities = bundled.capabilities();
        ScoreStream harmonicsStream(":memory:", bundledCapabilities);
        FakePlayback harmonicsPlayback;
        harmonicsPlayback.state = "Stopped";
        ScoreCommands harmonicsApi(harmonicsStream, bundledCapabilities, harmonicsPlayback, nullptr, true);
        harmonicsApi.setCandidateValidator([](double, const CandidateNext&) {});
        const auto harmonicsFeatures =
            harmonicsApi.executeJson(R"({"type":"getNotationCapabilities"})");
        require(harmonicsFeatures["singleNoteArticulationRanges"]["naturalHarmonics"]["min"] == "E3" &&
                harmonicsFeatures["singleNoteArticulationRanges"]["naturalHarmonics"]["max"] == "A6",
                "score capabilities report the Natural Harmonics label range");
        const auto naturalHarmonics = harmonicsApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"A6","articulation":"naturalHarmonics"}]}]}]})");
        require(naturalHarmonics["error"].isVoid(),
                "score API accepts Natural Harmonics as a single-note articulation");
        const auto naturalHarmonicsMeasureId =
            naturalHarmonics["inserted"][0]["id"].toString().toStdString();
        const auto naturalHarmonicsMeasure = harmonicsApi.executeJson(
            R"({"type":"getMeasure","measureId":")" + naturalHarmonicsMeasureId + R"("})");
        require(naturalHarmonicsMeasure["measure"]["notes"][0]["kind"] == "singleNote" &&
                naturalHarmonicsMeasure["measure"]["notes"][0]["notation"] == "A6" &&
                naturalHarmonicsMeasure["measure"]["notes"][0]["articulation"] == "naturalHarmonics",
                "score API persists and reads Natural Harmonics using note-label notation");
        const auto outsideHarmonicsRange = harmonicsApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C7","articulation":"naturalHarmonics"}]}]}]})");
        require(outsideHarmonicsRange["error"]["code"] == "UnsupportedNotation" &&
                harmonicsStream.revision() == 1,
                "score API rejects Natural Harmonics beyond A6 without changing the score");
        const auto ordinaryHighNote = harmonicsApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C7","articulation":"normal"}]}]}]})");
        require(ordinaryHighNote["error"].isVoid(),
                "Natural Harmonics range does not restrict ordinary single notes");
        McpAdapter harmonicsMcp(harmonicsApi);
        const auto harmonicsMcpCapabilities = harmonicsMcp.handleLine(
            R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"getNotationCapabilities","arguments":{}}})");
        const auto harmonicsMcpPayload = juce::JSON::parse(
            juce::JSON::parse(*harmonicsMcpCapabilities)["result"]["content"][0]["text"].toString());
        require(harmonicsMcpPayload["singleNoteArticulationRanges"]["naturalHarmonics"]["max"] == "A6",
                "MCP capabilities preserve the constrained Natural Harmonics range");

        const auto toolsReply = fxMcp.handleLine(
            R"({"jsonrpc":"2.0","id":10,"method":"tools/list"})");
        const auto toolsJson = juce::JSON::parse(*toolsReply);
        const auto tools = toolsJson["result"]["tools"].getArray();
        require(tools != nullptr, "MCP returns its tool list");
        const auto capabilitiesTool = std::find_if(tools->begin(), tools->end(), [](const auto& item) {
            return item["name"] == "getNotationCapabilities";
        });
        require(capabilitiesTool != tools->end() &&
                (*capabilitiesTool)["inputSchema"]["properties"]["chords"]["type"] == "array",
                "MCP tool schema exposes the optional chords filter");
        for (const auto* toolName : {"applyScoreBatch", "applyScoreTempoBatch"})
        {
            const auto tool = std::find_if(tools->begin(), tools->end(), [toolName](const auto& item) {
                return item["name"] == toolName;
            });
            require(tool != tools->end(), "MCP lists both score mutation tools");
            const auto noteSchema = (*tool)["inputSchema"]["$defs"]["measure"]["properties"]
                ["notes"]["items"];
            const auto variants = noteSchema["oneOf"].getArray();
            const auto fxVariant = std::find_if(variants->begin(), variants->end(), [](const auto& item) {
                return item["properties"]["kind"]["const"] == "fx";
            });
            const auto singleNoteVariant = std::find_if(variants->begin(), variants->end(), [](const auto& item) {
                return item["properties"]["kind"]["const"] == "singleNote";
            });
            require(fxVariant != variants->end() &&
                    (*fxVariant)["properties"]["notation"]["pattern"] == "^[0-9]+$" &&
                    (*fxVariant)["properties"]["articulation"]["enum"].isArray() &&
                    std::find_if((*fxVariant)["properties"]["articulation"]["enum"].getArray()->begin(),
                                 (*fxVariant)["properties"]["articulation"]["enum"].getArray()->end(),
                                 [](const auto& value) { return value == "noiseFx"; }) !=
                        (*fxVariant)["properties"]["articulation"]["enum"].getArray()->end() &&
                    std::find_if((*fxVariant)["properties"]["articulation"]["enum"].getArray()->begin(),
                                 (*fxVariant)["properties"]["articulation"]["enum"].getArray()->end(),
                                 [](const auto& value) { return value == "brushStrokeFx"; }) ==
                        (*fxVariant)["properties"]["articulation"]["enum"].getArray()->end() &&
                    (*fxVariant)["not"]["required"][0] == "shape",
                    "MCP exposes the canonical FX names with numeric notation and no chord shape");
            require(singleNoteVariant != variants->end() &&
                    std::find_if((*singleNoteVariant)["properties"]["articulation"]["enum"].getArray()->begin(),
                                 (*singleNoteVariant)["properties"]["articulation"]["enum"].getArray()->end(),
                                 [](const auto& value) { return value == "naturalHarmonics"; }) !=
                        (*singleNoteVariant)["properties"]["articulation"]["enum"].getArray()->end(),
                    "MCP exposes Natural Harmonics as a single-note articulation");
        }
    }
    if (argc > 1 && std::string(argv[1]) == "--fx-only") return 0;

    {
        NotationCapabilities tempoCapabilities;
        tempoCapabilities.singleNotes.insert("C4");
        tempoCapabilities.singleNoteArticulations.insert("normal");
        ScoreStream tempoStream(":memory:", tempoCapabilities);
        FakePlayback stopped;
        stopped.state = "Stopped";
        ScoreCommands api(tempoStream, tempoCapabilities, stopped, nullptr, true);
        api.setCandidateValidator([](double, const CandidateNext&) {});

        const auto added = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"2/1","bpm":104},{"beatOffset":"0/1","bpm":112}]}]}]})");
        require(added["error"].isVoid(),
                "score batch adds a new measure with ordered local tempo changes");
        const auto measureId = added["inserted"][0]["id"].toString().toStdString();
        const auto read = api.executeJson(
            R"({"type":"getMeasure","measureId":")" + measureId + R"("})");
        const auto& changes = *read["measure"]["tempoChanges"].getArray();
        require(changes.size() == 2 &&
                changes[0]["beatOffset"] == "0/1" &&
                static_cast<double>(changes[0]["bpm"]) == 112.0 &&
                changes[1]["beatOffset"] == "2/1" &&
                static_cast<double>(changes[1]["bpm"]) == 104.0,
                "new measure tempo changes round-trip in beat order");
        const auto legacyTempo = api.executeJson(R"({"type":"getTempoMap"})");
        require(static_cast<double>(legacyTempo["defaultBpm"]) == 120.0 &&
                legacyTempo["points"].getArray()->size() == 0,
                "measure-local changes are not duplicated into the legacy tempo map");

        const auto invalid = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":100},{"beatOffset":"0/2","bpm":90}]}]}]})");
        require(invalid["error"]["code"] == "InvalidTempo" && tempoStream.revision() == 1,
                "equivalent tempo offsets are rejected without changing the score");
        const auto invalidEnd = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"4/1","bpm":90}]}]}]})");
        const auto invalidBpm = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"1/1","bpm":0}]}]}]})");
        require(invalidEnd["error"]["code"] == "InvalidPosition" &&
                invalidBpm["error"]["code"] == "InvalidTempo" && tempoStream.revision() == 1,
                "measure-end tempo changes and non-positive BPM are rejected atomically");

        const auto replaceTempo = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            measureId +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"1/1","bpm":100}]}]}]})");
        const auto replacedMeasure = api.executeJson(
            R"({"type":"getMeasure","measureId":")" + measureId + R"("})")["measure"];
        require(replaceTempo["error"].isVoid() &&
                replacedMeasure["tempoChanges"].getArray()->size() == 1 &&
                replacedMeasure["tempoChanges"][0]["beatOffset"] == "1/1" &&
                static_cast<double>(replacedMeasure["tempoChanges"][0]["bpm"]) == 100.0,
                "specified tempo changes replace the measure's complete event list");
        const auto keepTempo = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            measureId +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}]})");
        require(keepTempo["error"].isVoid(),
                "note replacement with omitted tempo changes succeeds");
        const auto keptMeasure = api.executeJson(
            R"({"type":"getMeasure","measureId":")" + measureId + R"("})")["measure"];
        require(static_cast<double>(keptMeasure["tempoChanges"][0]["bpm"]) == 100.0,
                "omitted tempo changes preserve existing events during measure replacement");
        require(keptMeasure["notes"][0]["notation"] == "C4",
                "measure replacement also updates notes while retaining omitted tempo changes");
        const auto clearTempo = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            measureId +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[]}]}]})");
        require(clearTempo["error"].isVoid() &&
                api.executeJson(R"({"type":"getMeasure","measureId":")" + measureId +
                    R"("})")["measure"]["tempoChanges"].getArray()->size() == 0,
                "empty tempo changes clear all events without adding an implicit default tempo");

        McpAdapter mcp(api);
        const auto mcpReply = mcp.handleLine(
            R"({"jsonrpc":"2.0","id":148,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":4,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"3/1","bpm":88}]}]}]}}})");
        const auto mcpPayload = juce::JSON::parse(
            juce::JSON::parse(*mcpReply)["result"]["content"][0]["text"].toString());
        require(mcpPayload["inserted"][0]["tempoChanges"][0]["beatOffset"] == "3/1" &&
                static_cast<double>(mcpPayload["inserted"][0]["tempoChanges"][0]["bpm"]) == 88.0,
                "stdio MCP applies and returns measure-local tempo changes");
        const auto tools = juce::JSON::parse(
            *mcp.handleLine(R"({"jsonrpc":"2.0","id":149,"method":"tools/list"})"));
        const auto toolList = tools["result"]["tools"].getArray();
        const auto batchTool = std::find_if(toolList->begin(), toolList->end(), [](const auto& tool) {
            return tool["name"] == "applyScoreBatch";
        });
        require(batchTool != toolList->end() &&
                (*batchTool)["inputSchema"]["$defs"]["measure"]["properties"]["tempoChanges"].isObject(),
                "stdio MCP schema documents measure-local tempo changes");
    }
    {
        ScoreStream stream(":memory:", documentedHummingbirdCapabilities());
        FakePlayback playback;
        playback.state = "Stopped";
        ScoreCommands api(stream, documentedHummingbirdCapabilities(), playback, nullptr, true);
        api.setCandidateValidator([](double, const CandidateNext&) {});
        const auto added = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"3/1","bpm":104}]}]}]})");
        const auto id = added["inserted"][0]["id"].toString().toStdString();

        const auto repaired = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"2/4","notes":[]}]},{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":120}]}]}]})");
        require(repaired["error"].isVoid() && static_cast<int>(repaired["revision"]) == 2,
                "score batch accepts tempo positions invalid only in an intermediate replacement");
        const auto finalMeasure = api.executeJson(
            R"({"type":"getMeasure","measureId":")" + id + R"("})")["measure"];
        require(finalMeasure["timeSignature"] == "4/4" &&
                finalMeasure["tempoChanges"].getArray()->size() == 1 &&
                finalMeasure["tempoChanges"][0]["beatOffset"] == "0/1" &&
                static_cast<double>(finalMeasure["tempoChanges"][0]["bpm"]) == 120.0,
                "score batch commits only the final measure tempo state");

        const auto rejected = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":2,"memo":"must roll back","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}],"tempoChanges":[{"beatOffset":"3/1","bpm":88}]}]},{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"2/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}]})");
        const auto afterReject = api.executeJson(
            R"({"type":"getMeasure","measureId":")" + id + R"("})")["measure"];
        require(rejected["error"]["code"] == "InvalidPosition" && stream.revision() == 2 &&
                afterReject["timeSignature"] == "4/4" &&
                afterReject["tempoChanges"].getArray()->size() == 1 &&
                afterReject["tempoChanges"][0]["beatOffset"] == "0/1" &&
                afterReject["notes"].getArray()->isEmpty() &&
                afterReject["updatedAt"] == finalMeasure["updatedAt"] &&
                !afterReject.getDynamicObject()->hasProperty("memo"),
                "invalid final tempo state rolls back measure data, memo, and revision");

        const auto validated = api.executeJson(
            R"({"type":"validateScoreBatch","expectedRevision":2,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"3/1","bpm":88}]}]},{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"2/4","notes":[]}]},{"op":"replaceMeasureRange","firstMeasureId":")" +
            id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
        require(static_cast<bool>(validated["valid"]) &&
                static_cast<int>(validated["revision"]) == 3 && stream.revision() == 2 &&
                api.executeJson(R"({"type":"getMeasure","measureId":")" + id +
                    R"("})")["measure"]["tempoChanges"][0]["beatOffset"] == "0/1",
                "validateScoreBatch validates final tempo state without persisting it");
    }
    {
        ScoreStream stream(":memory:", documentedHummingbirdCapabilities());
        FakePlayback playback;
        playback.state = "Stopped";
        ScoreCommands api(stream, documentedHummingbirdCapabilities(), playback, nullptr, true);
        api.setCandidateValidator([](double, const CandidateNext&) {});
        const auto added = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":96}]},{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":104}]}]}]})");
        const auto firstId = added["inserted"][0]["id"].toString().toStdString();
        const auto secondId = added["inserted"][1]["id"].toString().toStdString();
        const auto inserted = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"insertMeasuresBefore","beforeMeasureId":")" +
            secondId +
            R"(","measures":[{"timeSignature":"4/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":112}]},{"timeSignature":"4/4","notes":[]}]}]})");
        const auto eventMeasureId = inserted["inserted"][0]["id"].toString().toStdString();
        const auto emptyMeasureId = inserted["inserted"][1]["id"].toString().toStdString();
        require(inserted["inserted"][1]["tempoChanges"].getArray()->isEmpty() &&
                static_cast<double>(api.executeJson(
                    R"({"type":"getMeasure","measureId":")" + secondId +
                    R"("})")["measure"]["tempoChanges"][0]["bpm"]) == 104.0,
                "insertion omission stays empty and existing events remain with their measure IDs");

        const auto deleted = api.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
            eventMeasureId + R"(","measureCount":1}]})");
        const auto page = api.executeJson(R"({"type":"listMeasures","limit":10})");
        require(deleted["error"].isVoid() && page["measures"].getArray()->size() == 3 &&
                page["measures"][0]["id"] == firstId &&
                page["measures"][1]["id"] == emptyMeasureId &&
                page["measures"][2]["id"] == secondId &&
                page["measures"][1]["tempoChanges"].getArray()->isEmpty() &&
                static_cast<double>(page["measures"][0]["tempoChanges"][0]["bpm"]) == 96.0 &&
                static_cast<double>(page["measures"][2]["tempoChanges"][0]["bpm"]) == 104.0,
                "deleting an event measure removes only its events without transferring ownership");
    }

    const NotationCapabilities capabilities{{{"C", {"strumDown"}}}, {"C4"}, {"normal"}};
    {
        HummingbirdProfile profile;
        profile.channel = 1;
        profile.velocity = 100;
        profile.singleInstrumentKey = 40;
        profile.autoSustainOff = 127;
        profile.stageGap = std::chrono::milliseconds(1);
        profile.singleNoteMappings = {{"C4", 60}, {"D4", 62}, {"E4", 64}, {"F4", 65}};
        profile.singleNoteArticulations = {"legatoSlide", "hammerOn", "pullOff"};
        const HummingbirdMidi converter(profile);
        const auto legacyCapabilities = converter.capabilities();
        ScoreStream legacyStream(":memory:", legacyCapabilities);
        FakePlayback stopped;
        stopped.state = "Stopped";
        ScoreCommands legacyApi(legacyStream, legacyCapabilities, stopped, nullptr, true);
        legacyApi.setCandidateValidator([&](double bpm, const CandidateNext& next) {
            validateScoreSchedule(bpm, next, converter, legacyCapabilities, 48000, std::nullopt, "0/1", {});
        });
        const auto added = legacyApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"9/2","kind":"singleNote","notation":"C4"}]},{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"3/2","kind":"singleNote","notation":"D4","connectedBy":"slide"},{"beatOffset":"1/1","duration":"3/2","kind":"singleNote","notation":"E4","connectedBy":"hammerOn"},{"beatOffset":"2/1","duration":"1/2","kind":"singleNote","notation":"F4","connectedBy":"pullOff"}]}]}]})");
        require(!added.getDynamicObject()->hasProperty("error"),
                "legacy single-note connections are accepted");
        const auto id = added["inserted"][1]["id"].toString().toStdString();
        const auto read = legacyApi.executeJson(R"({"type":"getMeasure","measureId":")" + id + R"("})");
        const auto& notes = *read["measure"]["notes"].getArray();
        require(notes[0]["articulation"] == "legatoSlide" &&
                notes[1]["articulation"] == "hammerOn" &&
                notes[2]["articulation"] == "pullOff" &&
                !notes[0].getDynamicObject()->hasProperty("connectedBy"),
                "legacy connections read back as canonical articulation fields");
        const auto advertised = legacyApi.executeJson(R"({"type":"getNotationCapabilities"})");
        const auto* articulationArray = advertised["articulations"].getArray();
        const auto advertises = [&](const char* value) {
            return articulationArray && std::any_of(
                articulationArray->begin(), articulationArray->end(),
                [&](const auto& entry) { return entry == value; });
        };
        require(advertises("legatoSlide") && advertises("hammerOn") && advertises("pullOff"),
                "notation capabilities advertise supported single-note connections");
        require(legacyApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal","connectedBy":"slide"}]}]}]})")["error"]["code"] == "InvalidArgument" &&
                legacyApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumDown","connectedBy":"slide"}]}]}]})")["error"]["code"] == "InvalidArgument" &&
                legacyApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","connectedBy":"vibrato"}]}]}]})")["error"]["code"] == "InvalidArgument" &&
                legacyStream.revision() == 1,
                "ambiguous and non-single-note legacy connections are rejected");
        const auto firstNoteConnection = legacyApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"legatoSlide"}]}]}]})");
        const auto nonOverlappingConnection = legacyApi.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"},{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"D4","articulation":"hammerOn"}]}]}]})");
        require(firstNoteConnection["error"]["code"] == "InvalidScore" &&
                nonOverlappingConnection["error"]["code"] == "InvalidScore" &&
                legacyStream.revision() == 1,
                "connections without an adjacent overlapping predecessor are rejected atomically");
        McpAdapter legacyMcp(legacyApi);
        const auto answer = legacyMcp.handleLine(
            R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"3/2","kind":"singleNote","notation":"C4"},{"beatOffset":"1/1","duration":"1/2","kind":"singleNote","notation":"D4","connectedBy":"slide"}]}]}]}}})");
        const auto mcpPayload = juce::JSON::parse(
            juce::JSON::parse(*answer)["result"]["content"][0]["text"].toString());
        require(!static_cast<bool>(juce::JSON::parse(*answer)["result"]["isError"]) &&
                mcpPayload["inserted"][0]["notes"][1]["articulation"] == "legatoSlide",
                "MCP accepts the same legacy connection and returns canonical notation");
    }
    {
        ScoreStream memoStream(":memory:", capabilities);
        FakePlayback stopped;
        stopped.state = "Stopped";
        ScoreCommands memoApi(memoStream, capabilities, stopped, nullptr, true);
        auto added = memoApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"memo":"first","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]}]}]})");
        const auto third = added["inserted"][2]["id"].toString().toStdString();
        memoApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"memo":"last","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + third + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
        const auto firstPage = memoApi.executeJson(R"({"type":"listMemoWindow","fromIndex":1,"limit":1})");
        require(firstPage["measures"].isArray() && firstPage["measures"].getArray()->size() == 1 &&
                firstPage["measures"][0]["memo"] == "first" &&
                static_cast<int>(firstPage["measures"][0]["ordinal"]) == 1 &&
                static_cast<int>(firstPage["totalCount"]) == 2,
                "memo window reads bounded chronological summaries with score ordinals");
        const auto lastPage = memoApi.executeJson(R"({"type":"listMemoWindow","fromIndex":2,"limit":1})");
        require(lastPage["measures"][0]["id"].toString().toStdString() == third &&
                static_cast<int>(lastPage["measures"][0]["ordinal"]) == 3,
                "memo windows can move in either direction without overlap");
        const auto centered = memoApi.executeJson(R"({"type":"listMemoWindow","aroundMeasureId":")" + third + R"(","limit":1})");
        require(static_cast<int>(centered["anchorIndex"]) == 2 &&
                centered["measures"][0]["id"].toString().toStdString() == third,
                "playback memo can anchor a window");
        const auto date = memoApi.executeJson(R"({"type":"listMemoWindow","dayStart":"2100-01-01T00:00:00.000Z","dayEnd":"2100-01-02T00:00:00.000Z","limit":1})");
        require(static_cast<int>(date["anchorIndex"]) == 2 &&
                date["measures"][0]["id"].toString().toStdString() == third,
                "empty day chooses the nearest earlier memo");
    }
    {
        const auto directory = std::filesystem::path("memo-window-fixture-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        require(std::filesystem::create_directory(directory), "create memo fixture directory");
        const auto path = (directory / "score.db").string();
        {
            ScoreStream memoStream(path, capabilities);
            FakePlayback stopped;
            stopped.state = "Stopped";
            ScoreCommands memoApi(memoStream, capabilities, stopped, nullptr, true);
            const auto empty = memoApi.executeJson(R"({"type":"listMemoWindow","limit":2})");
            require(empty["measures"].isArray() && empty["measures"].getArray()->isEmpty() &&
                    static_cast<int>(empty["totalCount"]) == 0, "empty memo history is empty");
            auto added = memoApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"memo":"one","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]}]}]})");
            const auto first = added["inserted"][0]["id"].toString().toStdString();
            const auto third = added["inserted"][2]["id"].toString().toStdString();
            const auto fourth = added["inserted"][3]["id"].toString().toStdString();
            memoApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"memo":"three","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + third + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
            memoApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"memo":"four","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + fourth + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
            sqlite3* db = nullptr;
            require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open memo timestamp fixture");
            const auto sql = "UPDATE measures SET updated_at=CASE WHEN id='" + first +
                "' THEN '2026-01-03T12:00:00.000Z' ELSE '2026-01-01T12:00:00.000Z' END WHERE memo IS NOT NULL";
            require(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
                    "set deterministic memo timestamps");
            sqlite3_close(db);
            auto page = memoApi.executeJson(R"({"type":"listMemoWindow","fromIndex":1,"limit":2})");
            require(page["measures"].getArray()->size() == 2 &&
                    page["measures"][0]["id"].toString().toStdString() == third &&
                    page["measures"][1]["id"].toString().toStdString() == fourth &&
                    static_cast<int>(page["measures"][0]["ordinal"]) == 3 &&
                    static_cast<int>(page["measures"][1]["ordinal"]) == 4,
                    "equal timestamps use score order and full-score ordinals");
            McpAdapter mcp(memoApi);
            const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"listMemoWindow","arguments":{"fromIndex":1,"limit":1}}})");
            const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
            require(payload["measures"][0]["id"].toString().toStdString() == third,
                    "MCP uses the same chronological memo window");
            const auto beforeFirst = memoApi.executeJson(R"({"type":"listMemoWindow","dayStart":"2025-01-01T00:00:00.000Z","dayEnd":"2025-01-02T00:00:00.000Z","limit":1})");
            require(beforeFirst["measures"][0]["id"].toString().toStdString() == third,
                    "a day before all memos chooses the first later memo");
            const auto between = memoApi.executeJson(R"({"type":"listMemoWindow","dayStart":"2026-01-02T00:00:00.000Z","dayEnd":"2026-01-03T00:00:00.000Z","limit":1})");
            require(between["measures"][0]["id"].toString().toStdString() == fourth,
                    "a gap chooses the final earlier memo including ties");
            const auto sameDay = memoApi.executeJson(R"({"type":"listMemoWindow","dayStart":"2026-01-01T00:00:00.000Z","dayEnd":"2026-01-02T00:00:00.000Z","limit":1})");
            require(sameDay["measures"][0]["id"].toString().toStdString() == third,
                    "a populated day chooses its first memo");
            require(memoApi.executeJson(R"({"type":"listMemoWindow","fromIndex":0,"limit":1})")["error"]["code"] == "InvalidArgument" &&
                    memoApi.executeJson(R"({"type":"listMemoWindow","fromIndex":1,"aroundMeasureId":"x","limit":1})")["error"]["code"] == "InvalidArgument",
                    "memo window rejects invalid or conflicting starts");
            require(memoApi.executeJson(R"({"type":"listMemoWindow","dayStart":"not-a-date","dayEnd":"tomorrow","limit":1})")["error"]["code"] == "InvalidArgument",
                    "memo window rejects malformed date bounds");
            require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "reopen memo timestamp fixture");
            const auto legacy = "UPDATE measures SET created_at=NULL,updated_at=NULL WHERE id='" + fourth + "'";
            require(sqlite3_exec(db, legacy.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
                    "create legacy memo timestamps");
            sqlite3_close(db);
            const auto legacyWindow = memoApi.executeJson(R"({"type":"listMemoWindow","aroundMeasureId":")" + fourth + R"(","limit":1})");
            const auto legacyMeasure = memoApi.executeJson(R"({"type":"getMeasure","measureId":")" + fourth + R"("})");
            require(legacyWindow["measures"][0]["updatedAt"] == legacyMeasure["measure"]["updatedAt"] &&
                    legacyWindow["measures"][0]["id"].toString().toStdString() == fourth,
                    "legacy memo timestamps use the same UUID fallback as getMeasure");
            memoApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"insertMeasuresBefore","beforeMeasureId":")" + third + R"(","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
            page = memoApi.executeJson(R"({"type":"listMemoWindow","fromIndex":1,"limit":1})");
            require(static_cast<int>(page["measures"][0]["ordinal"]) == 4 &&
                    static_cast<int>(page["revision"]) == 4,
                    "memo ordinals and revision reflect score insertions");
        }
        std::filesystem::remove_all(directory);
    }
    {
        ScoreStream stream(":memory:", capabilities);
        FakePlayback playback;
        playback.state = "Stopped";
        ScoreCommands api(stream, capabilities, playback, nullptr, true);
        McpAdapter mcp(api);
        const auto call = [&](const std::string& operations, int revision) {
            const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":)" +
                std::to_string(revision) + R"(,"operations":)" + operations + "}}}");
            return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        };
        const auto first = call(R"([{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}])", 0);
        const auto tail = first["inserted"][0]["id"].toString().toStdString();
        playback.appended.clear();
        const auto result = call(R"([{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]},{"op":"insertMeasuresBefore","beforeMeasureId":")" +
            tail + R"(","measures":[{"timeSignature":"1/4","notes":[]}]},{"op":"deleteMeasureRange","firstMeasureId":")" +
            tail + R"(","measureCount":2},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}])", 1);
        require(static_cast<int>(result["revision"]) == 2 && result["inserted"].getArray()->size() == 2 &&
                playback.appended.size() == 1 &&
                playback.appended[0].measureId == result["inserted"][1]["id"].toString().toStdString(),
                "MCP notifies only the surviving append, not an inserted measure");
        const auto nextTail = result["inserted"][1]["id"].toString().toStdString();
        playback.appended.clear();
        const auto partial = call(R"([{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]},{"timeSignature":"2/4","notes":[]}]},{"op":"deleteMeasureRange","firstMeasureId":")" +
            nextTail + R"(","measureCount":2}])", 2);
        require(static_cast<int>(partial["revision"]) == 3 && partial["inserted"].getArray()->size() == 1 &&
                playback.appended.size() == 1 &&
                playback.appended[0].measureId == partial["inserted"][0]["id"].toString().toStdString(),
                "MCP notifies the surviving suffix of a partially deleted append");
        const auto finalTail = partial["inserted"][0]["id"].toString().toStdString();
        playback.appended.clear();
        const auto onlyInsertion = call(R"([{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]},{"op":"insertMeasuresBefore","beforeMeasureId":")" +
            finalTail + R"(","measures":[{"timeSignature":"1/4","notes":[]}]},{"op":"deleteMeasureRange","firstMeasureId":")" +
            finalTail + R"(","measureCount":2}])", 3);
        require(static_cast<int>(onlyInsertion["revision"]) == 4 &&
                onlyInsertion["inserted"].getArray()->size() == 1 && playback.appended.empty(),
                "MCP does not notify an insertion when all appended measures were deleted");
    }
    {
        ScoreStream stream(":memory:", capabilities);
        FakePlayback playback;
        playback.state = "Stopped";
        ScoreCommands api(stream, capabilities, playback, nullptr, true);
        const auto added = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]}]}]})");
        const auto first = added["inserted"][0]["id"].toString().toStdString();
        const auto deleted = added["inserted"][1]["id"].toString().toStdString();
        const auto last = added["inserted"][2]["id"].toString().toStdString();
        const auto result = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + deleted + R"(","measureCount":1}]})");
        require(static_cast<int>(result["revision"]) == 2 && result["deletedMeasureIds"][0] == juce::String(deleted),
                "deleting a measure returns its ID and a new revision");
        require(api.executeJson(R"({"type":"getMeasure","measureId":")" + deleted + R"("})")["error"]["code"] == "MeasureNotFound",
                "deleted measure cannot be fetched");
        const auto page = api.executeJson(R"({"type":"listMeasures","limit":10})");
        require(page["measures"].getArray()->size() == 2 &&
                page["measures"][0]["id"] == juce::String(first) &&
                page["measures"][1]["id"] == juce::String(last),
                "surviving measure IDs retain playback order");
    }
    {
        HummingbirdMidi converter(loadHummingbirdProfile(VERIFICATION_PROFILE_PATH));
        const auto caps = converter.capabilities();
        const auto directory = std::filesystem::path("score-delete-test-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(directory);
        const auto db = (directory / "score.db").string();
        std::string first, middle, last;
        {
            ScoreStream stream(db, caps);
            FakePlayback playback;
            playback.state = "Stopped";
            ScoreCommands api(stream, caps, playback, nullptr, true);
            api.setCandidateValidator([&](double bpm, const CandidateNext& next) {
                validateScoreSchedule(bpm, next, converter, caps, 48000);
            });
            auto call = [&](const std::string& command) { return api.executeJson(command); };
            const auto added = call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"3/2","kind":"singleNote","notation":"C4"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":"C4"}]}]}]})");
            require(static_cast<int>(added["revision"]) == 1, "create non-conflicting sustained score");
            first = added["inserted"][0]["id"].toString().toStdString();
            middle = added["inserted"][1]["id"].toString().toStdString();
            last = added["inserted"][2]["id"].toString().toStdString();
            const auto tempo = call(R"({"type":"updateTempoMap","expectedRevision":1,"defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" + middle + R"(","beatOffset":"0/1"},"bpm":100},{"position":{"measureId":")" + last + R"(","beatOffset":"0/1"},"bpm":110}],"deletePoints":[]})");
            require(static_cast<int>(tempo["revision"]) == 2, "set tempo points before deletion");
            stream.archiveBefore(last);
            const auto deletion = R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1}]})";
            require(call(deletion)["error"]["code"] == "PlaybackScheduleConflict", "deletion rejects new cross-boundary conflict");
            require(static_cast<int>(call(R"({"type":"getTempoMap"})")["revision"]) == 2 &&
                    call(R"({"type":"getMeasure","measureId":")" + middle + R"("})")["measure"]["id"] == juce::String(middle),
                    "conflicting deletion rolls back archive and tempo");
            const auto badTempo = call(R"({"type":"applyScoreTempoBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1}],"tempo":{"defaultBpm":99,"upsertPoints":[{"position":{"measureId":")" + middle + R"(","beatOffset":"0/1"},"bpm":90}],"deletePoints":[]}})");
            require(!badTempo["error"].isVoid(), "cannot reference deleted measure in new tempo point");
            for (const auto& state : {"Playing", "Paused", "WaitingForData"})
            {
                playback.state = state;
                require(call(deletion)["error"]["code"] == "PlaybackConflict", "non-stopped deletion is rejected");
            }
            playback.state = "Stopped";
            require(call(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1}]})")["error"]["code"] == "RevisionConflict",
                    "stale delete rejected");
            require(call(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + last + R"(","measureCount":2}]})")["error"]["code"] == "InvalidArgument",
                    "out-of-range delete rejected");
            require(call(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":0}]})")["error"]["code"] == "InvalidArgument",
                    "zero count rejected");
            require(call(R"({"type":"applyScoreBatch","expectedRevision":2,"memo":"no target","operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1}]})")["error"]["code"] == "MemoTargetUnavailable",
                    "deletion alone cannot receive a generation memo");
            const auto invalidCandidate = call(R"({"type":"applyScoreTempoBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1},{"op":"replaceMeasureRange","firstMeasureId":")" + last + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"0/1","kind":"singleNote","notation":"C4"}]}]}],"tempo":{"defaultBpm":90,"upsertPoints":[],"deletePoints":[]}})");
            require(!invalidCandidate["error"].isVoid() &&
                    static_cast<int>(call(R"({"type":"getTempoMap"})")["defaultBpm"]) == 120 &&
                    call(R"({"type":"getMeasure","measureId":")" + middle + R"("})")["measure"]["id"] == juce::String(middle),
                    "invalid final score rolls back deleted archive and tempo update");
            const auto invalidOrder = call(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1},{"op":"replaceMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[]}]}]})");
            require(invalidOrder["error"]["code"] == "MeasureNotFound" &&
                    call(R"({"type":"getMeasure","measureId":")" + middle + R"("})")["measure"]["id"] == juce::String(middle),
                    "operations resolve against preceding deletions and roll back on failure");
            McpAdapter mcp(api);
            const auto rpc = mcp.handleLine(R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"applyScoreTempoBatch","arguments":{"expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middle + R"(","measureCount":1},{"op":"replaceMeasureRange","firstMeasureId":")" + last + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[]}]}],"tempo":{"defaultBpm":99,"upsertPoints":[],"deletePoints":[]}}}})");
            const auto rpcResult = juce::JSON::parse(*rpc)["result"];
            const auto result = juce::JSON::parse(rpcResult["content"][0]["text"].toString());
            require(!static_cast<bool>(rpcResult["isError"]) && static_cast<int>(result["revision"]) == 3 &&
                    result["deletedMeasureIds"][0] == juce::String(middle), "MCP atomically deletes archived measure and repairs conflict");
            const auto remainingTempo = call(R"({"type":"getTempoMap"})");
            require(static_cast<int>(remainingTempo["defaultBpm"]) == 99 &&
                    remainingTempo["points"].getArray()->size() == 1 &&
                    remainingTempo["points"][0]["position"]["measureId"] == juce::String(last),
                    "tempo points follow surviving measures");
            require(call(R"({"type":"getMeasure","measureId":")" + first + R"("})")["measure"]["notes"][0]["duration"] == "3/2",
                    "note crossing deleted measures keeps its duration");
        }
        {
            ScoreStream reopened(db, caps);
            FakePlayback playback;
            playback.state = "Stopped";
            ScoreCommands api(reopened, caps, playback, nullptr, true);
            api.setCandidateValidator([&](double bpm, const CandidateNext& next) {
                validateScoreSchedule(bpm, next, converter, caps, 48000);
            });
            const auto list = api.executeJson(R"({"type":"listMeasures","limit":10})");
            require(list["measures"].getArray()->size() == 2 &&
                    list["measures"][0]["id"] == juce::String(first) &&
                    list["measures"][1]["id"] == juce::String(last) &&
                    api.executeJson(R"({"type":"getMeasure","measureId":")" + middle + R"("})")["error"]["code"] == "MeasureNotFound",
                    "deleted archived measure stays deleted after reload");
            const auto added = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})");
            require(static_cast<int>(added["revision"]) == 4 &&
                    added["inserted"][0]["id"] != juce::String(middle),
                    "new measures do not reuse a deleted ID after reload");
            const auto empty = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":4,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":3}]})");
            require(static_cast<int>(empty["revision"]) == 5 && empty["deletedMeasureIds"].getArray()->size() == 3 &&
                    api.executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty() &&
                    api.executeJson(R"({"type":"getTempoMap"})")["points"].getArray()->isEmpty(),
                    "all remaining archived and hot measures and tempo points can be deleted");
        }
        std::filesystem::remove_all(directory);
    }
    {
        HummingbirdMidi converter(loadHummingbirdProfile(VERIFICATION_PROFILE_PATH));
        const auto candidateCapabilities = converter.capabilities();
        ScoreStream candidateStream(":memory:", candidateCapabilities);
        FakePlayback candidatePlayback;
        ScoreCommands candidateApi(candidateStream, candidateCapabilities, candidatePlayback, nullptr, true);
        McpAdapter candidateMcp(candidateApi);
        const auto candidateInfo = candidateApi.executeJson(R"({"type":"getNotationCapabilities"})");
        require(candidateInfo["chordAllowedShapes"]["Gm"][0] == "shape2" &&
                candidateInfo["chordAllowedArticulations"]["Gm"].getArray() != nullptr,
                "private capabilities describe chord-specific restrictions");
        const auto response = candidateMcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"Gm","articulation":"arpeggioString5","shape":"shape2"},{"beatOffset":"1/1","duration":"1/1","kind":"playKey","notation":"mutedBrushNoise"}]}]}]}}})");
        const auto rpc = juce::JSON::parse(*response);
        const auto result = juce::JSON::parse(rpc["result"]["content"][0]["text"].toString());
        require(!static_cast<bool>(rpc["result"]["isError"]) && static_cast<int>(result["revision"]) == 1,
                "MCP accepts private chord and Play Key candidates");
        const auto id = result["inserted"][0]["id"].toString().toStdString();
        const auto stored = candidateStream.getMeasure(id);
        require(stored.data.notes.size() == 2 && stored.data.notes[0].shape == "shape2" &&
                converter.convert(stored.data.notes[0])[8].number == 53 &&
                converter.convert(stored.data.notes[1])[0].number == 33,
                "candidate score survives storage and converts to its configured MIDI keys");
        const auto rejected = candidateApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"Am","articulation":"strumDown"}]}]}]})");
        require(rejected["error"]["code"] == "InvalidScore" && candidateStream.revision() == 1,
                "unidentified chord is rejected atomically");
        const auto badShape = candidateApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"Gm","articulation":"strumDown","shape":"shape1"}]}]}]})");
        require(badShape["error"]["code"] == "InvalidScore" && candidateStream.revision() == 1,
                "unsupported chord and shape are rejected atomically");
    }
    {
        ScoreStream compactStream(":memory:", capabilities);
        FakePlayback compactPlayback;
        ScoreCommands compactApi(compactStream, capabilities, compactPlayback, nullptr, true);
        const auto result = compactApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4"}]}]}]})");
        require(static_cast<int>(result["revision"]) == 1, "single notes need no redundant articulation");
        const auto id = result["inserted"][0]["id"].toString().toStdString();
        const auto note = compactApi.executeJson(R"({"type":"getMeasure","measureId":")" + id + R"("})")["measure"]["notes"][0];
        require(note["notation"] == "C4" && note["articulation"].isVoid(),
                "single-note retrieval uses the compact format");
    }
    {
        std::string yaml = R"(
schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: 1
  velocity: 100
  stageGapMs: 50
  chordStageGapMs: 10
  singleNoteMappings: {}
  chordShapeKeys: {shape1: 19, shape2: 20}
  strumKeys: {fullDown: 25}
  controllers: {autoSustain: 54}
  controllerValues: {autoSustainOff: 127}
notationMappings:
  chords: {C: major}
logicalActions:
  singleNote:
    instrumentSelection: {method: instrumentSelectKey, midiNote: 17}
  major:
    chordSelection: {method: instrumentSelectKey, midiNotes: [18]}
    shapeSelection: {method: keySwitch, midiNote: 19}
articulations:
  normal: {trigger: normalKey}
  strumDown: {triggerKey: fullDown}
)";
        const auto profile = parseHummingbirdProfile(yaml);
        HummingbirdMidi converter(profile);
        const auto shapeCapabilities = converter.capabilities();
        ScoreStream shapeStream(":memory:", shapeCapabilities);
        FakePlayback shapePlayback;
        ScoreCommands shapeApi(shapeStream, shapeCapabilities, shapePlayback, nullptr, true);
        const auto result = shapeApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumDown","shape":"shape2"}]}]}]})");
        require(static_cast<int>(result["revision"]) == 1, "configured shape is accepted");
        const auto id = result["inserted"][0]["id"].toString().toStdString();
        const auto note = shapeApi.executeJson(R"({"type":"getMeasure","measureId":")" + id + R"("})")["measure"]["notes"][0];
        require(note["shape"] == "shape2", "configured shape survives score storage");
        const auto actions = converter.convert(shapeStream.getMeasure(id).data.notes[0]);
        require(actions[2].number == 20 && actions[2].role == MidiRole::shape,
                "configured shape selects its MIDI key");
        auto defaultNote = shapeStream.getMeasure(id).data.notes[0];
        defaultNote.shape.reset();
        require(converter.convert(defaultNote)[2].number == 19,
                "omitted shape preserves the original chord action");
        const auto badShape = shapeApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumDown","shape":"shape3"}]}]}]})");
        require(badShape["error"]["code"] == "InvalidScore",
                "unconfigured shapes are rejected");
        const auto publicCaps = shapeApi.executeJson(R"({"type":"getNotationCapabilities"})");
        require(publicCaps["playKeys"].getArray()->isEmpty(),
                "profile without Play Key mappings exposes none");
        auto restrictedYaml = yaml;
        restrictedYaml.replace(restrictedYaml.find("strumKeys: {fullDown: 25}"), 25,
                               "strumKeys: {fullDown: 25, fullUp: 26}");
        restrictedYaml += "  strumUp: {triggerKey: fullUp}\n"
                          "chordAllowedShapeArticulations:\n"
                          "  C:\n"
                          "    shape1: [strumDown, strumUp]\n"
                          "    shape2: [strumDown]\n";
        HummingbirdMidi restrictedConverter(parseHummingbirdProfile(restrictedYaml));
        const auto restrictedCapabilities = restrictedConverter.capabilities();
        ScoreStream restrictedStream(":memory:", restrictedCapabilities);
        FakePlayback restrictedPlayback;
        ScoreCommands restrictedApi(restrictedStream, restrictedCapabilities, restrictedPlayback, nullptr, true);
        McpAdapter restrictedMcp(restrictedApi);
        const auto info = restrictedApi.executeJson(R"({"type":"getNotationCapabilities"})");
        const auto shape2Articulations = info["chordAllowedShapeArticulations"]["C"]["shape2"];
        require(info["chordDefaultShapes"]["C"] == "shape1" &&
                shape2Articulations.getArray() && shape2Articulations.getArray()->size() == 1,
                "capabilities expose the default and exact shape-specific articulations");
        const auto refused = restrictedMcp.handleLine(R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumUp","shape":"shape2"}]}]}]}}})");
        require(static_cast<bool>(juce::JSON::parse(*refused)["result"]["isError"]) &&
                restrictedStream.revision() == 0,
                "MCP rejects an excluded shape and articulation combination atomically");
        require(shapeApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise"}]}]}]})")["error"]["code"] == "InvalidScore",
                "unconfigured Play Key is rejected");
        yaml.insert(yaml.find("  chordShapeKeys:"), "  playKeyMappings: {noise: 29}\n");
        const auto privateProfile = parseHummingbirdProfile(yaml);
        HummingbirdMidi privateConverter(privateProfile);
        const auto privateCapabilities = privateConverter.capabilities();
        ScoreStream privateStream(":memory:", privateCapabilities);
        FakePlayback privatePlayback;
        ScoreCommands privateApi(privateStream, privateCapabilities, privatePlayback, nullptr, true);
        const auto added = privateApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise","velocity":80}]}]}]})");
        require(static_cast<int>(added["revision"]) == 1, "private Play Key is accepted");
        const auto playId = added["inserted"][0]["id"].toString().toStdString();
        const auto play = privateApi.executeJson(R"({"type":"getMeasure","measureId":")" + playId + R"("})")["measure"]["notes"][0];
        require(play["notation"] == "noise" && play["articulation"].isVoid(),
                "Play Key survives score storage without an articulation");
        const auto playActions = privateConverter.convert(privateStream.getMeasure(playId).data.notes[0]);
        require(playActions.size() == 2 && playActions[0].number == 29 &&
                playActions[0].value == 80 && playActions[0].message == MidiMessage::noteOn &&
                playActions[1].number == 29 && playActions[1].anchor == MidiAnchor::end,
                "Play Key directly plays its configured MIDI key");
        require(privateApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise","articulation":"normal"}]}]}]})")["error"]["code"] == "InvalidArgument",
                "Play Key rejects unrelated articulation");
    }
    {
        ScoreStream repairStream(":memory:", capabilities);
        FakePlayback repairPlayback;
        ScoreCommands repairApi(repairStream, capabilities, repairPlayback, nullptr, true);
        auto callRepair = [&](const std::string& command) { return repairApi.executeJson(command); };
        auto initial = callRepair(R"({"type":"applyScoreBatch","expectedRevision":0,"memo":"old","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
        const auto repairId = initial["inserted"][0]["id"].toString().toStdString();
        callRepair(R"({"type":"updateTempoMap","expectedRevision":1,"defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" + repairId + R"(","beatOffset":"3/1"},"bpm":100}],"deletePoints":[]})");
        auto repaired = callRepair(R"({"type":"applyScoreTempoBatch","expectedRevision":2,"memo":"repair","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + repairId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"2/4","notes":[]}]}],"tempo":{"defaultBpm":90,"upsertPoints":[{"position":{"measureId":")" + repairId + R"(","beatOffset":"1/1"},"bpm":110}],"deletePoints":[{"measureId":")" + repairId + R"(","beatOffset":"3/1"}]}})");
        require(static_cast<int>(repaired["revision"]) == 3, "combined edit repairs score and tempo in one revision");
        const auto measure = callRepair(R"({"type":"getMeasure","measureId":")" + repairId + R"("})");
        const auto tempo = callRepair(R"({"type":"getTempoMap"})");
        require(measure["measure"]["timeSignature"] == "2/4" && measure["measure"]["memo"] == "repair" &&
                static_cast<int>(tempo["revision"]) == 3 && static_cast<int>(tempo["defaultBpm"]) == 90 &&
                tempo["points"].getArray()->size() == 1 && tempo["points"][0]["position"]["beatOffset"] == "1/1",
                "combined repair exposes final score, memo and tempo");
        const auto command = [&](const char* revision, const char* signature, const char* bpm, const char* offset) {
            return std::string(R"({"type":"applyScoreTempoBatch","expectedRevision":)") + revision +
                R"(,"memo":"must rollback","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
                repairId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":")" + signature +
                R"(","notes":[]}]}],"tempo":{"defaultBpm":)" + bpm +
                R"(,"upsertPoints":[{"position":{"measureId":")" + repairId + R"(","beatOffset":")" +
                offset + R"("},"bpm":100}],"deletePoints":[]}})";
        };
        require(callRepair(command("2", "3/4", "80", "1/1"))["error"]["code"] == "RevisionConflict",
                "combined edit rejects stale revision");
        require(callRepair(command("3", "3/4", "0", "1/1"))["error"]["code"] == "InvalidTempo",
                "combined edit rejects invalid tempo");
        require(callRepair(command("3", "3/4", "80", "4/1"))["error"]["code"] == "InvalidPosition",
                "combined edit rejects invalid tempo position");
        require(callRepair(command("3", "0/4", "80", "1/1"))["error"].getDynamicObject() != nullptr,
                "combined edit rejects invalid score");
        const auto invalidNote = callRepair(R"({"type":"applyScoreTempoBatch","expectedRevision":3,"memo":"invalid","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + repairId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"2/4","notes":[{"beatOffset":"0/1","duration":"0/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}],"tempo":{"defaultBpm":80,"upsertPoints":[],"deletePoints":[]}})");
        require(invalidNote["error"]["code"] == "InvalidScore", "combined edit rejects invalid notes");
        require(callRepair(R"({"type":"applyScoreTempoBatch","requestId":"x","expectedRevision":3,"operations":[],"tempo":{"defaultBpm":90,"upsertPoints":[],"deletePoints":[]}})")["error"]["code"] == "InvalidArgument",
                "combined payload rejects requestId");
        repairPlayback.guard = {repairId, true};
        repairPlayback.next = {repairId, "1/1"};
        require(callRepair(command("3", "3/4", "90", "1/1"))["error"]["code"] == "PlaybackConflict",
                "combined edit rejects started measures");
        require(callRepair(R"({"type":"applyScoreTempoBatch","expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}],"tempo":{"defaultBpm":90,"upsertPoints":[{"position":{"measureId":")" + repairId + R"(","beatOffset":"0/1"},"bpm":100}],"deletePoints":[]}})")["error"]["code"] == "PlaybackConflict",
                "combined edit rejects rendered tempo positions");
        repairPlayback.guard = {};
        const auto unchanged = callRepair(R"({"type":"getMeasure","measureId":")" + repairId + R"("})");
        const auto unchangedTempo = callRepair(R"({"type":"getTempoMap"})");
        require(unchanged["measure"]["timeSignature"] == "2/4" && unchanged["measure"]["memo"] == "repair" &&
                static_cast<int>(unchangedTempo["revision"]) == 3 &&
                static_cast<int>(unchangedTempo["defaultBpm"]) == 90 &&
                unchangedTempo["points"].getArray()->size() == 1,
                "rejected combined edits roll back score, tempo, memo and revision");
        McpAdapter repairMcp(repairApi);
        auto rpcAnswer = repairMcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreTempoBatch","arguments":{"expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}],"tempo":{"defaultBpm":95,"upsertPoints":[],"deletePoints":[]}}}})");
        const auto rpcResult = juce::JSON::parse(*rpcAnswer);
        const auto rpcPayload = juce::JSON::parse(rpcResult["result"]["content"][0]["text"].toString());
        require(!static_cast<bool>(rpcResult["result"]["isError"]) &&
                static_cast<int>(rpcPayload["revision"]) == 4 && rpcPayload["inserted"].getArray()->size() == 1 &&
                static_cast<int>(callRepair(R"({"type":"getTempoMap"})")["defaultBpm"]) == 95,
                "MCP applies both components and returns one revision");
    }
    {
        StorageOptions options;
        options.maxHotBytes = 1;
        ScoreStream limited(":memory:", capabilities, options);
        FakePlayback limitedPlayback;
        ScoreCommands limitedApi(limited, capabilities, limitedPlayback, nullptr, true);
        const auto failure = limitedApi.executeJson(R"({"type":"applyScoreTempoBatch","expectedRevision":0,"memo":"not saved","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}],"tempo":{"defaultBpm":95,"upsertPoints":[],"deletePoints":[]}})");
        const auto score = limitedApi.executeJson(R"({"type":"listMeasures","limit":10})");
        const auto tempo = limitedApi.executeJson(R"({"type":"getTempoMap"})");
        require(failure["error"]["code"] == "StorageLimitReached" &&
                score["measures"].getArray()->isEmpty() && static_cast<int>(tempo["revision"]) == 0 &&
                static_cast<int>(tempo["defaultBpm"]) != 95,
                "storage failure rolls back both components and memo");
    }
    {
        ScoreStream staged(":memory:", capabilities);
        FakePlayback stagedPlayback;
        ScoreCommands stagedApi(staged, capabilities, stagedPlayback, nullptr, true);
        const auto initial = stagedApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
        const auto id = initial["inserted"][0]["id"].toString().toStdString();
        const auto result = stagedApi.executeJson(R"({"type":"applyScoreTempoBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + id + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"0/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]},{"op":"replaceMeasureRange","firstMeasureId":")" + id + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"3/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal"}]}]}],"tempo":{"defaultBpm":90,"upsertPoints":[],"deletePoints":[]}})");
        require(static_cast<int>(result["revision"]) == 2 &&
                stagedApi.executeJson(R"({"type":"getMeasure","measureId":")" + id + R"("})")["measure"]["notes"][0]["duration"] == "1/1",
                "combined edit validates final notes instead of intermediate replacements");
    }
    ScoreStream stream(":memory:", capabilities);
    FakePlayback playback;
    ScoreCommands api(stream, capabilities, playback, nullptr, true);
    auto call = [&](const std::string& command) { return api.executeJson(command); };
    auto result = call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"5/1","kind":"singleNote","notation":"C4","articulation":"normal","velocity":1.0},{"beatOffset":"1/2","duration":"1/2","kind":"chord","notation":"C","articulation":"strumDown","velocity":127.0},{"beatOffset":"1/1","duration":"1/2","kind":"chord","notation":"C","articulation":"strumDown"}]}]}]})");
    require(static_cast<int>(result["revision"]) == 1 && result["inserted"].isArray(), "append JSON");
    const auto id = (*result["inserted"].getArray())[0]["id"].toString().toStdString();
    const auto createdAt = (*result["inserted"].getArray())[0]["createdAt"].toString();
    const auto updatedAt = (*result["inserted"].getArray())[0]["updatedAt"].toString();
    require(!id.empty() && playback.changes == 1, "insert ID and publication notification");
    require(!createdAt.isEmpty() && updatedAt == createdAt, "insert response includes measure timestamps");
    const auto reportedCapabilities = call(R"({"type":"getNotationCapabilities"})");
    require(reportedCapabilities["chords"][0] == "C" &&
            reportedCapabilities["articulations"][0] == "normal" &&
            reportedCapabilities["articulations"][1] == "strumDown",
            "public capabilities expose only configured chord and strum values");
    result = call(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"Am","articulation":"strumDown"}]}]}]})");
    require(result["error"]["code"] == "InvalidScore" && stream.revision() == 1,
            "unconfigured chord is rejected without changing the score");
    result = call(R"({"type":"applyScoreBatch","expectedRevision":1,"requestId":"x","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}] } ]})");
    require(result["error"]["code"] == "InvalidArgument" && stream.revision() == 1,
            "score payload rejects requestId");
    result = call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(result["error"]["code"] == "RevisionConflict", "shared revision check");
    result = call(R"({"type":"getMeasure","measureId":")" + id + R"(","requestId":"x"})");
    require(result["error"]["code"] == "InvalidArgument", "requestId not allowed in payload");
    result = call(R"({"type":"getMeasure","measureId":")" + id + R"("})");
    require(result["measure"]["notes"][0]["duration"] == "5/1" &&
            static_cast<int>(result["measure"]["notes"][0]["velocity"]) == 1 &&
            static_cast<int>(result["measure"]["notes"][1]["velocity"]) == 127 &&
            !result["measure"]["notes"][2].getDynamicObject()->hasProperty("velocity") &&
            result["measure"]["createdAt"] == createdAt && result["measure"]["updatedAt"] == updatedAt,
            "getMeasure returns optional event velocity and timestamp fields");
    result = call(R"({"type":"listMeasures","limit":10})");
    require(result["measures"].isArray() &&
            (*result["measures"].getArray())[0]["createdAt"] == createdAt &&
            (*result["measures"].getArray())[0]["updatedAt"] == updatedAt,
            "listMeasures response includes measure timestamps");
    {
        ScoreStream ranged(":memory:", capabilities);
        FakePlayback rangePlayback;
        rangePlayback.state = "Stopped";
        ScoreCommands rangeApi(ranged, capabilities, rangePlayback, nullptr, true);
        auto added = rangeApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]}]}]})");
        const auto middleKey = added["inserted"][1]["orderKey"].toString().toStdString();
        const auto middleId = added["inserted"][1]["id"].toString().toStdString();
        auto before = rangeApi.executeJson(R"({"type":"listMeasures","beforeOrderKey":")" + middleKey + R"(","limit":1})");
        require(before["measures"].isArray() && static_cast<int>(before["measures"][0]["ordinal"]) == 1,
                "backward range is exclusive and uses global ordinals");
        auto after = rangeApi.executeJson(R"({"type":"listMeasures","afterOrderKey":")" + middleKey + R"(","limit":1})");
        require(after["measures"].isArray() && static_cast<int>(after["measures"][0]["ordinal"]) == 3,
                "forward range returns global ordinal");
        rangeApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"insertMeasuresBefore","beforeMeasureId":")" + middleId + R"(","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
        after = rangeApi.executeJson(R"({"type":"listMeasures","afterOrderKey":")" + middleKey + R"(","limit":1})");
        require(static_cast<int>(after["measures"][0]["ordinal"]) == 4,
                "insertion renumbers following measures");
        const auto lastKey = added["inserted"][2]["orderKey"].toString().toStdString();
        const auto firstKey = added["inserted"][0]["orderKey"].toString().toStdString();
        const auto atStart = rangeApi.executeJson(R"({"type":"listMeasures","beforeOrderKey":")" + firstKey + R"(","limit":3})");
        const auto atEnd = rangeApi.executeJson(R"({"type":"listMeasures","afterOrderKey":")" + lastKey + R"(","limit":3})");
        require(atStart["measures"].isArray() && atStart["measures"].getArray()->isEmpty() &&
                atEnd["measures"].isArray() && atEnd["measures"].getArray()->isEmpty(),
                "range boundaries return empty pages");
        before = rangeApi.executeJson(R"({"type":"listMeasures","beforeOrderKey":")" + lastKey + R"(","limit":1})");
        require(before["measures"][0]["id"].toString().toStdString() == middleId &&
                static_cast<int>(before["measures"][0]["ordinal"]) == 3 &&
                before["nextCursor"] == before["measures"][0]["orderKey"],
                "backward cursor identifies the earliest returned measure");
        const auto previousKey = before["nextCursor"].toString().toStdString();
        before = rangeApi.executeJson(R"({"type":"listMeasures","beforeOrderKey":")" + previousKey + R"(","limit":2})");
        require(before["measures"].getArray()->size() == 2 &&
                static_cast<int>(before["measures"][0]["ordinal"]) == 1 &&
                static_cast<int>(before["measures"][1]["ordinal"]) == 2,
                "backward pages stay in score order without overlap");
        const auto jump = rangeApi.executeJson(R"({"type":"listMeasures","fromOrdinal":3,"limit":1})");
        require(jump["measures"].isArray() && jump["measures"][0]["id"].toString().toStdString() == middleId &&
                static_cast<int>(jump["measures"][0]["ordinal"]) == 3,
                "ordinal jump starts at the requested complete-score position");
        const auto invalidJump = rangeApi.executeJson(R"({"type":"listMeasures","fromOrdinal":0,"limit":1})");
        require(invalidJump["error"]["code"] == "InvalidArgument", "ordinal jump rejects zero");
        const auto summaries = rangeApi.executeJson(R"({"type":"listMeasures","summaryOnly":true,"limit":1})");
        require(summaries["measures"].isArray() &&
                static_cast<int>(summaries["measures"][0]["ordinal"]) == 1 &&
                !summaries["measures"][0].getDynamicObject()->hasProperty("notes") &&
                !summaries["measures"][0].getDynamicObject()->hasProperty("timeSignature"),
                "score summaries do not return note details");
        const auto invalid = rangeApi.executeJson(R"({"type":"listMeasures","beforeOrderKey":")" + lastKey + R"(","afterOrderKey":")" + middleKey + R"(","limit":1})");
        require(invalid["error"]["code"] == "InvalidArgument", "opposing cursors are rejected");
        rangeApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + middleId + R"(","measureCount":1}]})");
        after = rangeApi.executeJson(R"({"type":"listMeasures","afterOrderKey":")" + middleKey + R"(","limit":1})");
        require(static_cast<int>(after["measures"][0]["ordinal"]) == 3 &&
                static_cast<int>(after["revision"]) == 3 &&
                static_cast<int>(after["totalCount"]) == 3,
                "deletion renumbers measures and returns a coherent revision and count");
    }
    {
        ScoreStream sustained(":memory:", capabilities);
        FakePlayback stopped;
        stopped.state = "Stopped";
        ScoreCommands scoreApi(sustained, capabilities, stopped, nullptr, true);
        const auto added = scoreApi.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"12/1","kind":"singleNote","notation":"C4"}]},{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]}]}]})");
        const auto third = added["inserted"][2]["id"].toString().toStdString();
        const auto continuation = scoreApi.executeJson(R"({"type":"getScoreContinuations","measureId":")" + third + R"("})");
        require(continuation["notes"].isArray() && continuation["notes"].getArray()->size() == 1 &&
                continuation["notes"][0]["duration"] == "4/1" &&
                continuation["notes"][0]["beatOffset"] == "0/1" &&
                static_cast<int>(continuation["revision"]) == 1,
                "range boundary carries notes that began in evicted measures");
    }
    for (const auto* velocity : {"0", "128", "1.5"})
    {
        const auto payload = std::string(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal","velocity":)") +
            velocity + R"(}]}]}]})";
        const auto invalid = call(payload);
        require(invalid["error"]["code"] == "InvalidArgument" && stream.revision() == 1,
                "event velocity outside integer range is rejected without writing");
    }
    result = call(R"({"type":"updateTempoMap","defaultBpm":96,"upsertPoints":[{"position":{"measureId":")" + id + R"(","beatOffset":"1/2"},"bpm":120}],"deletePoints":[],"expectedRevision":1})");
    require(static_cast<int>(result["revision"]) == 2, "tempo update JSON");
    result = call(R"({"type":"updateTempoMap","defaultBpm":96,"upsertPoints":[],"deletePoints":[],"expectedRevision":2,"requestId":"x"})");
    require(result["error"]["code"] == "InvalidArgument" && stream.revision() == 2,
            "tempo-map payload rejects requestId");
    playback.next = {id, "1/1"};
    result = call(R"({"type":"setPlaybackTempo","bpm":100,"expectedRevision":2})");
    require(static_cast<int>(result["revision"]) == 2 && result["position"]["beatOffset"] == "1/1", "tempo uses next unrendered position without changing score revision");
    result = call(R"({"type":"setPlaybackTempo","bpm":100,"expectedRevision":2,"requestId":"x"})");
    require(result["error"]["code"] == "InvalidArgument" && stream.revision() == 2, "tempo payload rejects requestId");
    result = call(R"({"type":"startPlayback","position":{"measureId":")" + id + R"(","beatOffset":"4/1"}})");
    require(result["error"]["code"] == "InvalidPosition", "invalid playback start rejected");
    result = call(R"({"type":"startPlayback","position":{"measureId":")" + id + R"(","beatOffset":"1/1"}})");
    require(playback.started.measureId == id, "playback boundary receives valid position");
    result = call(R"({"type":"getPlaybackStatus"})");
    require(result["state"] == "WaitingForData" && static_cast<int>(result["revision"]) == 2, "playback status revision");
    call(R"({"type":"pausePlayback"})");
    call(R"({"type":"resumePlayback"})");
    call(R"({"type":"stopPlayback"})");
    call(R"({"type":"skipPlayback","direction":"next","measureCount":4})");
    require(playback.pauses == 1 && playback.resumes == 1 && playback.stops == 1 &&
            playback.skipDirection == SkipDirection::next && playback.skipCount == 4 &&
            stream.revision() == 2, "playback commands preserve score revision");
    result = call(R"({"type":"skipPlayback","direction":"next","measureCount":2})");
    require(result["error"]["code"] == "InvalidArgument" && playback.skipCount == 4, "invalid skip rejected");
    result = call(R"({"type":"pausePlayback","requestId":"x"})");
    require(result["error"]["code"] == "InvalidArgument" && playback.pauses == 1, "pause rejects requestId");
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
    const auto toolsResponse = juce::JSON::parse(*answer);
    const auto listedTools = toolsResponse["result"]["tools"].getArray();
    const auto combinedTool = std::find_if(listedTools->begin(), listedTools->end(), [](const auto& tool) {
        return tool["name"] == "applyScoreTempoBatch";
    });
    require(combinedTool != listedTools->end() &&
            !static_cast<bool>((*combinedTool)["inputSchema"]["additionalProperties"]) &&
            (*combinedTool)["inputSchema"]["properties"]["tempo"]["type"] == "object",
            "MCP lists strict combined edit schema");
    const auto applyTool = std::find_if(listedTools->begin(), listedTools->end(), [](const auto& tool) {
        return tool["name"] == "applyScoreBatch";
    });
    require(applyTool != listedTools->end(), "MCP applyScoreBatch tool is listed");
    const auto velocitySchema = (*applyTool)["inputSchema"]["$defs"]["measure"]["properties"]
        ["notes"]["items"]["properties"]["velocity"];
    require(velocitySchema["type"] == "integer" &&
            static_cast<int>(velocitySchema["minimum"]) == 1 &&
            static_cast<int>(velocitySchema["maximum"]) == 127,
            "MCP schema constrains optional event velocity");
    const auto connectedBySchema = (*applyTool)["inputSchema"]["$defs"]["measure"]["properties"]
        ["notes"]["items"]["properties"]["connectedBy"]["enum"];
    require(connectedBySchema.isArray() && connectedBySchema.getArray()->size() == 3,
            "MCP input schema accepts only the three legacy connection values");
    const auto requiredFields = (*applyTool)["inputSchema"]["$defs"]["measure"]["properties"]
        ["notes"]["items"]["required"].getArray();
    require(std::none_of(requiredFields->begin(), requiredFields->end(), [](const auto& field) {
        return field == "velocity";
    }), "MCP event velocity remains optional");
    for (const auto* tool : {&*applyTool, &*combinedTool})
    {
        const auto schema = (*tool)["inputSchema"]["$defs"]["measure"]["properties"]["notes"]["items"];
        const auto kinds = schema["properties"]["kind"]["enum"].getArray();
        const auto fields = schema["required"].getArray();
        require(kinds && std::any_of(kinds->begin(), kinds->end(), [](const auto& item) {
            return item == "playKey";
        }) && std::any_of(kinds->begin(), kinds->end(), [](const auto& item) {
            return item == "fx";
        }) && fields && std::none_of(fields->begin(), fields->end(), [](const auto& item) {
            return item == "articulation";
        }) && schema["properties"]["shape"]["type"] == "string" &&
              schema["oneOf"].isArray() && schema["oneOf"].getArray()->size() == 4,
                "MCP advertises kind-specific score events");
        const auto fxVariant = std::find_if(schema["oneOf"].getArray()->begin(),
            schema["oneOf"].getArray()->end(), [](const auto& item) {
                return item["properties"]["kind"]["const"] == "fx";
            });
        require(fxVariant != schema["oneOf"].getArray()->end() &&
                (*fxVariant)["properties"]["notation"]["pattern"] == "^[0-9]+$" &&
                (*fxVariant)["properties"]["articulation"]["enum"].isArray() &&
                (*fxVariant)["not"]["required"][0] == "shape",
                "MCP requires numeric FX notation and forbids chord shape");
    }
    const auto memoSchema = (*applyTool)["inputSchema"]["properties"]["memo"];
    const auto applyRequired = (*applyTool)["inputSchema"]["required"].getArray();
    require(memoSchema["type"] == "string" &&
            std::none_of(applyRequired->begin(), applyRequired->end(), [](const auto& field) {
                return field == "memo";
            }), "MCP generation memo is optional Markdown text");
    answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"skipPlayback","arguments":{"direction":"previous","measureCount":8}}})");
    require(answer && !static_cast<bool>(juce::JSON::parse(*answer)["result"]["isError"]) &&
            playback.skipDirection == SkipDirection::previous && playback.skipCount == 8,
            "MCP and JSON share skip behavior");
    answer = mcp.handleLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":2,"memo":"MCP prompt and concise outcome","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C4","articulation":"normal","velocity":83},{"beatOffset":"1/1","duration":"1/2","kind":"chord","notation":"C","articulation":"strumDown"}]}]}]}}})");
    auto rpc = juce::JSON::parse(*answer);
    require(!static_cast<bool>(rpc["result"]["isError"]) &&
            static_cast<int>(juce::JSON::parse(rpc["result"]["content"][0]["text"].toString())
                ["inserted"][0]["notes"][0]["velocity"]) == 83 &&
            juce::JSON::parse(rpc["result"]["content"][0]["text"].toString())
                ["inserted"][0]["memo"] == "MCP prompt and concise outcome" &&
            juce::JSON::parse(rpc["result"]["content"][0]["text"].toString())
                ["inserted"][0]["notes"][1]["notation"] == "C",
            "MCP writes and returns chord notation, velocity, and generation memo");

    ScoreStream memoStream(":memory:", capabilities);
    FakePlayback memoPlayback;
    ScoreCommands memoApi(memoStream, capabilities, memoPlayback, nullptr, true);
    auto memoCall = [&](const std::string& command) { return memoApi.executeJson(command); };
    auto memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":0,"memo":"Initial prompt and concise result","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}] }]})");
    require(memoResult["inserted"][0]["memo"] == "Initial prompt and concise result",
            "append stores memo on its first affected measure");
    const auto memoId = memoResult["inserted"][0]["id"].toString().toStdString();
    const auto initialUpdatedAt = memoResult["inserted"][0]["updatedAt"].toString();
    memoResult = memoCall(R"({"type":"getMeasure","measureId":")" + memoId + R"("})");
    require(memoResult["measure"]["memo"] == "Initial prompt and concise result",
            "getMeasure reads the saved memo");
    memoResult = memoCall(R"({"type":"listMeasures","limit":10})");
    require((*memoResult["measures"].getArray())[0]["memo"] == "Initial prompt and concise result",
            "listMeasures reads the saved memo");

    memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":0,"memo":"stale","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}] }]})");
    require(memoResult["error"]["code"] == "RevisionConflict" && memoStream.revision() == 1 &&
            memoStream.getMeasure(memoId).memo == "Initial prompt and concise result",
            "stale memo write leaves score and memo unchanged");

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":1,"memo":"Updated prompt and concise result","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        memoId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(static_cast<int>(memoResult["revision"]) == 2, "replacement updates memo in the shared revision");
    memoResult = memoCall(R"({"type":"getMeasure","measureId":")" + memoId + R"("})");
    const auto replacedUpdatedAt = memoResult["measure"]["updatedAt"].toString();
    require(memoResult["measure"]["memo"] == "Updated prompt and concise result" &&
            replacedUpdatedAt != initialUpdatedAt, "memo replacement updates measure timestamp");

    memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        memoId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"3/4","notes":[]}]}]})");
    memoResult = memoCall(R"({"type":"getMeasure","measureId":")" + memoId + R"("})");
    require(memoResult["measure"]["memo"] == "Updated prompt and concise result",
            "omitting memo preserves its current value");

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":3,"memo":"","operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        memoId + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"3/4","notes":[]}]}]})");
    memoResult = memoCall(R"({"type":"getMeasure","measureId":")" + memoId + R"("})");
    require(!memoResult["measure"].getDynamicObject()->hasProperty("memo") &&
            memoResult["measure"]["updatedAt"] != replacedUpdatedAt,
            "empty memo clears the value and updates its timestamp");

    memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":4,"memo":"orphan","operations":[{"op":"appendMeasures","measures":[]}]})");
    require(memoResult["error"]["code"] == "MemoTargetUnavailable" && memoStream.revision() == 4,
            "memo without an affected measure is rejected atomically");
    memoResult = memoCall(
        R"({"type":"applyScoreBatch","expectedRevision":4,"memo":null,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(memoResult["error"]["code"] == "InvalidArgument" && memoStream.revision() == 4,
            "memo must be a string and invalid input does not write");

    {
        ScoreStream wsStream(":memory:", capabilities);
        FakePlayback wsPlayback;
        wsPlayback.state = "Stopped";
        ScoreCommands wsApi(wsStream, capabilities, wsPlayback, nullptr, true);
        const auto port = ix::getFreePort();
        LocalApi server(wsApi, port);
        require(port > 0 && server.start(), "bind combined-edit websocket");
        ix::WebSocket client;
        std::mutex mutex;
        std::condition_variable cv;
        bool opened = false, received = false;
        std::string reply;
        client.setUrl("ws://127.0.0.1:" + std::to_string(port));
        client.setExtraHeaders({{"Origin", "http://localhost:5173"}});
        client.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
            std::lock_guard lock(mutex);
            if (message->type == ix::WebSocketMessageType::Open) opened = true;
            if (message->type == ix::WebSocketMessageType::Message) { reply = message->str; received = true; }
            cv.notify_all();
        });
        client.start();
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return opened; }), "combined websocket connection");
        }
        client.sendText(R"({"type":"applyScoreTempoBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]},{"timeSignature":"3/4","notes":[]}]}],"tempo":{"defaultBpm":88,"upsertPoints":[],"deletePoints":[]}})");
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return received; }), "combined websocket response");
        }
        const auto response = juce::JSON::parse(reply);
        require(static_cast<int>(response["revision"]) == 1 && response["inserted"].getArray()->size() == 2 &&
                static_cast<int>(wsApi.executeJson(R"({"type":"getTempoMap"})")["defaultBpm"]) == 88,
                "websocket commits multiple measures and tempo atomically");
        const auto firstId = response["inserted"][0]["id"].toString().toStdString();
        {
            std::lock_guard lock(mutex);
            received = false;
        }
        client.sendText(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + firstId + R"(","measureCount":1}]})");
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return received; }), "websocket deletion response");
        }
        const auto deletion = juce::JSON::parse(reply);
        require(static_cast<int>(deletion["revision"]) == 2 && deletion["deletedMeasureIds"][0] == juce::String(firstId) &&
                wsApi.executeJson(R"({"type":"getMeasure","measureId":")" + firstId + R"("})")["error"]["code"] == "MeasureNotFound",
                "websocket deletes a measure through the shared command");
        client.stop();
    }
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
        client.setExtraHeaders({{"Origin", "http://localhost:5173"}});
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
        require(static_cast<int>(juce::JSON::parse(reply)["revision"]) == 3, "MCP and websocket share stream");
        client.stop();

        ix::WebSocket untrusted;
        bool badOpened = false, badFinished = false;
        std::string badReply;
        untrusted.setUrl("ws://127.0.0.1:" + std::to_string(port));
        untrusted.setExtraHeaders({{"Origin", "https://untrusted.invalid"}});
        untrusted.disableAutomaticReconnection();
        untrusted.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
            std::lock_guard lock(mutex);
            if (message->type == ix::WebSocketMessageType::Open) badOpened = true;
            if (message->type == ix::WebSocketMessageType::Message) { badReply = message->str; badFinished = true; }
            if (message->type == ix::WebSocketMessageType::Error || message->type == ix::WebSocketMessageType::Close) badFinished = true;
            cv.notify_all();
        });
        untrusted.start();
        {
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return badOpened || badFinished; }), "untrusted handshake result");
        }
        if (badOpened)
        {
            untrusted.sendText(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return badFinished; }), "untrusted command result");
        }
        untrusted.stop();
        if (stream.revision() != 3) std::cerr << "untrusted write response: " << badReply << '\n';
        require(stream.revision() == 3 && !badOpened, "untrusted origin must not connect or write");

        const auto checkOrigin = [&](const std::string& origin, bool allowed) {
            ix::WebSocket probe;
            bool probeOpened = false, probeDone = false, probeReceived = false;
            int status = 0;
            std::string response;
            probe.setUrl("ws://127.0.0.1:" + std::to_string(port));
            probe.setExtraHeaders({{"Origin", origin}});
            probe.disableAutomaticReconnection();
            probe.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
                std::lock_guard lock(mutex);
                if (message->type == ix::WebSocketMessageType::Open) probeOpened = true;
                if (message->type == ix::WebSocketMessageType::Error)
                {
                    status = message->errorInfo.http_status;
                    probeDone = true;
                }
                if (message->type == ix::WebSocketMessageType::Message)
                {
                    response = message->str;
                    probeReceived = true;
                }
                cv.notify_all();
            });
            probe.start();
            {
                std::unique_lock lock(mutex);
                require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return probeOpened || probeDone; }), "origin handshake result");
                if (probeOpened != allowed || (!allowed && status != 403))
                {
                    std::cerr << "unexpected origin result: " << origin << " status " << status << '\n';
                    std::exit(1);
                }
            }
            if (allowed)
            {
                probe.sendText(R"({"type":"getPlaybackStatus"})");
                std::unique_lock lock(mutex);
                require(cv.wait_for(lock, std::chrono::seconds(15), [&] { return probeReceived; }), "trusted origin response");
                require(static_cast<int>(juce::JSON::parse(response)["revision"]) == 3, "trusted origin command");
            }
            probe.stop();
            require(stream.revision() == 3, "origin probes leave revision unchanged");
        };
        for (const auto& origin : {"http://localhost", "https://localhost:5173",
                                   "http://127.0.0.1:5173", "https://127.0.0.1",
                                   "HTTP://LOCALHOST:65535"})
            checkOrigin(origin, true);
        for (const auto& origin : {"", "null", "ws://localhost", "https://untrusted.invalid",
                                   "http://localhost.attacker", "http://127.0.0.1.attacker",
                                   "http://localhost@untrusted.invalid", "http://untrusted.invalid@localhost",
                                   "http://localhost:5173/path", "http://localhost?x",
                                   "http://localhost:65536", "http://localhost:",
                                   "http://localhost:9999999999999999999999",
                                   "http://localhost, https://untrusted.invalid"})
            checkOrigin(origin, false);

        const auto rawHandshake = [&](const std::string& originHeaders, bool allowed) {
            std::atomic<bool> cancelled{false};
            const auto cancel = ix::makeCancellationRequestWithTimeout(10, cancelled);
            std::string error;
            auto socket = ix::createSocket(false, -1, error, {});
            require(socket && socket->connect("127.0.0.1", port, error, cancel), "raw websocket connect");
            const auto request = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
                "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" + originHeaders + "\r\n";
            require(socket->writeBytes(request, cancel), "raw websocket handshake");
            auto status = socket->readLine(cancel);
            require(status.first && status.second.find(allowed ? " 101 " : " 403 ") != std::string::npos, "raw websocket handshake status");
            if (allowed)
            {
                for (;;)
                {
                    auto header = socket->readLine(cancel);
                    require(header.first, "raw websocket response headers");
                    if (header.second == "\r\n") break;
                }
                const std::string command = R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})";
                require(command.size() >= 126 && command.size() < 65536, "raw command frame length");
                std::string frame{static_cast<char>(0x81), static_cast<char>(0xfe),
                                  static_cast<char>(command.size() >> 8), static_cast<char>(command.size()),
                                  1, 2, 3, 4};
                for (size_t i = 0; i < command.size(); ++i)
                    frame += static_cast<char>(command[i] ^ frame[4 + i % 4]);
                require(socket->writeBytes(frame, cancel), "raw websocket command");
                unsigned char first = 0, length = 0;
                require(socket->readByte(&first, cancel) && socket->readByte(&length, cancel), "raw websocket response frame");
                require(first == 0x81 && (length & 0x80) == 0, "raw websocket response format");
                require(length != 127, "raw websocket response size");
                size_t size = length;
                if (size == 126)
                {
                    unsigned char high = 0, low = 0;
                    require(socket->readByte(&high, cancel) && socket->readByte(&low, cancel), "raw websocket response length");
                    size = high * 256u + low;
                }
                auto body = socket->readBytes(size, nullptr, nullptr, cancel);
                require(body.first && static_cast<int>(juce::JSON::parse(body.second)["revision"]) == 4, "no-origin websocket write");
            }
            socket->close();
        };
        rawHandshake("", true);
        rawHandshake("Origin: https://untrusted.invalid\r\nOrigin: http://localhost\r\n", false);
        rawHandshake("Origin: http://localhost\r\norigin: https://untrusted.invalid\r\n", false);
        require(stream.revision() == 4, "duplicate origins cannot change revision");
        server.stop();
    }
    ix::uninitNetSystem();
}
