#include "server_composition.h"
#include "mcp_adapter.h"
#include "local_api.h"
#include "hummingbird_profile.h"
#include "score_playback_plan.h"
#include "score_schedule_validation.h"
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>
#include <tuple>
#include <vector>

thread_local bool rendering = false;
std::atomic<int> allocations{0};
void* operator new(std::size_t n)
{
    if (rendering) ++allocations;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace humming;
using namespace std::chrono_literals;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
template<class F> void eventually(F action, const char* message)
{
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < end)
    {
        if (action()) return;
        std::this_thread::sleep_for(2ms);
    }
    require(false, message);
}

bool processedRender(PlaybackRuntime& runtime, std::uint32_t frames, std::span<RenderMidiEvent> output,
                     std::size_t& written, std::uint32_t& consumed)
{
    std::uint64_t receipt = 0;
    const auto before = allocations.load();
    const bool outerRender = rendering;
    rendering = true;
    const bool ok = runtime.render(frames, output, written, consumed, receipt);
    if (ok) runtime.acknowledgeProcessed(receipt);
    rendering = outerRender;
    require(allocations.load() == before, "render and receipt handoff must not allocate");
    return ok;
}

using TimedMidi = std::pair<std::uint64_t, RenderMidiEvent>;
void renderTo(PlaybackRuntime&, std::uint64_t, std::uint64_t&, std::vector<TimedMidi>&);

void playedDeletionAfterPausedForwardSeek(HummingbirdProfile profile, bool inFlight)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 3, 64});
    auto& commands = runtime.commands();
    const auto first = added.inserted[0].id;
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start forward seek deletion");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 128, elapsed, events);
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(first); },
               "confirm position before forward seek");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    if (inFlight)
        eventually([&] { return runtime.render(128, output, written, consumed, receipt) && consumed == 128; },
                   "hold receipt before paused seek");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause forward seek deletion");
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "seek forward before deletion");
    const auto result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1}]})");
    require(static_cast<int>(result["revision"]) == 2, "delete played measure after paused forward seek");
    if (inFlight) runtime.acknowledgeProcessed(receipt);
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume after forward seek deletion");
    require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(added.inserted[1].id),
            "deleted old receipt cannot restore a retired position");
    elapsed = 0;
    renderTo(runtime, 128, elapsed, events);
    require(runtime.lastError().empty(), "forward seek deletion keeps runtime healthy");
}

void playedDeletionAfterRewind(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}, {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 5, 64});
    auto& commands = runtime.commands();
    const auto first = added.inserted[0].id;
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start rewind deletion");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 72128, elapsed, events);
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause rewind deletion");
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"previous","measureCount":1})")["error"].isVoid() &&
            commands.executeJson(R"({"type":"skipPlayback","direction":"previous","measureCount":1})")["error"].isVoid(),
            "rewind before deletion");
    const auto removed = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1}]})");
    require(static_cast<int>(removed["revision"]) == 2, "delete played measure before rewound position");
    const auto protectedFuture = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
        added.inserted[2].id + R"(","measureCount":1}]})");
    require(protectedFuture["error"]["code"] == "PlaybackConflict", "rewind retains started high-water guard");
}

void playedDeletionDuringReceipt(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    const auto first = added.inserted[0].id;
    const auto current = added.inserted[1].id;
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start in-flight deletion");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24128, elapsed, events);
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(current); },
               "confirm current before in-flight deletion");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, receipt) && consumed == 128; },
               "hold in-flight receipt");
    const auto result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1}]})");
    require(static_cast<int>(result["revision"]) == 2, "delete played measure with in-flight receipt");
    runtime.acknowledgeProcessed(receipt);
    elapsed = 0;
    renderTo(runtime, 24000, elapsed, events);
    require(runtime.lastError().empty(), "acknowledging receipt after deletion keeps runtime healthy");
}

void playedDeletionAtBoundary(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    const auto first = added.inserted[0].id;
    const auto current = added.inserted[1].id;
    const auto future = added.inserted[2].id;
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start exact boundary");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24000, elapsed, events);
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(current); },
               "confirm exact boundary");
    const auto invalid = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":2}]})");
    require(invalid["error"]["code"] == "PlaybackConflict", "reject range crossing current boundary");
    const auto result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"replaceMeasureRange","firstMeasureId":")" + future +
        R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[]}]}]})");
    require(static_cast<int>(result["revision"]) == 2, "delete high-water measure and edit future atomically");
    const auto stale = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + future + R"(","measureCount":1}]})");
    require(stale["error"]["code"] == "RevisionConflict", "reject stale deletion");
    renderTo(runtime, 24128, elapsed, events);
    require(runtime.lastError().empty(), "continue after deleting high-water measure");
}

void deleteArchivedPlayedMeasure(HummingbirdProfile profile)
{
    const auto directory = std::filesystem::path("issue118-archive-") +=
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    StorageOptions options;
    options.archiveDirectory = directory.string();
    {
        HummingbirdMidi converter(profile);
        ScoreStream stream(":memory:", converter.capabilities(), options);
        const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
        stream.archiveBefore(added.inserted[1].id);
        PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
        auto& commands = runtime.commands();
        const auto first = added.inserted[0].id;
        require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                     R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start archived deletion");
        std::uint64_t elapsed = 0;
        std::vector<TimedMidi> events;
        renderTo(runtime, 24128, elapsed, events);
        McpAdapter mcp(commands);
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreTempoBatch","arguments":{"expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
            R"(","measureCount":1}],"tempo":{"defaultBpm":120,"upsertPoints":[],"deletePoints":[]}}}})");
        const auto result = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(static_cast<int>(result["revision"]) == 2 && result["deletedMeasureIds"][0] == juce::String(first),
                "MCP deletes archived played measure atomically");
    }
    std::filesystem::remove_all(directory);
}

void playedDeletionRetimesHeldVoice(HummingbirdProfile profile, bool paused, bool measureLocalTempo = false)
{
    profile.playKeyMappings.emplace("noise", 29);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    MeasureData firstMeasure;
    firstMeasure.timeSignature = "1/4";
    firstMeasure.notes = {{"0/1", "3/1", "playKey", "noise", ""}};
    if (measureLocalTempo)
        firstMeasure.tempoChanges = std::vector<TempoChange>{{"0/1", 60}};
    const auto added = stream.applyScoreBatch({AppendMeasures{{
        firstMeasure, {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0);
    const auto first = added.inserted[0].id;
    if (!measureLocalTempo) stream.updateTempoMap(120, {{{first, "0/1"}, 60}}, {}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start played held voice");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 48128, elapsed, events);
    if (paused)
        require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause held deletion");
    const auto expectedRevision = measureLocalTempo ? 1 : 2;
    const auto result = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":)" + std::to_string(expectedRevision) +
        R"(,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1}]})");
    require(static_cast<int>(result["revision"]) == expectedRevision + 1, "delete sounding note source");
    if (paused)
        require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume held deletion");
    events.clear();
    elapsed = 0;
    renderTo(runtime, 100000, elapsed, events);
    bool ended = false;
    for (const auto& [sample, event] : events)
    {
        require(!(event.number == 29 && event.message == MidiMessage::noteOn),
                "deleted sounding note is not retriggered");
        if (event.number == 29 && event.message == MidiMessage::noteOff)
        {
            ended = sample == 95872;
        }
    }
    require(ended && runtime.lastError().empty(),
            "deleting a passed tempo event preserves the actual current tempo for a held voice");
}

void playedDeletionRejectsHeldConflict(HummingbirdProfile profile, int kind)
{
    profile.playKeyMappings.emplace("noise", 29);
    if (kind == 1) profile.singleInstrumentKey = 29;
    if (kind == 2)
    {
        profile.chordMappings.emplace("C", "major");
        profile.chordActions.emplace("major", ChordAction{SelectionMethod::instrumentSelectKey, {18}, 29});
        profile.strumKeys.emplace("strumDown", 25);
    }
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    const auto added = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"4/1","kind":"playKey","notation":"noise"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]}]}]})");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto future = added["inserted"][2]["id"].toString().toStdString();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start held deletion");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24128, elapsed, events);
    const std::string note = kind == 0 ? R"("kind":"playKey","notation":"noise")" :
        kind == 1 ? R"("kind":"singleNote","notation":"F1")" :
                    R"("kind":"chord","notation":"C","articulation":"strumDown")";
    const auto operations = R"([{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"replaceMeasureRange","firstMeasureId":")" + future +
        R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1",)" + note + R"(}]}]}])";
    juce::var result;
    if (kind == 2)
    {
        McpAdapter mcp(commands);
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreTempoBatch","arguments":{"expectedRevision":1,"operations":)" +
            operations + R"(,"tempo":{"defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
            future + R"(","beatOffset":"0/1"},"bpm":90}],"deletePoints":[]}}}})");
        result = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    }
    else result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":)" + operations + "}");
    require(result["error"]["code"] == "PlaybackScheduleConflict", "reject deleted source held-key conflict");
    require(static_cast<int>(commands.executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
            "held conflict leaves revision unchanged");
    require(commands.executeJson(R"({"type":"getMeasure","measureId":")" + first + R"("})")["measure"]["id"] == juce::String(first) &&
            commands.executeJson(R"({"type":"getTempoMap"})")["points"].getArray()->isEmpty(),
            "held conflict rolls back deletion and tempo changes");
}

void deletePlayedMeasure(HummingbirdProfile profile, bool paused)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    const auto added = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]}]}]})");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto current = added["inserted"][1]["id"].toString().toStdString();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start played deletion");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24128, elapsed, events);
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["measureId"] == juce::String(current);
    }, "advance to current measure");
    if (paused)
        require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause played deletion");
    const auto before = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    const auto result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1}]})");
    require(static_cast<int>(result["revision"]) == 2 && result["deletedMeasureIds"][0] == juce::String(first),
            "delete played measure");
    const auto after = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(after["state"] == before["state"] &&
            juce::JSON::toString(after["position"]) == juce::JSON::toString(before["position"]),
            "played deletion preserves position and state");
}

void deleteFutureMeasure(HummingbirdProfile profile, bool paused)
{
    profile.playKeyMappings.emplace("noise", 29);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    const auto added = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise"}]},{"timeSignature":"1/4","notes":[]}]}]})");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto future = added["inserted"][1]["id"].toString().toStdString();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start deletion test");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed == 128; },
               "render before future deletion");
    eventually([&] {
        const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["position"]["measureId"] == juce::String(first) &&
               status["position"]["beatOffset"] == "2/375";
    }, "confirm rendered position before deletion");
    if (paused)
        require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause before deletion");
    const auto before = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    McpAdapter mcp(commands);
    const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + future + R"(","measureCount":1}]}}})");
    const auto deleted = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    require(static_cast<int>(deleted["revision"]) == 2 && deleted["deletedMeasureIds"][0] == juce::String(future),
            "delete future measure during playback");
    const auto after = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(after["state"] == before["state"] &&
            juce::JSON::toString(after["position"]) == juce::JSON::toString(before["position"]),
            "deletion preserves state and position");
    if (paused)
        require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume after deletion");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 48000, elapsed, events);
    for (const auto& event : events)
        require(!(event.second.number == 29 && event.second.message == MidiMessage::noteOn),
                "deleted prefetched note is not rendered");
}

void deleteWaitingMeasures(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0);
    const auto first = added.inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start waiting deletion test");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24000, output, written, consumed) && consumed == 24000; },
               "render to waiting deletion");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait before deleting all");
    const auto removed = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1}]})");
    require(static_cast<int>(removed["revision"]) == 2, "delete all while waiting");
    require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData",
            "deleting all preserves waiting");
    const auto appended = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 3, "append after waiting deletion");
    bool noteOn = false;
    eventually([&] {
        if (!processedRender(runtime, 2400, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            noteOn |= output[i].number == 41 && output[i].message == MidiMessage::noteOn &&
                      output[i].role == MidiRole::trigger;
        return noteOn;
    }, "automatically play append after waiting deletion");
}

void deleteWaitingAndAppendHeld(HummingbirdProfile profile, bool separate)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "3/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    stream.updateTempoMap(120, {{{first, "0/1"}, 60}}, {}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start held waiting deletion");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 48048, output, written, consumed) && consumed == 48048; },
               "render held note to waiting");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with held note before deletion");
    const auto append = R"({"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1"}]}]})";
    const auto batch = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1})" + (separate ? "" : "," + std::string(append)) + "]}");
    require(static_cast<int>(batch["revision"]) == 3 && batch["deletedMeasureIds"][0] == juce::String(first),
            "delete and append atomically while waiting");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    if (separate)
    {
        renderTo(runtime, 12000, elapsed, events);
        require(events.empty(), "held voice continues after deleting all measures");
        const auto added = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[)" +
                                                std::string(append) + "]}");
        require(static_cast<int>(added["revision"]) == 4, "append after deleting all");
    }
    renderTo(runtime, 100000, elapsed, events);
    bool nextStarted = false, heldEnded = false;
    for (const auto& [sample, event] : events)
    {
        require(!(event.number == 40 && event.role == MidiRole::trigger && event.message == MidiMessage::noteOn),
                "held note is not retriggered after deletion");
        if (event.number == 41 && event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
        {
            nextStarted = sample == (separate ? 12048 : 48);
        }
        if (event.number == 40 && event.role == MidiRole::trigger && event.message == MidiMessage::noteOff)
        {
            heldEnded = sample == 96048;
        }
    }
    require(nextStarted && heldEnded && runtime.lastError().empty(),
            "same-batch append preserves the held voice at its actual current tempo");
}

void protectCurrentBoundary(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + added.inserted[0].id +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start boundary deletion test");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24000, output, written, consumed) && consumed == 24000; },
               "render to measure boundary");
    const auto result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + added.inserted[1].id + R"(","measureCount":1}]})");
    require(result["error"]["code"] == "PlaybackConflict", "current measure at boundary cannot be deleted");
}

void deleteWaitingPending(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/96000", {
        {"1/48000", "1/12000", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start pending deletion");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 97, output, written, consumed) && consumed == 97; },
               "render selection before pending trigger");
    require(written == 1 && output[0].role == MidiRole::selection &&
            output[0].message == MidiMessage::noteOn, "selection was already rendered");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "reach waiting with pending trigger");
    const auto batch = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})");
    require(static_cast<int>(batch["revision"]) == 2, "delete pending source and append");
    bool released = false;
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
        {
            const auto& event = output[i];
            require(!(event.role == MidiRole::trigger && event.message == MidiMessage::noteOn && event.number == 40),
                    "deleted pending trigger is not reinserted");
            released |= event.role == MidiRole::selection && event.message == MidiMessage::noteOff;
        }
        return consumed != 0;
    }, "render after deleting pending preparation");
    require(released && runtime.lastError().empty(), "deleted preparation is released");
}

void deleteWaitingPart(HummingbirdProfile profile, bool deleteTail)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto added = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + added.inserted[0].id +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start partial waiting deletion");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 48000, output, written, consumed) && consumed == 48000; },
               "render before partial waiting deletion");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait before partial deletion");
    const auto deleted = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
        added.inserted[deleteTail ? 1 : 0].id + R"(","measureCount":1}]})");
    require(static_cast<int>(deleted["revision"]) == 2, "delete a waiting measure");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "WaitingForData" &&
            status["position"]["measureId"] == juce::String(added.inserted[deleteTail ? 0 : 1].id),
            "waiting position references a surviving measure");
    const auto appended = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 3, "append after partial waiting deletion");
    bool noteOn = false;
    eventually([&] {
        if (!processedRender(runtime, 512, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            noteOn |= output[i].number == 41 && output[i].role == MidiRole::trigger &&
                      output[i].message == MidiMessage::noteOn;
        return noteOn;
    }, "resume after partial waiting deletion");
    require(runtime.lastError().empty(), "partial deletion leaves a valid waiting anchor");
}

void deleteFutureWithCarriedPending(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/96000", {
        {"1/48000", "1/12000", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start carried pending deletion");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 97, output, written, consumed) && consumed == 97; },
               "render selection before carried pending");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait before carrying pending onset");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause waiting pending onset");
    const auto appended = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1"}]}]}]})");
    const auto future = appended["inserted"][1]["id"].toString().toStdString();
    require(static_cast<int>(appended["revision"]) == 2, "append pending continuation");
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed == 1; },
               "install pending continuation while paused");
    const auto removed = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + future + R"(","measureCount":1}]})");
    require(static_cast<int>(removed["revision"]) == 3, "delete prefetched future while pending is carried");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume carried pending");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24001, elapsed, events);
    bool carried = false;
    for (const auto& [sample, event] : events)
    {
        if (event.role != MidiRole::trigger || event.message != MidiMessage::noteOn) continue;
        carried |= event.number == 40;
        require(event.number != 41, "deleted future trigger is not restored with carried pending");
    }
    require(carried && runtime.lastError().empty(), "surviving pending trigger is preserved");
}

void deleteOtherWaitingMeasureKeepsPending(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/96000", {{"1/24001", "1/12000", "singleNote", "E1", "normal"}}},
        {"1/1000000", {}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + measures[0].id +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start neighboring pending note");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 97, output, written, consumed) && consumed == 97; },
               "render selection before neighboring pending note");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with pending note from preceding measure");
    const auto deleted = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
        measures[1].id + R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})");
    require(static_cast<int>(deleted["revision"]) == 2, "delete a different waiting measure");
    bool started = false;
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            started |= output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn &&
                       output[i].number == 40;
        return started;
    }, "surviving pending trigger plays after neighboring deletion");
}

void deleteWaitingTailWithQueuedAppend(HummingbirdProfile profile, bool replaceQueued)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start queued append deletion");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24000, output, written, consumed) && consumed == 24000; },
               "render to queued append");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait before queued append");
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(1, output, written, consumed, receipt) && consumed == 1; },
               "hold waiting render receipt");
    const auto appended = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "queue append while waiting");
    const auto deleted = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1}]})");
    require(static_cast<int>(deleted["revision"]) == 3, "delete old tail before queued append installs");
    if (replaceQueued)
    {
        const auto queued = appended["inserted"][0]["id"].toString().toStdString();
        const auto replaced = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + queued +
            R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"G1"}]}]}]})");
        require(static_cast<int>(replaced["revision"]) == 4, "replace uninstalled queued append");
    }
    runtime.acknowledgeProcessed(receipt);
    bool started = false;
    eventually([&] {
        if (!processedRender(runtime, 512, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
        {
            if (output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn)
            {
                require(!replaceQueued || output[i].number != 41, "deleted queued note does not start");
                started |= output[i].number == (replaceQueued ? 43 : 41);
            }
        }
        return started;
    }, "queued append resumes after deleting its previous tail");
}

void waitingDeletionAtomicMcp(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start MCP waiting rollback");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24000, output, written, consumed) && consumed == 24000; },
               "render before MCP waiting rollback");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait before MCP rollback");
    McpAdapter mcp(commands);
    const auto call = [&](const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreTempoBatch","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    const auto stale = call(R"({"expectedRevision":0,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
                            R"(","measureCount":1}],"tempo":{"defaultBpm":120,"upsertPoints":[],"deletePoints":[]}})");
    require(stale["error"]["code"] == "RevisionConflict", "MCP rejects stale waiting deletion");
    const auto invalid = call(R"({"expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"0/1","kind":"singleNote","notation":"F1"}]}]}],"tempo":{"defaultBpm":120,"upsertPoints":[],"deletePoints":[]}})");
    require(!invalid["error"].isVoid() &&
            commands.executeJson(R"({"type":"getMeasure","measureId":")" + first + R"("})")["measure"]["id"] == juce::String(first) &&
            static_cast<int>(commands.executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
            "invalid combined deletion rolls back score and tempo");
    const auto valid = call(R"({"expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}],"tempo":{"defaultBpm":120,"upsertPoints":[],"deletePoints":[]}})");
    require(static_cast<int>(valid["revision"]) == 2 && valid["deletedMeasureIds"][0] == juce::String(first),
            "MCP commits waiting deletion and append together");
    eventually([&] { return processedRender(runtime, 512, output, written, consumed) && consumed; },
               "render after MCP combined deletion");
    require(runtime.lastError().empty(), "MCP combined deletion resumes without error");
}

void waitingDeletesTransientAppendMcp(HummingbirdProfile profile, bool mixed)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start transient append test");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24000, output, written, consumed) && consumed == 24000; },
               "render before transient append deletion");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait before transient append deletion");
    McpAdapter mcp(commands);
    const auto call = [&](const std::string& operations, int revision) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":)" +
            std::to_string(revision) + R"(,"operations":)" + operations + "}}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    auto target = first;
    std::uint64_t receipt = 0;
    if (mixed)
    {
        eventually([&] { return runtime.render(1, output, written, consumed, receipt) && consumed == 1; },
                   "hold waiting receipt during mixed edits");
        const auto queued = call(R"([{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}])", 1);
        require(static_cast<int>(queued["revision"]) == 2, "queue existing future measure");
        target = queued["inserted"][0]["id"].toString().toStdString();
    }
    const std::string append = R"({"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1"}]}]})";
    const auto removed = call(R"([{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]},)" +
        (mixed ? R"({"op":"insertMeasuresBefore","beforeMeasureId":")" + target +
                 R"(","measures":[{"timeSignature":"1/4","notes":[]}]},)" : "") +
        R"({"op":"deleteMeasureRange","firstMeasureId":")" + target + R"(","measureCount":2})" +
        (mixed ? "," + append : "") + "]", mixed ? 2 : 1);
    require(static_cast<int>(removed["revision"]) == (mixed ? 3 : 2) &&
            removed["inserted"].getArray()->size() == (mixed ? 2 : 0) &&
            removed["deletedMeasureIds"].getArray()->size() == 2 &&
            (mixed || commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"),
            "MCP deletes the existing tail and transient append without notifying it");
    if (mixed) runtime.acknowledgeProcessed(receipt);
    if (!mixed)
        require(static_cast<int>(call("[" + append + "]", 2)["revision"]) == 3,
                "MCP accepts append after transient deletion");
    bool noteOn = false;
    eventually([&] {
        if (!processedRender(runtime, 512, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            noteOn |= output[i].number == 41 && output[i].message == MidiMessage::noteOn &&
                      output[i].role == MidiRole::trigger;
        return noteOn;
    }, "surviving append resumes after transient deletion");
}

void waitingDeletionRejectsHeldConflict(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "3/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start held conflict");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24048, output, written, consumed) && consumed == 24048; },
               "render held note before conflict");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with held conflict");
    const auto result = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1"}]}]}]})");
    require(result["error"]["code"] == "PlaybackScheduleConflict" &&
            static_cast<int>(commands.executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
            "deletion cannot commit a retrigger conflicting with the sounding note");
    const auto valid = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"2/1","duration":"1/1","kind":"singleNote","notation":"E1"}]}]}]})");
    require(static_cast<int>(valid["revision"]) == 2, "same key is allowed after the held note ends");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 48049, elapsed, events);
    bool ended = false, restarted = false;
    for (const auto& [sample, event] : events)
    {
        if (event.role != MidiRole::trigger || event.number != 40) continue;
        if (event.message == MidiMessage::noteOff) ended = sample == 48000;
        if (event.message == MidiMessage::noteOn) restarted = sample == 48000;
    }
    require(ended && restarted && runtime.lastError().empty(),
            "same-key onset at held end preserves both MIDI events");
}

void pausedWaitingRejectsHeldConflict(HummingbirdProfile profile, bool keepTail)
{
    profile.singleInstrumentKey = 40;
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    std::vector<MeasureData> measures{{"1/4", {
        {"0/1", keepTail ? "4/1" : "3/1", "singleNote", "E1", "normal"}}}};
    if (keepTail) measures.push_back({"1/4", {}});
    const auto first = stream.applyScoreBatch({AppendMeasures{measures}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start paused empty waiting test");
    const std::uint32_t tailFrames = keepTail ? 48048 : 24048;
    std::uint64_t beforeWaiting = 0;
    std::vector<TimedMidi> beforeEvents;
    renderTo(runtime, tailFrames, beforeWaiting, beforeEvents);
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "reach empty-waiting deletion boundary");
    require(static_cast<int>(commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
        first + R"(","measureCount":1}]})")["revision"]) == 2, "delete held source before pause");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause empty waiting");
    const auto append = [&](const char* note, const char* offset) {
        return commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":")" +
            std::string(offset) + R"(","duration":"1/1","kind":"singleNote","notation":")" + note + R"("}]}]}]})");
    };
    require(append("E1", "0/1")["error"]["code"] == "PlaybackScheduleConflict",
            "paused empty waiting rejects a held trigger collision");
    require(append("F1", "4801/2400")["error"]["code"] == "PlaybackScheduleConflict" &&
            static_cast<int>(commands.executeJson(R"({"type":"getTempoMap"})")["revision"]) == 2,
            "paused empty waiting rejects a selection before the held trigger ends");
    require(static_cast<int>(append("F1", "1001/500")["revision"]) == 3,
            "paused empty waiting accepts a selection at the held end");
    require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Paused",
            "accepted append does not resume a paused transport");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume empty waiting");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 48049, elapsed, events);
    bool ended = false, selected = false;
    for (const auto& [sample, event] : events)
    {
        if (sample == 48000 && event.number == 40 && event.role == MidiRole::trigger &&
            event.message == MidiMessage::noteOff) ended = true;
        if (sample == 48000 && event.number == 40 && event.role == MidiRole::selection &&
            event.message == MidiMessage::noteOn) selected = ended;
    }
    require(ended && selected && runtime.lastError().empty(),
            "resume preserves held end and schedules the non-conflicting selection");
}

void pausedWaitingProtectsCurrentAfterDeletion(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + measures[0].id +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start paused tail protection");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 48000, elapsed, events);
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait after both measures");
    require(static_cast<int>(commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
        measures[0].id + R"(","measureCount":1}]})")["revision"]) == 2, "delete earlier measure while waiting");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause after waiting deletion");
    const auto before = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    const auto rejected = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" +
        measures[1].id + R"(","measureCount":1}]})");
    require(rejected["error"]["code"] == "PlaybackConflict" &&
            static_cast<int>(commands.executeJson(R"({"type":"getTempoMap"})")["revision"]) == 2 &&
            commands.executeJson(R"({"type":"getMeasure","measureId":")" + measures[1].id + R"("})")["measure"]["id"] == juce::String(measures[1].id),
            "paused waiting protects the remaining current measure");
    const auto after = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(after["state"] == "Paused" &&
            juce::JSON::toString(after["position"]) == juce::JSON::toString(before["position"]),
            "rejected deletion preserves paused position");
}

void waitingDeletionRejectsHeldPreparationConflict(HummingbirdProfile profile, bool shape, bool separate)
{
    if (shape)
    {
        profile.chordMappings.emplace("C", "major");
        profile.chordActions.emplace("major", ChordAction{SelectionMethod::instrumentSelectKey, {18}, 40});
        profile.strumKeys.emplace("strumDown", 25);
    }
    else profile.singleInstrumentKey = 40;
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "3/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 4, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start preparation collision");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24048, output, written, consumed) && consumed == 24048; },
               "render held note before preparation collision");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with held preparation collision");
    const auto deletion = R"({"op":"deleteMeasureRange","firstMeasureId":")" + first + R"(","measureCount":1})";
    if (separate)
        require(static_cast<int>(commands.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[)" + deletion + "]}")["revision"]) == 2,
            "delete before conflicting append");
    const std::string note = shape
        ? R"("kind":"chord","notation":"C","articulation":"strumDown")"
        : R"("kind":"singleNote","notation":"F1")";
    const auto attempt = [&](const char* offset) {
        return commands.executeJson(std::string(shape ? R"({"type":"applyScoreTempoBatch","expectedRevision":)" :
                                                       R"({"type":"applyScoreBatch","expectedRevision":)") +
            std::string(separate ? "2" : "1") + R"(,"operations":[)" + (separate ? "" : deletion + ",") +
            R"({"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":")" +
            offset + R"(","duration":"1/1",)" + note + R"(}]}]}])" +
            (shape ? R"(,"tempo":{"defaultBpm":60,"upsertPoints":[],"deletePoints":[]}})" : "}"));
    };
    const auto rejected = attempt(shape ? "4001/2000" : "4801/2400");
    require(rejected["error"]["code"] == "PlaybackScheduleConflict" &&
            static_cast<int>(commands.executeJson(R"({"type":"getTempoMap"})")["revision"]) == (separate ? 2 : 1) &&
            (!shape || static_cast<double>(commands.executeJson(R"({"type":"getTempoMap"})")["defaultBpm"]) == 120),
            "held trigger rejects overlapping selection or shape before its end");
    const auto valid = attempt(shape ? "2002/1000" : "1001/500");
    require(static_cast<int>(valid["revision"]) == (separate ? 3 : 2),
            "selection or shape at the held end is accepted");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    const std::uint64_t heldEnd = 48000;
    renderTo(runtime, heldEnd + 49, elapsed, events);
    bool ended = false, prepared = false;
    for (const auto& [sample, event] : events)
    {
        if (sample == heldEnd && event.number == 40 && event.message == MidiMessage::noteOff &&
            event.role == MidiRole::trigger) ended = true;
        if (sample == heldEnd && event.number == 40 && event.message == MidiMessage::noteOn &&
            event.role == (shape ? MidiRole::shape : MidiRole::selection)) prepared = ended;
    }
    require(ended && prepared && runtime.lastError().empty(),
            "held note ends before the accepted preparation event");
}

void privatePlayKey(HummingbirdProfile profile)
{
    profile.playKeyMappings.emplace("noise", 29);
    profile.playKeyMappings.emplace("otherNoise", 30);
    profile.chordMappings.emplace("C", "major");
    profile.chordActions.emplace("major", ChordAction{SelectionMethod::instrumentSelectKey, {18}, 19});
    profile.strumKeys.emplace("strumDown", 25);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    McpAdapter mcp(runtime.commands());
    const auto call = [&](const std::string& name, const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                             name + R"(","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    const auto added = call("applyScoreBatch", R"({"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise","velocity":80}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "MCP accepts private Play Key");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    const auto rejected = call("applyScoreBatch", R"({"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"2/1","kind":"playKey","notation":"noise"},{"beatOffset":"1/1","duration":"1/1","kind":"playKey","notation":"noise"}]}]}]})");
    require(rejected["error"]["code"] == "PlaybackScheduleConflict" &&
            static_cast<int>(call("getTempoMap", "{}")["revision"]) == 1,
            "overlapping Play Key MIDI is rejected atomically");
    const auto simultaneous = call("applyScoreBatch", R"({"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise"},{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"otherNoise"}]}]}]})");
    require(static_cast<int>(simultaneous["revision"]) == 2,
            "different Play Keys can start together without a selection sequence");
    const auto simultaneousId = simultaneous["inserted"][0]["id"].toString().toStdString();
    const auto notes = stream.getMeasure(simultaneousId).data.notes;
    const std::array<TimedScoreNote, 2> timed{{{notes[0], 0, 24000}, {notes[1], 0, 24000}}};
    const MidiSchedule schedule(converter, timed, 48000, 16);
    require(schedule.events().size() == 4 && schedule.events()[0].sample == 0 &&
            schedule.events()[1].sample == 0 && schedule.events()[0].number == 29 &&
            schedule.events()[1].number == 30,
            "simultaneous independent Play Keys are schedulable");
    const auto collision = call("applyScoreBatch", R"({"expectedRevision":2,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumDown"},{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"noise"}]}]}]})");
    require(collision["error"]["code"] == "PlaybackScheduleConflict",
            "Play Key does not bypass a conflicting chord selection sequence");
    require(call("startPlayback", R"({"position":{"measureId":")" + id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "private Play Key start accepted");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    bool noteOn = false;
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            noteOn |= output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn &&
                      output[i].number == 29 && output[i].value == 80;
        return noteOn;
    }, "private Play Key renders configured MIDI");
}

void privateCandidates()
{
    const auto profile = loadHummingbirdProfile(VERIFICATION_PROFILE_PATH);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
    McpAdapter mcp(runtime.commands());
    const auto call = [&](const std::string& name, const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                             name + R"(","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    const auto added = call("applyScoreBatch", R"({"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"3/2","kind":"singleNote","notation":"E3"},{"beatOffset":"1/1","duration":"1/1","kind":"playKey","notation":"glissDown"},{"beatOffset":"2/1","duration":"1/1","kind":"chord","notation":"Gm","articulation":"arpeggioString5","shape":"shape2"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "MCP accepts a note released while a Hold Key is down");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    require(call("startPlayback", R"({"position":{"measureId":")" + id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "private candidate playback starts");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    bool hold = false, releaseWhileHeld = false, arpeggio = false;
    eventually([&] {
        if (!processedRender(runtime, 512, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
        {
            const auto& event = output[i];
            if (event.number == 30 && event.message == MidiMessage::noteOn) hold = true;
            if (event.number == 64 && event.message == MidiMessage::noteOff && hold) releaseWhileHeld = true;
            if (event.number == 30 && event.message == MidiMessage::noteOff) hold = false;
            if (event.number == 53 && event.message == MidiMessage::noteOn) arpeggio = true;
        }
        return releaseWhileHeld && arpeggio;
    }, "private playback renders the Hold Key prerequisite and arpeggio");
}

void releasedChordPlayback(bool minimal = false)
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 64, 4096});
    McpAdapter mcp(runtime.commands());
    const auto call = [&](const std::string& name, const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                             name + R"(","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    const std::string first = R"({"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumDown","shape":"shape1"}]})";
    const std::string rest = R"json(,{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"Gm","articulation":"arpeggioString5","shape":"shape2"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"F#maj7","articulation":"strumUp","shape":"shape3"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"A7","articulation":"mutedStrumDown","shape":"shape4"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"D9","articulation":"lowerStringsUp","shape":"shape5"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"Bdim7","articulation":"upperStringsDown","shape":"shape2"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"C RUSH","articulation":"arpeggioString4","shape":"shape4"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"E7(#5)","articulation":"arpeggioString4","shape":"shape3"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"A#m11","articulation":"arpeggioString2","shape":"shape5"}]},{"timeSignature":"8/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"chord","notation":"G9sus4","articulation":"arpeggioString3","shape":"shape1"}]})json";
    const auto added = call("applyScoreBatch",
        R"({"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[)" + first +
        (minimal ? "" : rest) + "]}]}");
    require(static_cast<int>(added["revision"]) == 1, "released chord score is accepted");
    if (!minimal)
        require(static_cast<int>(call("updateTempoMap", R"({"expectedRevision":1,"defaultBpm":120,"upsertPoints":[],"deletePoints":[]})")["revision"]) == 2,
                "released chord score tempo is accepted");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    require(call("startPlayback", R"({"position":{"measureId":")" + id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "released chord start is accepted");
    std::array<RenderMidiEvent, 4096> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    bool trigger = false;
    eventually([&] {
        if (processedRender(runtime, 512, output, written, consumed))
            for (std::size_t i = 0; i < written; ++i)
                trigger |= output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn;
        const auto status = call("getPlaybackStatus", "{}");
        require(status["lastError"].isVoid(), "released chord playback preparation must not fail");
        return trigger;
    }, "released chord renders a trigger");
}

void renderTo(PlaybackRuntime& runtime, std::uint64_t target, std::uint64_t& elapsed,
              std::vector<TimedMidi>& events)
{
    std::array<RenderMidiEvent, 64> output{};
    while (elapsed < target)
    {
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        eventually([&] { return processedRender(runtime, static_cast<std::uint32_t>(target - elapsed),
                                               output, written, consumed) && consumed; },
                   "render requested score samples");
        for (std::size_t i = 0; i < written; ++i)
            events.emplace_back(elapsed + output[i].sampleOffset, output[i]);
        elapsed += consumed;
    }
}

void currentTempoIsRuntimeState(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    {
        ScoreStream stream(":memory:", converter.capabilities());
        MeasureData earlier;
        earlier.timeSignature = "4/4";
        earlier.tempoChanges = std::vector<TempoChange>{{"0/1", 90}};
        MeasureData later;
        later.timeSignature = "4/4";
        later.notes = {
            {"0/1", "1/4", "singleNote", "E1", "normal"},
            {"1/1", "1/4", "singleNote", "F1", "normal"}};
        const auto added = stream.applyScoreBatch({AppendMeasures{{earlier, later}}}, 0);

        PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
        const auto start = runtime.commands().executeJson(
            R"({"type":"startPlayback","position":{"measureId":")" + added.inserted[1].id +
            R"(","beatOffset":"0/1"}})");
        require(start["error"].isVoid(), "start at a later measure without replaying earlier tempo");
        std::uint64_t elapsed = 0;
        std::vector<TimedMidi> events;
        renderTo(runtime, 26000, elapsed, events);
        std::vector<std::uint64_t> onsets;
        for (const auto& [sample, event] : events)
            if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
                onsets.push_back(sample);
        require(onsets.size() >= 2 && onsets[1] - onsets[0] == 24000,
                "a fresh host starts at 120 BPM instead of reconstructing a passed tempo event");
    }

    {
        ScoreStream stream(":memory:", converter.capabilities());
        MeasureData slower;
        slower.timeSignature = "4/4";
        slower.tempoChanges = std::vector<TempoChange>{{"0/1", 90}};
        MeasureData closeNotes;
        closeNotes.timeSignature = "4/4";
        closeNotes.tempoChanges = std::vector<TempoChange>{{"0/1", 90}};
        closeNotes.notes = {
            {"1/1000", "1/4", "singleNote", "E1", "normal"},
            {"1/375", "1/4", "singleNote", "F1", "normal"}};
        const auto added = stream.applyScoreBatch({AppendMeasures{{slower, closeNotes}}}, 0);
        require(added.revision == 1, "a score that is safe at its recorded tempo can be saved");

        PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
        const auto start = runtime.commands().executeJson(
            R"({"type":"startPlayback","position":{"measureId":")" + added.inserted[1].id +
            R"(","beatOffset":"1/1000"}})");
        if (start["error"].isVoid())
        {
            juce::var status;
            eventually([&] {
                status = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
                return !status["lastError"].isVoid();
            }, "relocation at the actual 120 BPM reports its schedule conflict");
            require(status["lastError"]["code"] == "PlaybackScheduleConflict" &&
                    status["state"] == "Stopped",
                    "a conflicting relocation is rejected without invalidating the saved score");
        }
        else
            require(start["error"]["code"] == "PlaybackScheduleConflict",
                    "a conflicting relocation is rejected at its public operation boundary");

        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        processedRender(runtime, 128, output, written, consumed);
        require(written == 0 && stream.revision() == 1 &&
                stream.getMeasure(added.inserted[1].id).data.notes.size() == 2,
                "failed relocation emits no MIDI and leaves the schedulable score intact");
    }

    {
        ScoreStream stream(":memory:", converter.capabilities());
        MeasureData measure;
        measure.timeSignature = "4/4";
        measure.notes = {
            {"0/1", "1/4", "singleNote", "E1", "normal"},
            {"1/1", "1/4", "singleNote", "F1", "normal"}};
        const auto id = stream.applyScoreBatch({AppendMeasures{{measure}}}, 0).inserted[0].id;
        {
            PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
            auto& commands = runtime.commands();
            require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before manual tempo change");
            const auto changed = commands.executeJson(
                R"({"type":"setPlaybackTempo","bpm":100,"expectedRevision":1})");
            const auto map = commands.executeJson(R"({"type":"getTempoMap"})");
            require(static_cast<int>(changed["revision"]) == 1 &&
                    static_cast<int>(map["revision"]) == 1 && static_cast<int>(map["defaultBpm"]) == 120 &&
                    map["points"].getArray()->isEmpty(),
                    "manual tempo changes runtime state without changing the saved score or revision");
            std::uint64_t elapsed = 0;
            std::vector<TimedMidi> events;
            renderTo(runtime, 50000, elapsed, events);
            std::vector<std::uint64_t> onsets;
            for (const auto& [sample, event] : events)
                if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
                    onsets.push_back(sample);
            require(onsets.size() >= 2 && onsets[1] - onsets[0] == 28800,
                    "manual tempo controls subsequent note timing");
        }
        PlaybackRuntime restarted(stream, {profile, 48000, 0, 1, 64});
        require(restarted.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "restart host with unchanged score");
        std::uint64_t elapsed = 0;
        std::vector<TimedMidi> events;
        renderTo(restarted, 26000, elapsed, events);
        std::vector<std::uint64_t> onsets;
        for (const auto& [sample, event] : events)
            if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
                onsets.push_back(sample);
        require(onsets.size() >= 2 && onsets[1] - onsets[0] == 24000,
                "manual tempo resets to 120 BPM when a new host starts");
    }

    {
        ScoreStream stream(":memory:", converter.capabilities());
        MeasureData eventMeasure;
        eventMeasure.timeSignature = "4/4";
        eventMeasure.tempoChanges = std::vector<TempoChange>{{"1/1", 90}};
        eventMeasure.notes = {{"0/1", "1/4", "singleNote", "E1", "normal"}};
        MeasureData later;
        later.timeSignature = "4/4";
        later.notes = {
            {"0/1", "1/4", "singleNote", "E1", "normal"},
            {"1/1", "1/4", "singleNote", "F1", "normal"}};
        const auto added = stream.applyScoreBatch({AppendMeasures{{eventMeasure, later}}}, 0);
        PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
        require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                    added.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "start before an upcoming tempo event");
        std::uint64_t elapsed = 0;
        std::vector<TimedMidi> events;
        renderTo(runtime, 48000, elapsed, events);
        require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "stop after encountering the tempo event");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        eventually([&] {
            return processedRender(runtime, 128, output, written, consumed) && runtime.shutdownReady();
        }, "settle stop after encountering the tempo event");
        require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                    added.inserted[1].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "re-enter an unspecified measure after stopping");
        elapsed = 0;
        events.clear();
        renderTo(runtime, 33000, elapsed, events);
        std::vector<std::uint64_t> onsets;
        for (const auto& [sample, event] : events)
            if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
                onsets.push_back(sample);
        const auto diagnostic = "stopping and re-entering retains an encountered 90 BPM event (" +
                                std::to_string(onsets.size()) + " onsets, interval " +
                                (onsets.size() >= 2 ? std::to_string(onsets[1] - onsets[0]) : "n/a") + ")";
        require(onsets.size() >= 2 && onsets[1] - onsets[0] == 32000, diagnostic.c_str());
    }
}

void approvedPlayKeysAndTrillRoundTrip()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
    const auto capabilities = runtime.commands().executeJson(R"({"type":"getNotationCapabilities"})");
    const auto contains = [](const juce::var& list, const char* value) {
        const auto* array = list.getArray();
        return array && std::any_of(array->begin(), array->end(),
                                    [&](const auto& entry) { return entry == value; });
    };
    require(contains(capabilities["playKeys"], "pickingNoise") &&
            contains(capabilities["playKeys"], "mutedBrush") &&
            !contains(capabilities["playKeys"], "mutedBrushNoise") &&
            contains(capabilities["articulations"], "trill"),
            "capabilities advertise the approved Play Keys and Trill");
    require(runtime.commands().executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"pickingNoise"},{"beatOffset":"1/1","duration":"1/1","kind":"playKey","notation":"mutedBrush"},{"beatOffset":"2/1","duration":"1/1","kind":"playKey","notation":"mutedBrushNoise"}]}]}]})")["error"]["code"] ==
                "UnsupportedNotation" && stream.revision() == 0,
            "unapproved Play Key names are rejected atomically");
    const auto added = runtime.commands().executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"playKey","notation":"pickingNoise"},{"beatOffset":"1/1","duration":"1/1","kind":"playKey","notation":"mutedBrush"},{"beatOffset":"2/1","duration":"1/1","kind":"singleNote","notation":"E3"},{"beatOffset":"5/2","duration":"1/1","kind":"singleNote","notation":"C7","articulation":"trill"}]}]}]})");
    require(added["error"].isVoid(), "approved noise Play Keys and Trill are accepted");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    const auto read = runtime.commands().executeJson(R"({"type":"getMeasure","measureId":")" + id + R"("})");
    const auto& notes = *read["measure"]["notes"].getArray();
    require(notes[0]["notation"] == "pickingNoise" && notes[1]["notation"] == "mutedBrush" &&
            notes[3]["articulation"] == "trill", "approved notation reads back unchanged");
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                R"(","beatOffset":"0/1"}})")["error"].isVoid(), "approved notation playback starts");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 192000, elapsed, events);
    std::vector<int> onsets;
    for (const auto& [sample, event] : events)
        if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn)
            onsets.push_back(event.number);
    require(onsets == std::vector<int>{44, 45, 64, 108},
            "Play Keys 44 and 45 and Trill Normal Keys reach the render stream");
}

void crossMeasureConnections()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    for (const auto* articulation : {"legatoSlide", "hammerOn", "pullOff", "trill"})
    {
        HummingbirdMidi converter(profile);
        ScoreStream stream(":memory:", converter.capabilities());
        PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 64});
        const bool descending = std::string(articulation) == "pullOff";
        const auto firstNote = descending ? "G3" : "E3";
        const auto secondNote = descending ? "E3" : "G3";
        const auto command = std::string(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"3/2","kind":"singleNote","notation":")") +
            firstNote + R"("}]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":")" +
            secondNote + R"(","articulation":")" + articulation + R"("}]}]}]})";
        auto disconnected = command;
        disconnected.replace(disconnected.find(R"("duration":"3/2")"), 16, R"("duration":"1/1")");
        require(runtime.commands().executeJson(disconnected)["error"]["code"] == "InvalidScore" &&
                stream.revision() == 0,
                "non-overlapping cross-measure connector is rejected atomically");
        const auto added = runtime.commands().executeJson(command);
        require(added["error"].isVoid(), "cross-measure connector is accepted");
        const auto first = added["inserted"][0]["id"].toString().toStdString();
        require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                first + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "cross-measure connector playback starts");
        std::uint64_t elapsed = 0;
        std::vector<TimedMidi> events;
        renderTo(runtime, 51000, elapsed, events);
        std::vector<std::pair<MidiMessage, int>> triggers;
        for (const auto& [sample, event] : events)
            if (event.role == MidiRole::trigger)
                triggers.emplace_back(event.message, event.number);
        const int source = descending ? 67 : 64;
        const int destination = descending ? 64 : 67;
        require(triggers == std::vector<std::pair<MidiMessage, int>>{
                    {MidiMessage::noteOn, source}, {MidiMessage::noteOn, destination},
                    {MidiMessage::noteOff, source}, {MidiMessage::noteOff, destination}},
                "cross-measure connection holds the source across the destination onset");
        require(runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["lastError"].isVoid(),
                "cross-measure connector playback stays healthy");
    }
}

void futureRangeConflict(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto inserted = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"3999/1000", "1/1", "singleNote", "F1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "G1", "normal"}}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    McpAdapter mcp(runtime.commands());
    const auto call = [&](const std::string& name, const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                             name + R"(","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    require(call("startPlayback", R"({"position":{"measureId":")" + inserted[0].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "range start accepted");
    juce::var status;
    eventually([&] {
        status = call("getPlaybackStatus", "{}");
        return !status["lastError"].isVoid();
    }, "future range conflict reported before playback");
    const auto details = status["lastError"]["details"];
    require(status["state"] == "Stopped" && status["lastError"]["code"] == "PlaybackScheduleConflict" &&
            status["warnings"].isArray() && status["warnings"].size() == 0 &&
            status["lastError"]["position"]["measureId"] == juce::String(inserted[2].id) &&
            status["lastError"]["position"]["beatOffset"] == "0/1" &&
            details.getArray() && details.getArray()->size() == 2 &&
            details[0]["measureId"] == juce::String(inserted[1].id) &&
            details[1]["measureId"] == juce::String(inserted[2].id) &&
            details[0]["beatOffset"] == "3999/1000" && details[1]["beatOffset"] == "0/1" &&
            details[0]["reason"] == "overlapping MIDI selection sequences" &&
            details[1]["reason"] == details[0]["reason"] &&
            static_cast<int>(details[0]["requiredIntervalSamples"]) == 48 &&
            static_cast<int>(details[1]["actualIntervalSamples"]) == 24,
            "future conflict identifies both notes");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    processedRender(runtime, 128, output, written, consumed);
    require(written == 0, "future conflict emits no planned MIDI");
    require(call("startPlayback", R"({"position":{"measureId":")" + inserted[2].id +
                 R"(","beatOffset":"0/1"}})")["error"]["code"] == "InvalidPlaybackState",
            "failure remains latched");
    require(call("stopPlayback", "{}")["error"].isVoid(), "explicit stop accepted");
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return call("getPlaybackStatus", "{}")["lastError"].isVoid();
    }, "explicit stop completes before clearing failure");
    require(call("startPlayback", R"({"position":{"measureId":")" + inserted[2].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start beyond past conflict");
    bool noteOn = false;
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            noteOn |= output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn &&
                      output[i].number == 43;
        return noteOn;
    }, "past conflict does not prevent rendering the selected range");
    require(call("skipPlayback", R"({"direction":"previous","measureCount":1})")["error"].isVoid(),
            "MCP seek accepted");
    eventually([&] {
        status = call("getPlaybackStatus", "{}");
        return !status["lastError"].isVoid();
    }, "MCP seek detects future conflict");
    require(status["lastError"]["code"] == "PlaybackScheduleConflict" &&
            status["lastError"]["details"][0]["measureId"] == juce::String(inserted[1].id) &&
            status["lastError"]["details"][1]["measureId"] == juce::String(inserted[2].id),
            "MCP seek identifies conflicting notes");
}

void websocketSeekRange(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "5/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    require(ix::initNetSystem(), "initialize seek websocket");
    const auto port = ix::getFreePort();
    LocalApi server(runtime.commands(), port);
    require(port > 0 && server.start(), "start seek websocket");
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
        require(cv.wait_for(lock, 15s, [&] { return opened; }), "seek websocket connected");
    }
    const auto call = [&](const std::string& command) {
        {
            std::lock_guard lock(mutex);
            received = false;
        }
        client.sendText(command);
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 15s, [&] { return received; }), "seek websocket reply");
        return juce::JSON::parse(reply);
    };
    require(call(R"({"type":"startPlayback","position":{"measureId":")" + measures[0].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "websocket conflicting start accepted");
    juce::var status;
    eventually([&] {
        status = call(R"({"type":"getPlaybackStatus"})");
        return !status["lastError"].isVoid();
    }, "websocket start reports conflict");
    require(status["lastError"]["code"] == "PlaybackScheduleConflict", "websocket start conflict code");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    processedRender(runtime, 128, output, written, consumed);
    require(written == 0, "websocket failed start emits no MIDI");
    require(call(R"({"type":"stopPlayback"})")["error"].isVoid(), "acknowledge websocket start failure");
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return call(R"({"type":"getPlaybackStatus"})")["lastError"].isVoid();
    }, "websocket start failure acknowledged");
    require(call(R"({"type":"startPlayback","position":{"measureId":")" + measures[1].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "websocket start beyond conflict");
    eventually([&] {
        return processedRender(runtime, 128, output, written, consumed) &&
               written && output[written - 1].message == MidiMessage::noteOn;
    }, "render note before websocket seek");
    require(call(R"({"type":"skipPlayback","direction":"previous","measureCount":1})")["error"].isVoid(),
            "websocket seek accepted");
    eventually([&] {
        status = call(R"({"type":"getPlaybackStatus"})");
        return !status["lastError"].isVoid();
    }, "websocket seek reports future same-key conflict");
    const auto details = status["lastError"]["details"];
    require(status["state"] == "Stopped" && status["lastError"]["code"] == "PlaybackScheduleConflict" &&
            status["lastError"]["position"]["measureId"] == juce::String(measures[1].id) &&
            status["lastError"]["position"]["beatOffset"] == "0/1" &&
            details.getArray() && details.getArray()->size() == 2 &&
            details[0]["measureId"] == juce::String(measures[0].id) &&
            details[1]["measureId"] == juce::String(measures[1].id) &&
            static_cast<int>(details[0]["requiredIntervalSamples"]) == 120000 &&
            static_cast<int>(details[1]["actualIntervalSamples"]) == 96000,
            "websocket exposes both notes and intervals");
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            require(output[i].message != MidiMessage::noteOn, "failed seek emits no planned note-on");
        return true;
    }, "failed seek cleanup");
    require(call(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop after failed websocket seek");
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return call(R"({"type":"getPlaybackStatus"})")["lastError"].isVoid();
    }, "websocket stop settles");
    const auto repair = call(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        measures[1].id + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(repair["revision"]) == 2, "repair after failure");
    require(call(R"({"type":"startPlayback","position":{"measureId":")" + measures[0].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "restart repaired score");
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
            if (output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn) return true;
        return false;
    }, "repaired score reaches renderer");
    client.stop();
    server.stop();
    ix::uninitNetSystem();
}

void futureRangeCapacity(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    StorageOptions options;
    options.maxReadAheadBytes = 4096;
    ScoreStream stream(":memory:", converter.capabilities(), options);
    MeasureData dense{"4/4", {}};
    for (int i = 0; i < 100; ++i)
        dense.notes.push_back({"0/1", "1/1", "singleNote", "E1", "normal"});
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}, dense}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    McpAdapter mcp(runtime.commands());
    const auto call = [&](const std::string& name, const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                             name + R"(","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    require(call("startPlayback", R"({"position":{"measureId":")" + measures[0].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "capacity test start accepted");
    juce::var status;
    eventually([&] {
        status = call("getPlaybackStatus", "{}");
        return !status["lastError"].isVoid();
    }, "future range capacity failure reported");
    require(status["state"] == "Stopped" && status["lastError"]["code"] == "ReadAheadLimitReached" &&
            static_cast<int>(status["lastError"]["revision"]) == 1 &&
            status["warnings"].isArray() && status["warnings"].size() == 0,
            "future capacity failure retains snapshot revision");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    processedRender(runtime, 128, output, written, consumed);
    require(written == 0, "future capacity failure emits no planned MIDI");
}

void futureRangeProfile(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted;
    profile.singleMaxPitch = 40;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    McpAdapter mcp(runtime.commands());
    const auto call = [&](const std::string& name, const std::string& args) {
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                             name + R"(","arguments":)" + args + "}}");
        return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
    };
    require(call("startPlayback", R"({"position":{"measureId":")" + measures[0].id +
                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "changed profile start accepted");
    juce::var status;
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    eventually([&] {
        if (elapsed < 200000) renderTo(runtime, 200000, elapsed, events);
        status = call("getPlaybackStatus", "{}");
        return status["state"] == "WaitingForData" || !status["lastError"].isVoid();
    }, "future range continues after skipping unsupported event");
    require(status["state"] == "WaitingForData" && status["lastError"].isVoid() &&
            status["warnings"].isArray() && status["warnings"].size() == 1 &&
            status["warnings"][0]["code"] == "UnsupportedNotation" &&
            static_cast<int>(status["warnings"][0]["revision"]) == 1 &&
            status["warnings"][0]["position"]["measureId"] == juce::String(measures[1].id) &&
            status["warnings"][0]["position"]["beatOffset"] == "0/1" &&
            static_cast<int>(status["warnings"][0]["details"][0]["noteIndex"]) == 0,
            "changed profile reports recoverable warning at original note and position");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    require(std::count_if(events.begin(), events.end(), [](const auto& event) {
                return event.second.role == MidiRole::trigger &&
                       event.second.message == MidiMessage::noteOn;
            }) == 2,
            "unsupported event is skipped while later valid event plays");
    for (std::size_t replay = 0; replay < 35; ++replay)
    {
        require(call("startPlayback", R"({"position":{"measureId":")" + measures[1].id +
                     R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "unsupported event remains restartable after a recoverable warning");
        const auto expected = std::min<std::size_t>(replay + 2, 32);
        const auto expectedLatestId = replay + 2;
        eventually([&] {
            status = call("getPlaybackStatus", "{}");
            return status["warnings"].size() == expected &&
                   static_cast<int>(status["warnings"][expected - 1]["id"]) ==
                       static_cast<int>(expectedLatestId);
        }, "warning history records each replay");
        require(call("stopPlayback", "{}")["error"].isVoid(), "stop after recoverable warning replay");
        eventually([&] {
            processedRender(runtime, 128, output, written, consumed);
            return runtime.shutdownReady();
        }, "warning replay stop settles");
    }
    status = call("getPlaybackStatus", "{}");
    require(status["warnings"].size() == 32 &&
            static_cast<int>(status["warnings"][0]["id"]) == 5 &&
            static_cast<int>(status["warnings"][31]["id"]) == 36,
            "warning history retains only the latest 32 entries");
}

void pastRangeIsIgnored(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "4/1", "singleNote", "E1", "normal"},
        {"1/1", "3/1", "singleNote", "E1", "normal"},
        {"2/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    McpAdapter mcp(runtime.commands());
    const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"startPlayback","arguments":{"position":{"measureId":")" +
                                         id + R"(","beatOffset":"2/1"}}}})");
    require(juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString())["error"].isVoid(),
            "start after same-measure conflict accepted");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] {
        if (!processedRender(runtime, 128, output, written, consumed) || !consumed) return false;
        int triggers = 0;
        for (std::size_t i = 0; i < written; ++i)
            if (output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn) ++triggers;
        require(triggers == 1, "only the selected note sounds, not spanning past notes");
        return true;
    }, "render after same-measure past conflict");
}

void fixedStartPhase(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"49/2400000", "1/1000", "singleNote", "E1", "normal"},
        {"4889/2400000", "1/1000", "singleNote", "F1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
    McpAdapter mcp(runtime.commands());
    const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"startPlayback","arguments":{"position":{"measureId":")" +
                                         id + R"(","beatOffset":"0/1"}}}})");
    require(juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString())["error"].isVoid(),
            "fractional start accepted");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] {
        if (!processedRender(runtime, 256, output, written, consumed) || !consumed) return false;
        int triggers = 0;
        for (std::size_t i = 0; i < written; ++i)
            if (output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn) ++triggers;
        if (triggers != 2)
            std::cerr << "phase status: " << juce::JSON::toString(runtime.commands().executeJson(
                R"({"type":"getPlaybackStatus"})")) << '\n';
        require(triggers == 2, "safe selected start phase renders both notes");
        return true;
    }, "safe selected start phase is not rejected for a different seek phase");
}

void futureRangeReadFailure(const HummingbirdProfile& profile)
{
    namespace fs = std::filesystem;
    const auto directory = fs::path("range_archive_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    StorageOptions options;
    options.archiveDirectory = directory.string();
    HummingbirdMidi converter(profile);
    {
        ScoreStream stream(":memory:", converter.capabilities(), options);
        const auto old = stream.applyScoreBatch({AppendMeasures{{
            {"4/4", {}}, {"4/4", {}}}}}, 0).inserted;
        stream.archiveBefore(old[1].id);
        const auto first = stream.applyScoreBatch({InsertMeasuresBefore{old[0].id, {
            {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 1).inserted[0].id;
        require(fs::remove(fs::directory_iterator(directory)->path()), "remove future archive segment");
        PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
        McpAdapter mcp(runtime.commands());
        const auto call = [&](const std::string& name, const std::string& args) {
            const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                                 name + R"(","arguments":)" + args + "}}");
            return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        };
        require(call("startPlayback", R"({"position":{"measureId":")" + first +
                     R"(","beatOffset":"0/1"}})")["error"].isVoid(), "read failure start accepted");
        juce::var status;
        eventually([&] {
            status = call("getPlaybackStatus", "{}");
            return !status["lastError"].isVoid();
        }, "future archive read failure reported");
        require(status["state"] == "Stopped" && status["lastError"]["code"] == "StorageError" &&
                static_cast<int>(status["lastError"]["revision"]) == 2,
                "future read failure retains snapshot revision");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        processedRender(runtime, 128, output, written, consumed);
        require(written == 0, "future read failure emits no planned MIDI");
    }
    fs::remove(directory);
}

void invalidSavedTempoPosition(const HummingbirdProfile& profile)
{
    namespace fs = std::filesystem;
    HummingbirdMidi converter(profile);
    for (const auto& [resolveEnd, offset] : {
             std::pair{false, "5/1"}, std::pair{true, "5/1"}, std::pair{true, "bad"}})
    {
        const auto path = fs::path("tempo_position_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".sqlite");
        {
            ScoreStream stream(path.string(), converter.capabilities());
            const auto firstNotes = resolveEnd
                ? std::vector<ScoreNote>{{"0/1", "8/1", "singleNote", "E1", "normal"},
                                         {"1/1", "1/1", "singleNote", "E1", "normal"}}
                : std::vector<ScoreNote>{{"0/1", "1/1", "singleNote", "E1", "normal"}};
            const auto measures = stream.applyScoreBatch({AppendMeasures{{
                {"4/4", firstNotes}, {"4/4", {}}}}}, 0).inserted;
            sqlite3* db = nullptr;
            require(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK, "open tempo fixture");
            sqlite3_stmt* insert = nullptr;
            require(sqlite3_prepare_v2(db, "INSERT INTO tempo_points VALUES(?,?,?)", -1, &insert, nullptr) == SQLITE_OK &&
                    sqlite3_bind_text(insert, 1, measures[1].id.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
                    sqlite3_bind_text(insert, 2, offset, -1, SQLITE_STATIC) == SQLITE_OK &&
                    sqlite3_bind_double(insert, 3, 120) == SQLITE_OK && sqlite3_step(insert) == SQLITE_DONE,
                    "insert invalid saved tempo position");
            if (std::string(offset) == "bad")
            {
                require(sqlite3_reset(insert) == SQLITE_OK &&
                        sqlite3_bind_text(insert, 2, "0/1", -1, SQLITE_STATIC) == SQLITE_OK &&
                        sqlite3_step(insert) == SQLITE_DONE, "insert valid tempo before malformed point");
            }
            sqlite3_finalize(insert);
            sqlite3_close(db);
            PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 16});
            McpAdapter mcp(runtime.commands());
            const auto call = [&](const std::string& name, const std::string& args) {
                const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                                                     name + R"(","arguments":)" + args + "}}");
                return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
            };
            require(call("startPlayback", R"({"position":{"measureId":")" + measures[0].id +
                         R"(","beatOffset":"0/1"}})")["error"].isVoid(), "invalid tempo start accepted");
            juce::var status;
            eventually([&] {
                status = call("getPlaybackStatus", "{}");
                return !status["lastError"].isVoid();
            }, "invalid saved tempo fails asynchronously");
            if (status["lastError"]["position"].isVoid())
                std::cerr << "invalid tempo status: " << juce::JSON::toString(status) << '\n';
            require(status["state"] == "Stopped" && status["lastError"]["code"] == "InvalidScore" &&
                    static_cast<int>(status["lastError"]["revision"]) == 1 &&
                    status["lastError"]["position"]["measureId"] == juce::String(measures[1].id) &&
                    status["lastError"]["position"]["beatOffset"] == juce::String(offset),
                    "invalid saved tempo exposes its exact position");
            std::array<RenderMidiEvent, 16> output{};
            std::size_t written = 0;
            std::uint32_t consumed = 0;
            processedRender(runtime, 128, output, written, consumed);
            require(written == 0, "invalid saved tempo emits no MIDI");
        }
        fs::remove(path);
    }
}

void racesAndShutdown(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "6/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" + id +
                       R"(","beatOffset":"0/1"}})";
    {
        PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
        auto& api = runtime.commands();
        require(api.executeJson(start)["error"].isVoid(), "concurrent start");
        std::atomic<bool> active{true};
        std::atomic<int> blocks{0};
        std::thread audio([&] {
            std::array<RenderMidiEvent, 16> output{};
            std::size_t written = 0;
            std::uint32_t consumed = 0;
            while (active.load())
            {
                if (processedRender(runtime, 64, output, written, consumed) && consumed) ++blocks;
                std::this_thread::sleep_for(1ms);
            }
        });
        eventually([&] { return blocks.load() >= 4; }, "concurrent audio started");
        std::atomic<bool> go{false};
        juce::var a, b;
        std::thread first([&] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            a = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
        });
        std::thread second([&] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            b = api.executeJson(R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":1})");
        });
        go.store(true, std::memory_order_release);
        first.join(); second.join();
        require(static_cast<int>(a["revision"]) == 1 && static_cast<int>(b["revision"]) == 1 &&
                a["error"].isVoid() && b["error"].isVoid(),
                "concurrent runtime tempo commands do not create stale score writes");
        require(api.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop during replan");
        eventually([&] { return runtime.lastError().empty() &&
                               api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped"; },
                   "stop wins over in-flight replan");
        active.store(false);
        audio.join();
    }
    {
        ScoreStream failingStream(":memory:", converter.capabilities());
        const auto failingId = failingStream.applyScoreBatch({AppendMeasures{{{"4/4", {
            {"0/1", "1/1", "singleNote", "E1", "normal"},
            {"1/1000", "1/1", "singleNote", "F1", "normal"}}}}}}, 0).inserted[0].id;
        PlaybackRuntime failing(failingStream, {profile, 48000, 0, 2, 16});
        require(failing.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
            failingId + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start with conflicting notes");
        eventually([&] { return !failing.lastError().empty(); }, "worker reports invalid scheduling");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        processedRender(failing, 128, output, written, consumed);
        require(written == 0, "worker error emits no failed-plan MIDI");
        require(failing.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "stop recovers failed worker");
        eventually([&] { return processedRender(failing, 128, output, written, consumed) && failing.lastError().empty(); },
                   "stop settles failed worker");
    }
    {
        PlaybackRuntime closing(stream, {profile, 48000, 96, 2, 16});
        require(closing.commands().executeJson(start)["error"].isVoid(), "start before shutdown");
    }
}

void serverInjection(const HummingbirdProfile& profile)
{
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter candidateMcp(candidate.commands());
        const auto response = candidateMcp.handleLine(R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"memo":"must rollback","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/1000","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]}}})");
        const auto result = juce::JSON::parse(*response)["result"];
        const auto payload = juce::JSON::parse(result["content"][0]["text"].toString());
        const auto details = payload["error"]["details"];
        require(static_cast<bool>(result["isError"]) && payload["error"]["code"] == "PlaybackScheduleConflict" &&
                details.getArray() && details.getArray()->size() == 2 &&
                details[0]["measureId"].isVoid() && details[1]["measureId"].isVoid() &&
                static_cast<int>(details[0]["operationIndex"]) == 0 &&
                static_cast<int>(details[1]["measureIndex"]) == 0 &&
                details[0]["beatOffset"] == "0/1" && details[1]["beatOffset"] == "1/1000" &&
                static_cast<int>(details[1]["requiredIntervalSamples"]) == 48 &&
                static_cast<int>(details[1]["actualIntervalSamples"]) == 24 &&
                candidate.commands().executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty() &&
                static_cast<int>(candidate.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 0,
                "MCP rejects conflicting selection sequences without saving score, memo or revision");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter candidateMcp(candidate.commands());
        const auto response = candidateMcp.handleLine(R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"2/1","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
        const auto result = juce::JSON::parse(*response)["result"];
        const auto payload = juce::JSON::parse(result["content"][0]["text"].toString());
        const auto details = payload["error"]["details"];
        require(static_cast<bool>(result["isError"]) && payload["error"]["code"] == "PlaybackScheduleConflict" &&
                details.getArray() && details.getArray()->size() == 2 &&
                details[0]["beatOffset"] == "0/1" && details[1]["beatOffset"] == "1/1" &&
                static_cast<int>(details[1]["requiredIntervalSamples"]) == 48000 &&
                static_cast<int>(details[1]["actualIntervalSamples"]) == 24000 &&
                candidate.commands().executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty(),
                "MCP rejects overlapping trigger keys and rolls back");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        for (const auto* duration : {"1500000000000000/1", "144115188075855873/1"})
        {
            const auto response = mcp.handleLine(
                R"({"jsonrpc":"2.0","id":28,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":")" +
                std::string(duration) + R"(","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
            const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
            require(payload["error"]["code"] == "PlaybackLimitReached" &&
                    static_cast<int>(candidate.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 0 &&
                    candidate.commands().executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty(),
                    "MCP rejects an unrepresentably long overlapping note without committing");
        }
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":21,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(payload["error"]["code"] == "PlaybackScheduleConflict",
                "candidate validation preserves scheduler tie ordering for unsorted notes");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"49/2400000","duration":"1/1000","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"4889/2400000","duration":"1/1000","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(payload["error"]["code"] == "PlaybackScheduleConflict",
                "candidate validation rejects selection conflicts exposed by seeking to the first note");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":24,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1000","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"4860/2400000","duration":"1/1000","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(static_cast<int>(payload["revision"]) == 1,
                "candidate validation accepts a safe first-note sample phase");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":25,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"10040/2400000","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"10030/2400000","duration":"1/1000","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(static_cast<int>(payload["revision"]) == 1,
                "candidate validation accepts same-key notes that meet on the only reachable sample phase");
    }
    {
        auto sharedKeyProfile = profile;
        sharedKeyProfile.singleInstrumentKey = 40;
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{sharedKeyProfile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":23,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"49/2400000","duration":"10249/2400000","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"15051/2400000","duration":"1/1000","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(payload["error"]["code"] == "PlaybackScheduleConflict" &&
                static_cast<int>(payload["error"]["details"][1]["requiredIntervalSamples"]) == 103 &&
                static_cast<int>(payload["error"]["details"][1]["actualIntervalSamples"]) == 102,
                "candidate validation reports a reachable same-key collision after seeking");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":20,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"C8","articulation":"normal"}]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(payload["error"]["code"] == "UnsupportedNotation" &&
                payload["error"]["details"][0]["measureId"].isVoid(),
                "unsupported unsaved notation is classified without exposing a provisional ID");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 32});
        McpAdapter mcp(candidate.commands());
        const auto call = [&](const std::string& name, const std::string& args) {
            const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":")" +
                                                 name + R"(","arguments":)" + args + "}}");
            return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        };
        const auto initial = call("applyScoreBatch", R"({"expectedRevision":0,"memo":"original","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"399/100","duration":"1/100","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
        require(static_cast<int>(initial["revision"]) == 1, "MCP accepts separated boundary notes");
        const auto first = initial["inserted"][0]["id"].toString().toStdString();
        const auto second = initial["inserted"][1]["id"].toString().toStdString();
        require(call("stopPlayback", "{}")["error"].isVoid(), "stop before tempo edit");
        const auto rejected = call("updateTempoMap", R"({"expectedRevision":1,"defaultBpm":1000,"upsertPoints":[],"deletePoints":[]})");
        const auto details = rejected["error"]["details"];
        require(rejected["error"]["code"] == "PlaybackScheduleConflict" &&
                details[0]["measureId"] == juce::String(first) && details[1]["measureId"] == juce::String(second) &&
                static_cast<int>(call("getTempoMap", "{}")["revision"]) == 1 &&
                call("getMeasure", R"({"measureId":")" + first + R"("})")["measure"]["memo"] == "original",
                "tempo conflict across read-ahead boundary rolls back and identifies saved measures");
        const auto repair = call("applyScoreTempoBatch",
            R"({"expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + second +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/2","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}],"tempo":{"defaultBpm":1000,"upsertPoints":[],"deletePoints":[]}})");
        require(static_cast<int>(repair["revision"]) == 2 &&
                static_cast<int>(call("getTempoMap", "{}")["defaultBpm"]) == 1000,
                "combined score and tempo edit validates the final candidate atomically");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 32});
        McpAdapter mcp(candidate.commands());
        const auto firstResponse = mcp.handleLine(R"({"jsonrpc":"2.0","id":14,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"3/1","duration":"2/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
        const auto first = juce::JSON::parse(juce::JSON::parse(*firstResponse)["result"]["content"][0]["text"].toString());
        const auto id = first["inserted"][0]["id"].toString();
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":15,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
        const auto failure = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(failure["error"]["code"] == "PlaybackScheduleConflict" &&
                failure["error"]["details"][0]["measureId"] == id &&
                failure["error"]["details"][1]["measureId"].isVoid() &&
                static_cast<int>(failure["error"]["details"][1]["operationIndex"]) == 0 &&
                static_cast<int>(candidate.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
                "same-key conflict across windows identifies persisted and unsaved measures");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 32});
        McpAdapter mcp(candidate.commands());
        const auto initialResponse = mcp.handleLine(R"({"jsonrpc":"2.0","id":26,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]}}})");
        const auto initial = juce::JSON::parse(juce::JSON::parse(*initialResponse)["result"]["content"][0]["text"].toString());
        const auto id = initial["inserted"][0]["id"].toString().toStdString();
        require(candidate.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop before insertion");
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":27,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":1,"memo":"rollback","operations":[{"op":"insertMeasuresBefore","beforeMeasureId":")" + id + R"(","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"3999/1000","duration":"1/1000","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]}}})");
        const auto failure = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(failure["error"]["code"] == "PlaybackScheduleConflict" &&
                failure["error"]["details"][0]["measureId"].isVoid() &&
                failure["error"]["details"][1]["measureId"] == juce::String(id) &&
                static_cast<int>(candidate.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
                "insertion checks the existing following measure and rolls back");
    }
    {
        HummingbirdMidi converter(profile);
        ScoreStream existing(":memory:", converter.capabilities());
        const auto initial = existing.applyScoreBatch({AppendMeasures{{
            {"4/4", {{"0/1", "1/10", "singleNote", "E1", "normal"},
                      {"1/10", "1/1", "singleNote", "F1", "normal"}}},
            {"4/4", {{"0/1", "1/10", "singleNote", "E1", "normal"},
                      {"1/10", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
        auto changedProfile = profile;
        changedProfile.stageGap = 100ms;
        PlaybackRuntime runtime(existing, {changedProfile, 48000, 96, 1, 32});
        McpAdapter mcp(runtime.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]}}})");
        const auto result = juce::JSON::parse(*response)["result"];
        const auto payload = juce::JSON::parse(result["content"][0]["text"].toString());
        require(payload["error"]["code"] == "PlaybackScheduleConflict" &&
                payload["error"]["details"][0]["measureId"] == juce::String(initial.inserted[0].id) &&
                static_cast<int>(runtime.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1 &&
                runtime.commands().executeJson(R"({"type":"getMeasure","measureId":")" +
                    initial.inserted[0].id + R"("})")["measure"]["notes"].getArray()->size() == 2,
                "changed profile revalidates existing score without rewriting it");
        const auto replace = [](const std::string& id) {
            return R"({"op":"replaceMeasureRange","firstMeasureId":")" + id +
                R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/10","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/2","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]})";
        };
        const auto request = [&](const std::string& ops, int revision) {
            const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":19,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"memo":"repair","expectedRevision":)" +
                std::to_string(revision) + R"(,"operations":[)" + ops + "]}}}");
            return juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        };
        const auto a = replace(initial.inserted[0].id), b = replace(initial.inserted[1].id);
        require(request(a, 1)["error"]["code"] == "PlaybackScheduleConflict" &&
                runtime.commands().executeJson(R"({"type":"getMeasure","measureId":")" +
                    initial.inserted[0].id + R"("})")["measure"]["notes"][1]["beatOffset"] == "1/10",
                "partial repair leaves all existing measures unchanged");
        require(request(a + "," + b, 0)["error"]["code"] == "RevisionConflict",
                "repair rejects stale revision");
        require(static_cast<int>(request(a + "," + b, 1)["revision"]) == 2,
                "complete repair of existing conflicts commits atomically");
    }
    {
        HummingbirdMidi converter(profile);
        ScoreStream existing(":memory:", converter.capabilities());
        const auto initial = existing.applyScoreBatch({AppendMeasures{{
            {"4/4", {}}, {"4/4", {
                {"0/1", "1/100", "singleNote", "E1", "normal"},
                {"1/100", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
        PlaybackRuntime runtime(existing, {profile, 48000, 96, 1, 32});
        require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                    initial.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "start before live tempo validation");
        std::array<RenderMidiEvent, 32> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        eventually([&] { return processedRender(runtime, 128, output, written, consumed); },
                   "render before live tempo validation");
        McpAdapter mcp(runtime.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":17,"method":"tools/call","params":{"name":"setPlaybackTempo","arguments":{"expectedRevision":1,"bpm":1000}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(payload["error"]["code"] == "PlaybackScheduleConflict" &&
                static_cast<int>(runtime.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
                "live tempo change rejects a future-window conflict");
    }
    {
        StorageOptions limits;
        limits.maxReadAheadBytes = 1;
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 32}, limits);
        McpAdapter mcp(candidate.commands());
        const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"memo":"rollback","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(payload["error"]["code"] == "ReadAheadLimitReached" &&
                candidate.commands().executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty() &&
                static_cast<int>(candidate.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 0,
                "candidate read capacity failure rolls back the batch");
    }
    {
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 32});
        McpAdapter mcp(candidate.commands());
        std::string measures;
        for (int i = 0; i < 130; ++i)
        {
            if (i) measures += ',';
            measures += R"({"timeSignature":"4/4","notes":[]})";
        }
        const auto response = mcp.handleLine(
            R"({"jsonrpc":"2.0","id":18,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[)" +
            measures + R"(]}]}}})");
        const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
        require(static_cast<int>(payload["revision"]) == 1 && payload["inserted"].getArray()->size() == 130,
                "candidate validation traverses beyond one read-ahead window");
    }
    {
        namespace fs = std::filesystem;
        const auto dir = fs::path(".schedule-read-failure-" +
                                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        StorageOptions options;
        options.archiveDirectory = dir.string();
        HummingbirdMidi converter(profile);
        {
            ScoreStream existing(":memory:", converter.capabilities(), options);
            const auto initial = existing.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"4/4", {}}}}}, 0);
            existing.archiveBefore(initial.inserted[1].id);
            const auto archived = fs::directory_iterator(dir)->path();
            require(fs::remove(archived), "remove synthetic archive segment");
            PlaybackRuntime runtime(existing, {profile, 48000, 96, 1, 32});
            McpAdapter mcp(runtime.commands());
            const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":16,"method":"tools/call","params":{"name":"updateTempoMap","arguments":{"expectedRevision":1,"defaultBpm":90,"upsertPoints":[],"deletePoints":[]}}})");
            const auto payload = juce::JSON::parse(juce::JSON::parse(*response)["result"]["content"][0]["text"].toString());
            require(payload["error"]["code"] == "StorageError" &&
                    static_cast<int>(runtime.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1 &&
                    runtime.commands().executeJson(R"({"type":"getMeasure","measureId":")" +
                        initial.inserted[1].id + R"("})")["measure"]["id"] == juce::String(initial.inserted[1].id),
                    "archive read failure rejects tempo write and preserves readable data");
        }
        fs::remove_all(dir);
    }
    {
        require(ix::initNetSystem(), "initialize write websocket");
        ServerComposition candidate(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 32});
        const auto port = ix::getFreePort();
        LocalApi server(candidate.commands(), port);
        require(port > 0 && server.start(), "start write websocket");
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
            require(cv.wait_for(lock, 15s, [&] { return opened; }), "write websocket connected");
        }
        const auto call = [&](const std::string& command) {
            {
                std::lock_guard lock(mutex);
                received = false;
            }
            client.sendText(command);
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, 15s, [&] { return received; }), "write websocket reply");
            return juce::JSON::parse(reply);
        };
        const auto failure = call(R"({"type":"applyScoreBatch","expectedRevision":0,"memo":"rollback","operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"2/1","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
        require(failure["error"]["code"] == "PlaybackScheduleConflict" &&
                failure["error"]["details"].getArray()->size() == 2 &&
                static_cast<int>(call(R"({"type":"getTempoMap"})")["revision"]) == 0,
                "websocket rejects same-key conflict without committing");
        const auto initial = call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"399/100","duration":"1/100","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
        require(static_cast<int>(initial["revision"]) == 1, "websocket accepts separated boundary notes");
        const auto id = initial["inserted"][1]["id"].toString().toStdString();
        require(call(R"({"type":"stopPlayback"})")["error"].isVoid(), "websocket stop before tempo edit");
        require(call(R"({"type":"updateTempoMap","expectedRevision":0,"defaultBpm":1000,"upsertPoints":[],"deletePoints":[]})")["error"]["code"] == "RevisionConflict",
                "websocket rejects stale revision");
        require(call(R"({"type":"updateTempoMap","expectedRevision":1,"defaultBpm":1000,"upsertPoints":[],"deletePoints":[]})")["error"]["code"] == "PlaybackScheduleConflict" &&
                static_cast<int>(call(R"({"type":"getTempoMap"})")["revision"]) == 1,
                "websocket rejects boundary tempo conflict without committing");
        const auto repaired = call(R"({"type":"applyScoreTempoBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" + id +
            R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/2","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}],"tempo":{"defaultBpm":1000,"upsertPoints":[],"deletePoints":[]}})");
        require(static_cast<int>(repaired["revision"]) == 2,
                "websocket commits simultaneous score and tempo repair");
        client.stop();
        server.stop();
        ix::uninitNetSystem();
    }
    {
        require(ix::initNetSystem(), "initialize validation websockets");
        const auto withSocket = [&](ScoreCommands& commands, const auto& test) {
            const auto port = ix::getFreePort();
            LocalApi server(commands, port);
            require(port > 0 && server.start(), "start validation websocket");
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
                require(cv.wait_for(lock, 15s, [&] { return opened; }), "validation websocket connected");
            }
            const auto call = [&](const std::string& command) {
                {
                    std::lock_guard lock(mutex);
                    received = false;
                }
                client.sendText(command);
                std::unique_lock lock(mutex);
                require(cv.wait_for(lock, 15s, [&] { return received; }), "validation websocket reply");
                return juce::JSON::parse(reply);
            };
            test(call);
            client.stop();
            server.stop();
        };
        {
            ServerComposition noProfile(":memory:");
            withSocket(noProfile.commands(), [&](const auto& call) {
                require(call(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})")["error"]["code"] == "PlaybackUnavailable" &&
                        call(R"({"type":"updateTempoMap","expectedRevision":0,"defaultBpm":90,"upsertPoints":[],"deletePoints":[]})")["error"]["code"] == "PlaybackUnavailable" &&
                        static_cast<int>(call(R"({"type":"getTempoMap"})")["revision"]) == 0 &&
                        call(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty(),
                        "websocket preserves readable score when the profile is unavailable");
            });
        }
        {
            HummingbirdMidi converter(profile);
            ScoreStream existing(":memory:", converter.capabilities());
            const auto initial = existing.applyScoreBatch({AppendMeasures{{{"4/4", {
                {"0/1", "1/10", "singleNote", "E1", "normal"},
                {"1/10", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
            auto changed = profile;
            changed.stageGap = 100ms;
            PlaybackRuntime runtime(existing, {changed, 48000, 96, 1, 32});
            withSocket(runtime.commands(), [&](const auto& call) {
                const auto failure = call(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
                require(failure["error"]["code"] == "PlaybackScheduleConflict" &&
                        failure["error"]["details"][0]["measureId"] == juce::String(initial.inserted[0].id) &&
                        static_cast<int>(call(R"({"type":"getTempoMap"})")["revision"]) == 1 &&
                        call(R"({"type":"getMeasure","measureId":")" + initial.inserted[0].id + R"("})")["measure"]["notes"][1]["beatOffset"] == "1/10",
                        "websocket revalidates existing data against a changed profile without modifying it");
            });
        }
        {
            namespace fs = std::filesystem;
            const auto dir = fs::path(".schedule-read-failure-ws-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            StorageOptions options;
            options.archiveDirectory = dir.string();
            HummingbirdMidi converter(profile);
            {
                ScoreStream existing(":memory:", converter.capabilities(), options);
                const auto initial = existing.applyScoreBatch({AppendMeasures{{{"4/4", {}}, {"4/4", {}}}}}, 0);
                existing.archiveBefore(initial.inserted[1].id);
                require(fs::remove(fs::directory_iterator(dir)->path()), "remove synthetic websocket archive segment");
                PlaybackRuntime runtime(existing, {profile, 48000, 96, 1, 32});
                withSocket(runtime.commands(), [&](const auto& call) {
                    require(call(R"({"type":"updateTempoMap","expectedRevision":1,"defaultBpm":90,"upsertPoints":[],"deletePoints":[]})")["error"]["code"] == "StorageError" &&
                            static_cast<int>(call(R"({"type":"getTempoMap"})")["revision"]) == 1 &&
                            call(R"({"type":"getMeasure","measureId":")" + initial.inserted[1].id + R"("})")["measure"]["id"] == juce::String(initial.inserted[1].id),
                            "websocket rejects writes on archive read failure while preserving readable data");
                });
            }
            fs::remove_all(dir);
        }
        ix::uninitNetSystem();
    }
    ServerComposition configured(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 2, 16});
    const auto added = configured.commands().executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    require(static_cast<int>(added["revision"]) == 1 && configured.playback(), "server accepts injected profile");
    McpAdapter mcp(configured.commands());
    const auto result = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"startPlayback","arguments":{"position":{"measureId":")" +
                                       id + R"(","beatOffset":"0/1"}}}})");
    require(result && !static_cast<bool>(juce::JSON::parse(*result)["result"]["isError"]),
            "MCP command uses injected runtime");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(*configured.playback(), 128, output, written, consumed); }, "server render start");
    require(written == 3 && output[2].number == 40, "server injection reaches audio host");
    require(configured.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "server stop command");
    eventually([&] { return processedRender(*configured.playback(), 128, output, written, consumed) && written == 1 && consumed == 0; },
               "server host receives stop cleanup");

    ServerComposition ordinary(":memory:");
    require(ordinary.commands().executeJson(R"({"type":"saveState"})")["error"]["code"] == "PluginStateUnavailable",
            "ordinary server has no plugin state service");
    McpAdapter ordinaryMcp(ordinary.commands());
    const auto rejected = ordinaryMcp.handleLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"applyScoreBatch","arguments":{"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]}}})");
    const auto wrapper = juce::JSON::parse(*rejected)["result"];
    const auto failure = juce::JSON::parse(wrapper["content"][0]["text"].toString());
    require(static_cast<bool>(wrapper["isError"]) && failure["error"]["code"] == "PlaybackUnavailable" &&
            ordinary.commands().executeJson(R"({"type":"listMeasures","limit":10})")["measures"].getArray()->isEmpty() &&
            static_cast<int>(ordinary.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 0,
            "MCP rejects writes without a profile and preserves readable score and revision");
    const auto rejectedTempo = ordinaryMcp.handleLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"updateTempoMap","arguments":{"expectedRevision":0,"defaultBpm":90,"upsertPoints":[],"deletePoints":[]}}})");
    const auto tempoFailure = juce::JSON::parse(juce::JSON::parse(*rejectedTempo)["result"]["content"][0]["text"].toString());
    require(tempoFailure["error"]["code"] == "PlaybackUnavailable" &&
            static_cast<int>(ordinary.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 0,
            "MCP rejects tempo writes without a profile");
}

void initialAppendPlayback(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
    auto& commands = runtime.commands();
    const auto initial = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(initial["state"] == "WaitingForData" && initial["position"].isVoid() &&
            initial["lastError"].isVoid(), "initial empty score waits without an error");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 1, "initial append is accepted");
    juce::var status;
    eventually([&] {
        status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] == "Playing" || !status["lastError"].isVoid();
    }, "initial append leaves the waiting state");
    if (!status["lastError"].isVoid()) std::cerr << juce::JSON::toString(status, false) << '\n';
    require(status["lastError"].isVoid(), "initial append must not fail with InvalidPosition");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
               "initial append renders without an explicit start command");
    require(written == 3 && output[2].message == MidiMessage::noteOn &&
            output[2].number == 40 && output[2].sampleOffset == 96,
            "initial append starts the new score with its preparation margin");
}

void initialAppendSkipsStoredScore(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto stored = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "12/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
    auto& commands = runtime.commands();
    const auto tempo = commands.executeJson(
        R"({"type":"updateTempoMap","defaultBpm":90,"upsertPoints":[],"deletePoints":[],"expectedRevision":1})");
    require(static_cast<int>(tempo["revision"]) == 2, "initial tempo edit is accepted without a playback position");
    std::this_thread::sleep_for(30ms);
    const auto waiting = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(waiting["state"] == "WaitingForData" && waiting["position"].isVoid() &&
            waiting["lastError"].isVoid(), "tempo edit does not start stored score or fail without a position");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":2,"operations":[{"op":"insertMeasuresBefore","beforeMeasureId":")" +
        stored + R"(","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]},{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"G1","articulation":"normal"}]}]},{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"A1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 3, "mixed initial batch is accepted");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && written; },
               "initial append after stored score renders");
    require(runtime.lastError().empty() && written == 3 && output[2].number == 43 &&
            output[2].sampleOffset == 96,
            "initial playback starts at the first appended note, not stored or inserted notes");
}

void initialPausedAppend(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
            "pause initial waiting state");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 1, "append while initially paused");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
               "paused initial append prepares its plan");
    require(written == 0 &&
            commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Paused" &&
            runtime.lastError().empty(), "initial append does not sound while paused");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(),
            "resume initial appended plan");
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && written; },
               "initial appended plan sounds on resume");
    require(written == 3 && output[2].number == 40 && output[2].sampleOffset == 96 &&
            runtime.lastError().empty(), "paused initial append retains the new note and preparation margin");
}

void explicitMappingAndLegacyDatabase()
{
    const std::string path = "explicit_mapping_runtime.sqlite";
    std::remove(path.c_str());
    HummingbirdProfile profile{5, 96, 17, -1, -1, 23, 1000us, {}, {}, {}, {{"C4", 11}}};
    const HummingbirdMidi converter(profile);
    std::string id;
    {
        ScoreStream stream(path, converter.capabilities());
        const auto appended = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
            {"0/1", "1/1", "singleNote", "C4", "normal"}}}}}}, 0);
        require(appended.revision == 1, "new DB accepts mapped score");
        id = appended.inserted[0].id;
            PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
        auto& api = runtime.commands();
        const auto caps = api.executeJson(R"({"type":"getNotationCapabilities"})");
        require(caps["singleNotes"].isArray() && caps["singleNotes"].getArray()->size() == 1 &&
                caps["singleNotes"][0] == "C4", "new DB advertises only the mapped pitch");
        require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start mapped score");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        eventually([&] { return processedRender(runtime, 128, output, written, consumed) && written; },
                   "new DB renders explicitly mapped input key");
        require(written == 3 && output[2].message == MidiMessage::noteOn &&
                output[2].number == 11 && output[2].sampleOffset == 96,
                "score runtime uses mapped input without deriving an octave");
    }
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());

    for (const auto& [kind, notation] : std::vector<std::pair<std::string, std::string>>{
             {"untagged", ""}, {"scientific", "scientific-pitch-v1"},
             {"unknown", "future-notation-v9"}})
    {
        const auto legacyPath = "legacy_" + kind + "_runtime.sqlite";
        std::remove(legacyPath.c_str());
        std::string legacyId;
        {
            ScoreStream fresh(legacyPath, converter.capabilities());
            legacyId = fresh.applyScoreBatch({AppendMeasures{{{"4/4", {
                {"0/1", "2/1", "singleNote", "C4", "normal"}}}}}}, 0).inserted[0].id;
        }

        sqlite3* db = nullptr;
        require(sqlite3_open(legacyPath.c_str(), &db) == SQLITE_OK, "open legacy runtime fixture");
        if (kind == "untagged")
        {
            require(sqlite3_exec(db,
                "ALTER TABLE metadata RENAME TO previous_metadata;"
                "CREATE TABLE metadata (id INTEGER PRIMARY KEY CHECK(id=1), revision INTEGER NOT NULL);"
                "INSERT INTO metadata SELECT id,revision FROM previous_metadata;"
                "DROP TABLE previous_metadata;", nullptr, nullptr, nullptr) == SQLITE_OK,
                "create untagged runtime fixture");
        }
        else
        {
            const auto update = "UPDATE metadata SET single_note_notation='" + notation + "' WHERE id=1";
            require(sqlite3_exec(db, update.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
                    "set legacy runtime notation");
        }
        sqlite3_close(db);

        {
            ScoreStream stream(legacyPath, converter.capabilities());
            {
                const auto* offset = "0/1";
                bool rejected = false;
                try
                {
                    prepareScorePlan(stream, converter, {legacyId, offset}, 2, 48000, 4800, 16,
                                     PlanMode::startOrSeek);
                }
                catch (const ScoreError& error)
                {
                    rejected = error.code == "UnsupportedNotation" && error.revision == 1 &&
                               error.position && error.position->measureId == legacyId &&
                               error.position->beatOffset == "0/1" && error.details.size() == 1 &&
                               error.details[0].measureId == legacyId &&
                               error.details[0].noteIndex == 0;
                }
                require(rejected, "legacy note is rejected when it would be played");
            }
            const auto skippedLegacy = prepareScorePlan(stream, converter, {legacyId, "1/1"}, 2, 48000, 4800, 16,
                                                        PlanMode::startOrSeek);
            require(skippedLegacy.plan->eventCount() == 0, "legacy note before start is not restored");
            PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
            auto& api = runtime.commands();
            require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + legacyId +
                                    R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                    "legacy start is synchronously accepted");
            std::array<RenderMidiEvent, 16> output{};
            std::size_t written = 0;
            std::uint32_t consumed = 0;
            eventually([&] {
                processedRender(runtime, 128, output, written, consumed);
                for (std::size_t i = 0; i < written; ++i)
                    require(output[i].message != MidiMessage::noteOn,
                            "legacy notation must emit no new NoteOn");
                return !api.executeJson(R"({"type":"getPlaybackStatus"})")["warnings"].getArray()->isEmpty();
            }, "legacy mapped notation is reported as a recoverable warning");
            const auto status = api.executeJson(R"({"type":"getPlaybackStatus"})");
            require(status["lastError"].isVoid() && status["warnings"][0]["code"] == "UnsupportedNotation",
                    "legacy single-note warning is distinct from a fatal failure");
            const auto caps = api.executeJson(R"({"type":"getNotationCapabilities"})");
            require(caps["singleNotes"].isArray() && caps["singleNotes"].getArray()->isEmpty() &&
                    caps["singleNoteRange"].isVoid(),
                    "legacy DB does not advertise mapped single notes");
            const auto saved = api.executeJson(R"({"type":"getMeasure","measureId":")" +
                                               legacyId + R"("})");
            require(saved["measure"]["notes"][0]["notation"] == "C4" &&
                    stream.revision() == 1,
                    "failed legacy replay preserves original notation and revision");
            if (kind == "untagged")
            {
                require(status["warnings"][0]["position"]["measureId"] == juce::String(legacyId) &&
                        static_cast<int>(status["warnings"][0]["revision"]) == 1 &&
                        status["warnings"][0]["details"][0]["measureId"] == juce::String(legacyId) &&
                        static_cast<int>(status["warnings"][0]["details"][0]["noteIndex"]) == 0,
                        "legacy warning identifies the unchanged note");
                require(api.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                        "stop after recoverable warning");
                eventually([&] {
                    processedRender(runtime, 512, output, written, consumed);
                    return api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped";
                }, "warning playback stop settles");
                const auto edited = api.executeJson(
                    R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
                    legacyId +
                    R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
                require(static_cast<int>(edited["revision"]) == 2,
                        "legacy score remains editable after playback warning");
                const auto afterEdit = api.executeJson(R"({"type":"getPlaybackStatus"})");
                require(static_cast<int>(afterEdit["revision"]) == 2 &&
                        afterEdit["lastError"].isVoid() && afterEdit["warnings"].size() == 1,
                        "editing does not erase warning history or create a fatal error");
                require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                        legacyId + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                        "corrected legacy score can start after warning");
                eventually([&] {
                    return processedRender(runtime, 128, output, written, consumed);
                }, "corrected legacy score renders");
                require(written == 0 && runtime.lastError().empty(),
                        "corrected legacy score emits no failed MIDI");
            }
        }

        std::remove(legacyPath.c_str());
        std::remove((legacyPath + "-wal").c_str());
        std::remove((legacyPath + "-shm").c_str());
    }
}

void targetProfileScheduling()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    ServerComposition server(":memory:", PlaybackRuntimeOptions{profile, 48000, 4800, 2, 16});
    const auto init = server.playback()->initialization();
    require(init.size() == 2 && init[0].number == 24 && init[0].value == 0 &&
            init[1].number == 54 && init[1].value == 127, "target initialization");
    const auto caps = server.commands().executeJson(R"({"type":"getNotationCapabilities"})");
    require(caps["singleNotes"].isArray() && caps["singleNotes"].getArray()->size() == 45 &&
            caps["singleNoteRange"]["min"] == "E3" && caps["singleNoteRange"]["max"] == "C7",
            "target advertises the complete Normal Key label range");
    const auto accepted = server.commands().executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":"E3","articulation":"normal"},{"beatOffset":"1/2","duration":"1/2","kind":"singleNote","notation":"C7","articulation":"normal"}]}]}]})");
    require(static_cast<int>(accepted["revision"]) == 1, "both Normal Key boundaries are writable");
    for (const auto* notation : {"E2", "C#7"})
    {
        const auto rejected = server.commands().executeJson(
            std::string(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":")") +
            notation + R"(","articulation":"normal"}]}]}]})");
        require(!rejected["error"].isVoid(), "out-of-range Normal Key label is rejected");
    }
    require(static_cast<int>(server.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
            "rejected boundary writes do not advance revision");
    const auto fallback = ServerComposition(":memory:").commands().executeJson(R"({"type":"getNotationCapabilities"})");
    require(fallback["singleNotes"].isArray() && fallback["singleNotes"].getArray()->isEmpty() &&
            fallback["singleNoteRange"].isVoid(), "fallback does not advertise profile-only pitches");

    ServerComposition spacedChords(":memory:", PlaybackRuntimeOptions{profile, 48000, 4800, 2, 16});
    require(spacedChords.commands().executeJson(
                R"({"type":"updateTempoMap","expectedRevision":0,"defaultBpm":180,"upsertPoints":[],"deletePoints":[]})")["error"].isVoid(),
            "set tempo for the selection-gap boundary");
    const auto spaced = spacedChords.commands().executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/64","kind":"chord","notation":"C","articulation":"strumDown"},{"beatOffset":"1/16","duration":"1/64","kind":"chord","notation":"G","articulation":"strumDown"}]}]}]})");
    require(spaced["error"].isVoid() && static_cast<int>(spaced["revision"]) == 2,
            "a 20.83 ms chord-selection spacing is valid with the 10 ms profile gap");

    ServerComposition overlappingChords(":memory:", PlaybackRuntimeOptions{profile, 48000, 4800, 2, 16});
    require(overlappingChords.commands().executeJson(
                R"({"type":"updateTempoMap","expectedRevision":0,"defaultBpm":180,"upsertPoints":[],"deletePoints":[]})")["error"].isVoid(),
            "set tempo for the overlapping selection case");
    const auto overlap = overlappingChords.commands().executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/64","kind":"chord","notation":"C","articulation":"strumDown"},{"beatOffset":"1/32","duration":"1/64","kind":"chord","notation":"G","articulation":"strumDown"}]}]}]})");
    require(overlap["error"]["code"] == "PlaybackScheduleConflict" &&
            static_cast<int>(overlap["error"]["details"][1]["requiredIntervalSamples"]) == 960 &&
            static_cast<int>(overlap["error"]["details"][1]["actualIntervalSamples"]) == 500 &&
            static_cast<int>(overlappingChords.commands().executeJson(R"({"type":"getTempoMap"})")["revision"]) == 1,
            "a 10.42 ms chord-selection spacing remains a conflict without committing");
}

void chordStartPreparation()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    for (const auto* chord : {"C", "G"})
    {
        ServerComposition server(":memory:", PlaybackRuntimeOptions{profile, 48000, 0, 2, 64});
        const auto added = server.commands().executeJson(
            std::string(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":")") +
            chord + R"(","articulation":"strumDown"}]}]}]})");
        const auto id = added["inserted"][0]["id"].toString().toStdString();
        require(static_cast<int>(added["revision"]) == 1, "append chord for startup");
        McpAdapter mcp(server.commands());
        const auto start = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"startPlayback","arguments":{"position":{"measureId":")" +
                                          id + R"(","beatOffset":"0/1"}}}})");
        require(start && !static_cast<bool>(juce::JSON::parse(*start)["result"]["isError"]), "MCP accepts chord start");
        std::array<RenderMidiEvent, 64> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        eventually([&] { return processedRender(*server.playback(), 9601, output, written, consumed) && consumed; },
                   "render chord start");
        bool selection = false, shape = false, trigger = false;
        for (std::size_t i = 0; i < written; ++i)
        {
            const auto& event = output[i];
            selection |= event.role == MidiRole::selection && event.message == MidiMessage::noteOn && event.sampleOffset == 0;
            shape |= event.role == MidiRole::shape && event.message == MidiMessage::noteOn && event.sampleOffset == 480;
            trigger |= event.role == MidiRole::trigger && event.message == MidiMessage::noteOn && event.sampleOffset == 960;
        }
        require(server.playback()->lastError().empty() && selection && shape && trigger,
                "chord starts with its full profile selection and shape lead");
    }
}

void stoppedTempoPlayback()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    const HummingbirdMidi converter(profile);
    for (const double bpm : {120.0, 112.5, 90.0, 140.0, 180.0, 240.0})
    {
        ScoreStream stream(":memory:", converter.capabilities());
        const auto batch = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
            {"0/1", "1/2", "singleNote", "E3", "normal"},
            {"1/2", "1/2", "singleNote", "E3", "normal"},
            {"1/1", "1/2", "singleNote", "E3", "normal"}}}}}}, 0);
        PlaybackRuntime runtime(stream, {profile, 48000, 4800, 2, 64});
        auto& api = runtime.commands();
        require(api.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop before tempo edit");
        const auto changed = api.executeJson(
            std::string(R"({"type":"setPlaybackTempo","bpm":)") + std::to_string(bpm) +
            R"(,"expectedRevision":1})");
        require(static_cast<int>(changed["revision"]) == 1, "apply stopped tempo without a score write");
        require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "start after stopped tempo edit");
        std::array<RenderMidiEvent, 64> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        int noteOns = 0, noteOffs = 0;
        eventually([&] {
            if (!processedRender(runtime, 512, output, written, consumed))
                return !runtime.lastError().empty();
            for (std::size_t i = 0; i < written; ++i)
                if (output[i].role == MidiRole::trigger)
                {
                    if (output[i].message == MidiMessage::noteOn) ++noteOns;
                    if (output[i].message == MidiMessage::noteOff) ++noteOffs;
                }
            return noteOffs == 3 || !runtime.lastError().empty();
        }, "play after stopped tempo edit");
        if (!runtime.lastError().empty())
            std::cerr << "BPM " << bpm << ": " << runtime.lastError() << '\n';
        require(runtime.lastError().empty() && noteOns == 3 && noteOffs == 3,
                "stopped BPM change must allow every repeated note to play and end");
    }

    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {}},
        {"4/4", {{"2/1", "2/1", "singleNote", "A3", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "A3", "normal"}}}}}}, 0);
    stream.updateTempoMap(120, {{{batch.inserted[0].id, "0/1"}, 140}}, {}, 1);
    const auto plan = prepareScorePlan(stream, converter, {batch.inserted[0].id, "0/1"},
                                       3, 48000, 4800, 64, PlanMode::startOrSeek);
    RealtimeMidi renderer;
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    require(renderer.attach(*plan.plan) && renderer.render(PlaybackState::Playing, 200000, output, written),
            "repeated A3 across a barline renders after tempo change");
    int noteOns = 0, noteOffs = 0;
    for (std::size_t i = 0; i < written; ++i)
        if (output[i].role == MidiRole::trigger)
        {
            if (output[i].message == MidiMessage::noteOff && noteOffs++ == 0)
                require(output[i].sampleOffset == 169371, "A3 ends at the rounded barline");
            if (output[i].message == MidiMessage::noteOn && noteOns++ == 1)
                require(output[i].sampleOffset == 169371, "next A3 starts at that same barline");
        }
    require(noteOns == 2 && noteOffs == 2, "barline retrigger preserves both notes");
}

void stoppedTempoDensePlayback()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    const HummingbirdMidi converter(profile);
    for (const int bpm : {180, 240})
    {
        ScoreStream stream(":memory:", converter.capabilities());
        const auto batch = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
            {"0/1", "1/4", "singleNote", "E3", "normal"},
            {"1/4", "1/4", "singleNote", "F3", "normal"}}}}}}, 0);
        PlaybackRuntime runtime(stream, {profile, 48000, 4800, 2, 64});
        auto& api = runtime.commands();
        require(api.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop before dense tempo edit");
        const auto tempoResult = api.executeJson(
            std::string(R"({"type":"setPlaybackTempo","bpm":)") + std::to_string(bpm) +
            R"(,"expectedRevision":1})");
        require(static_cast<int>(tempoResult["revision"]) == 1, "apply dense tempo while stopped");
        require(api.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "start dense score after tempo edit");
        std::array<RenderMidiEvent, 64> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        int noteOns = 0, noteOffs = 0;
        eventually([&] {
            if (processedRender(runtime, 512, output, written, consumed))
                for (std::size_t i = 0; i < written; ++i)
                    if (output[i].role == MidiRole::trigger)
                    {
                        if (output[i].message == MidiMessage::noteOn) ++noteOns;
                        if (output[i].message == MidiMessage::noteOff) ++noteOffs;
                    }
            return noteOffs == 2 || !runtime.lastError().empty();
        }, "render dense score after stopped tempo change");
        if (!runtime.lastError().empty()) std::cerr << runtime.lastError() << '\n';
        require(runtime.lastError().empty() && noteOns == 2 && noteOffs == 2,
                "stopped tempo edit preserves both sixteenth-note triggers and releases");
    }
}

void denseLiveTempoPlayback(bool repeatDuringPreparation = false)
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    const HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "1/4", "singleNote", "E3", "normal"},
        {"1/4", "1/4", "singleNote", "F3", "normal"}}}}}}, 0).inserted[0].id;
    stream.updateTempoMap(140, {}, {}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 4800, 1, 64});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
        first + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start dense live tempo test");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 7680, output, written, consumed); },
               "render to dense live tempo boundary");
    require(consumed == 7680, "dense live edit is at beat 3/25");
    const auto changed = runtime.commands().executeJson(
        R"({"type":"setPlaybackTempo","bpm":180,"expectedRevision":2})");
    require(changed["error"].isVoid() && changed["position"]["beatOffset"] == "3/25",
            "apply dense live tempo at the next unrendered position");
    if (repeatDuringPreparation)
    {
        eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
                   "render part of dense live preparation");
        require(consumed == 128, "advance dense live preparation");
        const auto repeated = runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","bpm":180,"expectedRevision":2})");
        require(repeated["error"].isVoid() && repeated["position"]["beatOffset"] == "3/25",
                "repeated preparation edit preserves the accepted score position");
    }
    int noteOns = 1, noteOffs = 0;
    std::uint64_t rendered = 0;
    eventually([&] {
        if (processedRender(runtime, 512, output, written, consumed))
        {
            for (std::size_t i = 0; i < written; ++i)
                if (output[i].role == MidiRole::trigger)
                {
                    if (output[i].message == MidiMessage::noteOn)
                    {
                        const auto expected = repeatDuringPreparation ? 2272 : 2400;
                        require(rendered + output[i].sampleOffset == expected,
                                "next trigger keeps the full 50 ms selection lead");
                        ++noteOns;
                    }
                    if (output[i].message == MidiMessage::noteOff)
                    {
                        if (!noteOffs)
                        {
                            const auto expected = repeatDuringPreparation ? 2272 : 2400;
                            require(rendered + output[i].sampleOffset == expected,
                                    "held note gains only the missing 640 preparation samples");
                        }
                        ++noteOffs;
                    }
                }
            rendered += consumed;
        }
        return noteOffs == 2 || !runtime.lastError().empty();
    }, "finish dense live tempo retrigger");
    if (!runtime.lastError().empty()) std::cerr << runtime.lastError() << '\n';
    require(runtime.lastError().empty() && noteOns == 2 && noteOffs == 2,
            "live tempo replan prepares selection even when the next note is closer than its lead time");
}

void fractionalTempoWindows(int tempoChanges = 0)
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    const HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "5/2", "singleNote", "A3", "normal"}}},
        {"1/4", {}},
        {"1/4", {{"1/2", "1/2", "singleNote", "A3", "normal"}}}}}}, 0);
    stream.updateTempoMap(120, {{{batch.inserted[0].id, "0/1"}, 140}}, {}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 4800, 1, 64});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
        batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start fractional windows");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    int noteOns = 0, noteOffs = 0;
    if (tempoChanges)
    {
        std::uint64_t elapsed = 0;
        std::vector<TimedMidi> events;
        renderTo(runtime, 35371, elapsed, events);
        for (const auto& event : events)
            if (event.second.role == MidiRole::trigger && event.second.message == MidiMessage::noteOn)
                ++noteOns;
        require(noteOns == 1, "held note starts once before fractional tempo edit");
        require(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":2})")["error"].isVoid(),
            "apply live tempo across fractional windows");
        if (tempoChanges > 1)
        {
            const auto previousEvents = events.size();
            renderTo(runtime, 40371, elapsed, events);
            require(events.size() == previousEvents, "held voice survives first fractional live edit");
            require(runtime.commands().executeJson(
                R"({"type":"setPlaybackTempo","bpm":180,"expectedRevision":2})")["error"].isVoid(),
                "apply another live tempo while holding the same voice");
        }
    }
    eventually([&] {
        if (processedRender(runtime, 512, output, written, consumed))
            for (std::size_t i = 0; i < written; ++i)
                if (output[i].role == MidiRole::trigger)
                {
                    if (output[i].message == MidiMessage::noteOn) ++noteOns;
                    if (output[i].message == MidiMessage::noteOff) ++noteOffs;
                }
        return noteOffs == 2 || !runtime.lastError().empty();
    }, "finish repeated key across fractional tempo windows");
    if (!runtime.lastError().empty()) std::cerr << runtime.lastError() << '\n';
    require(runtime.lastError().empty() && noteOns == 2 && noteOffs == 2,
            "fractional sample windows preserve a held note ending at a same-key onset");
}

void fractionalWaitingContinuation(const HummingbirdProfile& profile, bool editWhileWaiting = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "5/2", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    stream.updateTempoMap(120, {{{first, "0/1"}, 140}}, {}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
        first + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start fractional waiting note");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 100000, output, written, consumed); },
               "render fractional waiting tail");
    eventually([&] { return runtime.commands().executeJson(
        R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; }, "reach fractional waiting");
    if (editWhileWaiting)
    {
        require(processedRender(runtime, 1000, output, written, consumed) && written == 0,
                "held note advances while waiting");
        require(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":2})")["error"].isVoid(),
            "apply tempo while waiting with a fractional held endpoint");
    }
    const auto revision = "2";
    const auto onset = editWhileWaiting ? "209/144" : "3/2";
    const auto append =
        std::string(R"({"type":"applyScoreBatch","expectedRevision":)") + revision +
        R"(,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":")" +
        onset + R"(","duration":"1/2","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})";
    if (editWhileWaiting)
    {
        require(runtime.commands().executeJson(append)["error"]["code"] == "PlaybackScheduleConflict",
                "waiting does not permit a conflicting score candidate");
        runtime.commands().setCandidateValidator({});
    }
    require(runtime.commands().executeJson(append)["error"].isVoid(),
            "append fractional same-key continuation");
    int noteOns = 1, noteOffs = 0;
    eventually([&] {
        if (processedRender(runtime, 512, output, written, consumed))
            for (std::size_t i = 0; i < written; ++i)
                if (output[i].role == MidiRole::trigger)
                {
                    if (output[i].message == MidiMessage::noteOn) ++noteOns;
                    if (output[i].message == MidiMessage::noteOff) ++noteOffs;
                }
        return noteOffs == 2 || !runtime.lastError().empty();
    }, "finish fractional same-key waiting continuation");
    require(runtime.lastError().empty() && noteOns == 2 && noteOffs == 2,
            "waiting continuation preserves fractional note ends");
}

void readAheadBoundaryOnset(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands scoreCommands(stream, converter.capabilities(), unavailable, nullptr, true);
    scoreCommands.setCandidateValidator([&](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter, converter.capabilities(), 48000);
    });
    const auto added = scoreCommands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append boundary-onset score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start boundary-onset score");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24096, elapsed, events);
    require(events.size() == 1 && events[0].second.role == MidiRole::selection &&
            events[0].second.message == MidiMessage::noteOn && events[0].first == 24048,
            "next-window selection starts before the boundary");
    renderTo(runtime, 36097, elapsed, events);
    require(events.size() == 4 && events[1].second.role == MidiRole::selection &&
            events[1].second.message == MidiMessage::noteOff && events[1].first == 24096 &&
            events[2].second.role == MidiRole::trigger && events[2].second.message == MidiMessage::noteOn &&
            events[2].second.number == 41 && events[2].first == 24096 &&
            events[3].second.role == MidiRole::trigger && events[3].second.message == MidiMessage::noteOff &&
            events[3].second.number == 41 && events[3].first == 36096,
            "boundary note keeps its onset and duration");
}

void readAheadMixedHeld()
{
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 1000us,
        {{"C", "c"}, {"G", "g"}},
        {{"c", {SelectionMethod::instrumentSelectKey, {18}, 19, 20}},
         {"g", {SelectionMethod::instrumentSelectKey, {21}, 22, 23}}},
        {{"strumDown", 25}}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands score(stream, converter.capabilities(), unavailable, nullptr, true);
    score.setCandidateValidator([&](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter, converter.capabilities(), 48000);
    });
    const auto added = score.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"3/2","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"chord","notation":"C","articulation":"strumDown"}]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"chord","notation":"G","articulation":"strumDown"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append mixed boundary score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 64});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start mixed boundary score");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t elapsed = 0;
    std::vector<std::pair<std::uint64_t, RenderMidiEvent>> events;
    const auto renderTo = [&](std::uint64_t target) {
        while (elapsed < target)
        {
            eventually([&] { return processedRender(runtime, static_cast<std::uint32_t>(target - elapsed),
                                                      output, written, consumed) && consumed; },
                       "render mixed boundary score");
            for (std::size_t i = 0; i < written; ++i) events.emplace_back(elapsed + output[i].sampleOffset, output[i]);
            elapsed += consumed;
        }
    };
    const auto has = [&](std::uint64_t sample, MidiRole role, MidiMessage message, int key) {
        return std::any_of(events.begin(), events.end(), [&](const auto& event) {
            return event.first == sample && event.second.role == role &&
                   event.second.message == message && event.second.number == key;
        });
    };
    renderTo(24096);
    require(has(24000, MidiRole::selection, MidiMessage::noteOn, 18) &&
            has(24048, MidiRole::shape, MidiMessage::noteOn, 19),
            "C selection and shape precede the window boundary");
    renderTo(48097);
    require(has(96, MidiRole::trigger, MidiMessage::noteOn, 40) &&
            has(24096, MidiRole::trigger, MidiMessage::noteOn, 25) &&
            has(36096, MidiRole::trigger, MidiMessage::noteOff, 40) &&
            has(36096, MidiRole::trigger, MidiMessage::noteOff, 25) &&
            has(48000, MidiRole::selection, MidiMessage::noteOn, 21) &&
            has(48048, MidiRole::shape, MidiMessage::noteOn, 22) &&
            has(48096, MidiRole::trigger, MidiMessage::noteOn, 25),
            "held single and C/G strums retain their timing across windows");
}

void fractionalContinuousTiming()
{
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands score(stream, converter.capabilities(), unavailable, nullptr, true);
    score.setCandidateValidator([&](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter, converter.capabilities(), 48000);
    });
    const auto added = score.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"5/1","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"1/2","duration":"1/2","kind":"singleNote","notation":"F1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"1/2","duration":"1/2","kind":"singleNote","notation":"G1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append fractional continuous score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto third = added["inserted"][2]["id"].toString().toStdString();
    const auto tempo = score.executeJson(
        R"({"type":"updateTempoMap","defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
        first + R"(","beatOffset":"0/1"},"bpm":140},{"position":{"measureId":")" +
        third + R"(","beatOffset":"1/2"},"bpm":105}],"deletePoints":[],"expectedRevision":1})");
    require(static_cast<int>(tempo["revision"]) == 2, "set fractional continuous tempo map");
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 64});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
            first + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start fractional continuous score");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 120097, elapsed, events);
    std::vector<std::tuple<std::uint64_t, MidiMessage, int>> triggers;
    std::vector<std::pair<std::uint64_t, MidiMessage>> selections;
    for (const auto& event : events)
    {
        if (event.second.role == MidiRole::trigger)
            triggers.emplace_back(event.first, event.second.message, event.second.number);
        if (event.second.role == MidiRole::selection)
            selections.emplace_back(event.first, event.second.message);
    }
    const std::vector<std::tuple<std::uint64_t, MidiMessage, int>> expected{
        {96, MidiMessage::noteOn, 40}, {51525, MidiMessage::noteOn, 41},
        {65239, MidiMessage::noteOff, 41}, {106382, MidiMessage::noteOn, 43},
        {120096, MidiMessage::noteOff, 40}, {120096, MidiMessage::noteOff, 43}};
    require(runtime.lastError().empty() && triggers == expected,
            "fractional handoffs and tempo changes preserve exact trigger times and held duration");
    const std::vector<std::pair<std::uint64_t, MidiMessage>> expectedSelections{
        {48, MidiMessage::noteOn}, {96, MidiMessage::noteOff},
        {51477, MidiMessage::noteOn}, {51525, MidiMessage::noteOff},
        {106334, MidiMessage::noteOn}, {106382, MidiMessage::noteOff}};
    require(selections == expectedSelections,
            "fractional handoffs preserve exact selection timing and ordering");
}

enum class RoundedTailCase
{
    basic, append, pause, tempo, appendedTempo, fractionalTempo, repeatTempo,
    stop, fractionalPhase, skip, hostFailure, tempoAfterStart
};

void roundedTailOnset(const HummingbirdProfile& profile, RoundedTailCase test = RoundedTailCase::basic)
{
    const bool appendBeforeFlush = test == RoundedTailCase::append;
    const bool pauseBeforeFlush = test == RoundedTailCase::pause;
    const bool tempoBeforeFlush = test == RoundedTailCase::tempo;
    const bool appendedTempoBeforeFlush = test == RoundedTailCase::appendedTempo ||
                                         test == RoundedTailCase::fractionalPhase;
    const bool fractionalTempoBeforeFlush = test == RoundedTailCase::fractionalTempo;
    const bool repeatTempoBeforeFlush = test == RoundedTailCase::repeatTempo;
    const bool stopBeforeFlush = test == RoundedTailCase::stop;
    const bool fractionalTail = test == RoundedTailCase::fractionalPhase;
    const bool skipBeforeFlush = test == RoundedTailCase::skip;
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands score(stream, converter.capabilities(), unavailable, nullptr, true);
    score.setCandidateValidator([&](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter, converter.capabilities(), 48000);
    });
    const auto added = score.executeJson(
        std::string(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":")") +
        (fractionalTail ? "1/76800" : "1/96000") + R"(","notes":[{"beatOffset":")" +
        (fractionalTail ? "3/96000" : "1/48000") +
        R"(","duration":"1/12000","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append rounded-tail score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start rounded-tail score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 97, output, written, consumed) && consumed; },
               "render before rounded tail");
    require(consumed == 97 && written == 1 && output[0].role == MidiRole::selection &&
            output[0].message == MidiMessage::noteOn && output[0].sampleOffset == 49,
            "rounded tail selection starts before the end");
    if (appendBeforeFlush || pauseBeforeFlush || tempoBeforeFlush || appendedTempoBeforeFlush ||
        fractionalTempoBeforeFlush || repeatTempoBeforeFlush || stopBeforeFlush || skipBeforeFlush)
        eventually([&] {
            return runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData";
        }, "reach rounded tail before further commands");
    if (stopBeforeFlush || skipBeforeFlush)
    {
        const auto command = skipBeforeFlush
            ? R"({"type":"skipPlayback","direction":"previous","measureCount":1})"
            : R"({"type":"stopPlayback"})";
        require(runtime.commands().executeJson(command)["error"].isVoid(), "cancel rounded tail onset");
        bool released = false;
        eventually([&] {
            if (processedRender(runtime, 1, output, written, consumed))
                for (std::size_t i = 0; i < written; ++i)
                {
                    require(output[i].role != MidiRole::trigger ||
                            output[i].message != MidiMessage::noteOn,
                            "stopped pending note must not start");
                    released |= output[i].role == MidiRole::selection &&
                                output[i].message == MidiMessage::noteOff;
                }
            return skipBeforeFlush ? released : runtime.shutdownReady();
        }, "settle cancellation with pending tail note");
        require(released, "cancellation releases pending selection");
        if (skipBeforeFlush)
        {
            eventually([&] { return processedRender(runtime, 16, output, written, consumed) && consumed; },
                       "render after waiting skip");
            for (std::size_t i = 0; i < written; ++i)
                require(output[i].role != MidiRole::trigger ||
                        output[i].message != MidiMessage::noteOn,
                        "skipped pending note does not start");
        }
        return;
    }
    if (repeatTempoBeforeFlush)
    {
        require(runtime.commands().executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
                "pause for repeated tempo changes");
        require(static_cast<int>(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":60})")["revision"]) == 1,
            "first tempo change while paused");
        eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
                   "apply first tempo while paused");
        require(written == 0, "paused pending note stays silent");
        require(static_cast<int>(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":120})")["revision"]) == 1,
            "second tempo change while paused");
        require(runtime.commands().executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(),
                "resume after repeated tempo changes");
    }
    if (test == RoundedTailCase::hostFailure)
    {
        std::uint64_t receipt = 0;
        eventually([&] { return runtime.render(1, output, written, consumed, receipt) && consumed; },
                   "render pending tail with unconfirmed receipt");
        require(receipt && written == 2 && output[1].role == MidiRole::trigger,
                "pending tail receipt contains the trigger");
        runtime.notifyHostFailure();
        require(!runtime.render(1, output, written, consumed, receipt) && !runtime.shutdownReady(),
                "failed host cannot acknowledge or continue pending note");
        require(runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped",
                "failed host reports stopped");
        return;
    }
    if (appendedTempoBeforeFlush || fractionalTempoBeforeFlush)
        require(runtime.commands().executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
                "pause before appending tempo");
    if (appendBeforeFlush || appendedTempoBeforeFlush || fractionalTempoBeforeFlush)
    {
        const auto append = runtime.commands().executeJson(
            std::string(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[)") +
            (appendedTempoBeforeFlush || fractionalTempoBeforeFlush ?
             R"({"beatOffset":"1/2","duration":"1/4","kind":"singleNote","notation":"F1","articulation":"normal"})" : "") +
            R"(]}]}]})");
        require(static_cast<int>(append["revision"]) == 2, "append before rounded tail onset");
        if (appendedTempoBeforeFlush || fractionalTempoBeforeFlush)
        {
            eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
                       "prepare appended score while paused");
            require(written == 0, "paused appended score stays silent");
            const auto next = append["inserted"][0]["id"].toString().toStdString();
            const auto tempo = runtime.commands().executeJson(
                R"({"type":"updateTempoMap","expectedRevision":2,"defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
                next + R"(","beatOffset":")" + (fractionalTempoBeforeFlush ? "1/96000" : "0/1") +
                R"("},"bpm":60}],"deletePoints":[]})");
            require(static_cast<int>(tempo["revision"]) == 3, "set tempo at appended boundary");
            require(runtime.commands().executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(),
                    "resume after appending tempo");
        }
    }
    if (pauseBeforeFlush)
    {
        require(runtime.commands().executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
                "pause before rounded tail onset");
        eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
                   "render while rounded tail is paused");
        require(written == 0, "paused tail does not emit selection or trigger");
        require(runtime.commands().executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(),
                "resume rounded tail onset");
    }
    if (tempoBeforeFlush)
    {
        const auto tempo = runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":60})");
        require(static_cast<int>(tempo["revision"]) == 1, "change tempo before rounded tail onset");
    }
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
               "render rounded tail onset");
    require(written == 2 && output[0].role == MidiRole::selection &&
            output[0].message == MidiMessage::noteOff && output[0].sampleOffset == 0 &&
            output[1].role == MidiRole::trigger && output[1].message == MidiMessage::noteOn &&
            output[1].number == 40 && output[1].sampleOffset == 0,
            "onset rounded to the tail is not lost");
    if (test == RoundedTailCase::tempoAfterStart)
        require(static_cast<int>(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":60})")["revision"]) == 1,
            "change tempo after pending tail starts");
    eventually([&] { return processedRender(runtime, 3, output, written, consumed) && consumed; },
               "render rounded tail note end");
    require(written == 1 && output[0].role == MidiRole::trigger &&
            output[0].message == MidiMessage::noteOff && output[0].number == 40 &&
            output[0].sampleOffset == (tempoBeforeFlush || appendedTempoBeforeFlush ||
                                       fractionalTempoBeforeFlush ? 2U : 1U),
            "rounded tail note keeps its duration");
    if (appendedTempoBeforeFlush || fractionalTempoBeforeFlush)
    {
        eventually([&] { return processedRender(runtime, 24000, output, written, consumed) && consumed; },
                   "render future appended note");
        require(written == 3 && output[0].role == MidiRole::selection &&
                output[0].message == MidiMessage::noteOn && output[0].sampleOffset == 23948 &&
                output[1].role == MidiRole::selection && output[1].message == MidiMessage::noteOff &&
                output[1].sampleOffset == 23996 && output[2].role == MidiRole::trigger &&
                output[2].message == MidiMessage::noteOn && output[2].number == 41 &&
                output[2].sampleOffset == 23996,
                "replanning pending tail preserves future appended note");
    }
}

void preciseTempoPlayback(const HummingbirdProfile& profile, bool maximumPrecision = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 32});
    auto& commands = runtime.commands();
    const auto added = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append precise-tempo score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto tempo = commands.executeJson(
        R"({"type":"updateTempoMap","expectedRevision":1,"defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
        first + R"(","beatOffset":"0/1"},"bpm":137},{"position":{"measureId":")" + first +
        R"(","beatOffset":"1/)" + (maximumPrecision ? "1" + std::string(127, '0') :
                                            "100000000000000000000") +
        R"("},"bpm":113}],"deletePoints":[]})");
    require(static_cast<int>(tempo["revision"]) == 2, "accept precise tempo point");
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start precise-tempo score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
               "render precise-tempo sample");
    juce::var status;
    eventually([&] {
        status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        const auto expected = maximumPrecision ?
            "60472656250000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000027/1541250000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000" :
            "604726562500000027/15412500000000000000000";
        return status["position"]["beatOffset"] == expected || !status["lastError"].isVoid();
    }, "report exact position after precise tempo point");
    require(status["state"] == "Playing" && status["lastError"].isVoid(),
            "precise tempo does not stop playback");
    const auto offset = status["position"]["beatOffset"].toString();
    const auto changed = commands.executeJson(
        R"({"type":"setPlaybackTempo","expectedRevision":2,"bpm":120})");
    require(static_cast<int>(changed["revision"]) == 2 &&
            changed["position"]["beatOffset"] == offset,
            "live tempo change accepts the exact reported position");
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
               "render after precise-position tempo change");
    require(runtime.lastError().empty(), "precise-position replan stays playable");
    if (maximumPrecision)
    {
        require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "stop before precise-position seek");
        eventually([&] {
            processedRender(runtime, 1, output, written, consumed);
            return runtime.shutdownReady();
        }, "settle stop before precise-position seek");
        require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                R"(","beatOffset":")" + offset.toStdString() + R"("}})")["error"].isVoid(),
                "seek to the exact reported position");
        eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
                   "render after precise-position seek");
        require(runtime.lastError().empty(), "precise-position seek stays playable");
    }
}

void roundedTailSameKey(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands score(stream, converter.capabilities(), unavailable, nullptr, true);
    score.setCandidateValidator([&](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter, converter.capabilities(), 48000);
    });
    const auto added = score.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"24001/24000","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"1/96000","notes":[{"beatOffset":"1/48000","duration":"1/12000","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append same-key tail score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 32});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start same-key tail score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24097, output, written, consumed) && consumed; },
               "render before same-key tail");
    require(consumed == 24097 && written == 4, "hold first note and prepare second");
    eventually([&] {
        return runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData";
    }, "reach same-key tail");
    const auto tempo = runtime.commands().executeJson(
        R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":60})");
    require(static_cast<int>(tempo["revision"]) == 1, "retime same-key pending note");
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && consumed; },
               "release and start same key at tail");
    require(written == 3 && output[0].role == MidiRole::trigger &&
            output[0].message == MidiMessage::noteOff && output[0].number == 40 &&
            output[1].role == MidiRole::selection && output[1].message == MidiMessage::noteOff &&
            output[2].role == MidiRole::trigger && output[2].message == MidiMessage::noteOn &&
            output[2].number == 40, "same-key release precedes pending start");
    require(static_cast<int>(runtime.commands().executeJson(
        R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":120})")["revision"]) == 1,
        "retime started same-key note");
    eventually([&] { return processedRender(runtime, 2, output, written, consumed) && consumed; },
               "finish started same-key note");
    require(written == 1 && output[0].role == MidiRole::trigger &&
            output[0].message == MidiMessage::noteOff && output[0].number == 40 &&
            output[0].sampleOffset == 1, "same-key note keeps its own end phase");
}

void readAheadShortWindows(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands scoreCommands(stream, converter.capabilities(), unavailable, nullptr, true);
    scoreCommands.setCandidateValidator([&](double bpm, const CandidateNext& next) {
        validateScoreSchedule(bpm, next, converter, converter.capabilities(), 48000);
    });
    const auto added = scoreCommands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4000","notes":[]},{"timeSignature":"1/4000","notes":[]},{"timeSignature":"1/4000","notes":[{"beatOffset":"0/1","duration":"1/1000","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append short-window score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start short-window score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 120, output, written, consumed) && consumed; },
              "render first short window");
    require(consumed == 120 && written == 1 && output[0].role == MidiRole::selection &&
            output[0].message == MidiMessage::noteOn && output[0].sampleOffset == 96,
            "third-window selection starts in first window");
    eventually([&] { return processedRender(runtime, 24, output, written, consumed) && consumed; },
              "render second short window");
    require(consumed == 24 && written == 0, "selection is not repeated in second short window");
    eventually([&] { return processedRender(runtime, 24, output, written, consumed) && consumed; },
              "render third short window");
    require(runtime.lastError().empty() && consumed == 24 && written == 2 &&
            output[0].role == MidiRole::selection && output[0].message == MidiMessage::noteOff &&
            output[0].sampleOffset == 0 && output[1].role == MidiRole::trigger &&
            output[1].message == MidiMessage::noteOn && output[1].number == 41 &&
            output[1].sampleOffset == 0, "selection ends and note starts at third window");
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && written; },
              "release short-window note");
    require(written == 1 && output[0].role == MidiRole::trigger &&
            output[0].message == MidiMessage::noteOff && output[0].sampleOffset == 0,
            "short-window note keeps its duration");
}

void readAheadPauseDuringSelection(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    UnavailablePlayback unavailable;
    ScoreCommands scoreCommands(stream, converter.capabilities(), unavailable, nullptr, true);
    const auto added = scoreCommands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(added["revision"]) == 1, "append pause-during-selection score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start pause-during-selection score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24060, elapsed, events);
    require(events.size() == 1 && events[0].second.role == MidiRole::selection &&
            events[0].second.message == MidiMessage::noteOn && events[0].first == 24048,
            "selection begins before pause");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause during selection");
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
              "render paused selection");
    require(written == 0, "pause does not resend or release selection");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume during selection");
    renderTo(runtime, 24096, elapsed, events);
    require(events.size() == 1, "resume preserves selection without repetition");
    renderTo(runtime, 36097, elapsed, events);
    require(runtime.lastError().empty() && events.size() == 4 &&
            events[1].second.role == MidiRole::selection &&
            events[1].second.message == MidiMessage::noteOff && events[1].first == 24096 &&
            events[2].second.role == MidiRole::trigger &&
            events[2].second.message == MidiMessage::noteOn && events[2].second.number == 41 &&
            events[2].first == 24096 && events[3].second.role == MidiRole::trigger &&
            events[3].second.message == MidiMessage::noteOff && events[3].first == 36096,
            "resumed selection produces one note of unchanged duration");
}

void delayedContinuation(const HummingbirdProfile& profile, bool replaceGeneration, bool failOldRead,
                         bool delayPublish = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/2", "singleNote", "E1", "normal"}}},
        {"1/4", {{"1/2", "1/2", "singleNote", "F1", "normal"}}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    const auto gate = [&] {
        std::unique_lock lock(mutex);
        if (entered) return;
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
        if (failOldRead) throw ScoreError("StorageError", "old continuation failed");
    };
    if (delayPublish) options.beforeContinuationPublish = gate;
    else options.beforeContinuationRead = gate;
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" +
                       batch.inserted[0].id + R"(","beatOffset":"0/1"}})";
    require(commands.executeJson(start)["error"].isVoid(), "start delayed continuation");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }), "continuation read reached test gate");
    }
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24048, elapsed, events);
    require(events.size() == 3 && events[2].first == 96 &&
            events[2].second.role == MidiRole::trigger &&
            events[2].second.message == MidiMessage::noteOn && events[2].second.number == 40,
            "held note starts while continuation is delayed");
    require(elapsed == 24048, "prepared range ends before the next possible selection");
    const auto positionBefore = commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"];
    receipt = 0;
    require(!runtime.render(128, output, written, consumed, receipt) && consumed == 0 && written == 0,
            "exhausted window does not render during delayed read");
    const auto statusWhileBlocked = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(statusWhileBlocked["state"] == "Playing" &&
            juce::JSON::toString(statusWhileBlocked["position"]) == juce::JSON::toString(positionBefore),
            "status and position remain available and unchanged during delayed read");
    if (!replaceGeneration)
    {
        {
            std::lock_guard lock(mutex);
            release = true;
        }
        cv.notify_all();
        if (failOldRead)
        {
            juce::var status;
            eventually([&] {
                status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
                return !status["lastError"].isVoid();
            }, "current continuation failure published");
            require(status["state"] == "Stopped" && status["lastError"]["code"] == "StorageError",
                    "current continuation failure stops playback");
            eventually([&] { return processedRender(runtime, 128, output, written, consumed) && written; },
                       "release held note after continuation failure");
            require(written == 1 && output[0].role == MidiRole::trigger &&
                    output[0].message == MidiMessage::noteOff && output[0].number == 40,
                    "failed continuation only releases the held note");
            return;
        }
        renderTo(runtime, 36097, elapsed, events);
        bool endedOld = false, startedNew = false;
        for (const auto& event : events)
        {
            endedOld |= event.second.role == MidiRole::trigger && event.second.message == MidiMessage::noteOff &&
                        event.second.number == 40 && event.first == 36096;
            startedNew |= event.second.role == MidiRole::trigger && event.second.message == MidiMessage::noteOn &&
                          event.second.number == 41 && event.first == 36096;
        }
        require(endedOld && startedNew && runtime.lastError().empty(),
                "delayed continuation preserves held-note end and next onset");
        return;
    }
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop accepted during delayed read");
    const auto edit = delayPublish ?
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        batch.inserted[1].id +
        R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[{"beatOffset":"1/2","duration":"1/2","kind":"singleNote","notation":"G1","articulation":"normal"}]}]}]})" :
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})";
    const auto edited = commands.executeJson(edit);
    require(static_cast<int>(edited["revision"]) == 2, "edit accepted during delayed read");
    require(commands.executeJson(start)["error"].isVoid(), "restart during delayed read");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause new generation");
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "seek new generation");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume new generation");
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    bool endedOld = false, startedNew = false;
    eventually([&] {
        if (!processedRender(runtime, 13000, output, written, consumed)) return false;
        for (std::size_t i = 0; i < written; ++i)
        {
            endedOld |= output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOff &&
                        output[i].number == 40;
            if (delayPublish)
                require(output[i].role != MidiRole::trigger || output[i].message != MidiMessage::noteOn ||
                        output[i].number != 41, "stale successful plan cannot start its old note");
            startedNew |= output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn &&
                          output[i].number == (delayPublish ? 43 : 41);
        }
        return startedNew || !runtime.lastError().empty();
    }, "new generation renders after stale continuation");
    require(endedOld && startedNew && runtime.lastError().empty(),
            "stale continuation and its failure cannot affect new generation or held-note cleanup");
}

void tailReceiptPauseTempo(const HummingbirdProfile& profile, bool fractional = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", fractional ? "2/1" : "3/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    if (fractional) stream.updateTempoMap(120, {{{first, "0/1"}, 140}}, {}, 1);
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start tail receipt score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    const auto tail = fractional ? 20667U : 24096U;
    eventually([&] { return processedRender(runtime, tail, output, written, consumed) && consumed == tail; },
               "render to held-note score tail");
    require(written == 3 && output[2].number == 40 && output[2].sampleOffset == 96,
            "held note starts at the score onset");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }), "tail worker reaches read gate");
    }
    std::uint64_t receipt = 0;
    require(runtime.render(32, output, written, consumed, receipt) && consumed == 32 && written == 0,
            "tail advances the held voice while the worker is delayed");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
            "pause while tail receipt is in flight");
    std::uint64_t blocked = 0;
    require(!runtime.render(128, output, written, consumed, blocked),
            "unconfirmed tail receipt blocks later plugin output");
    runtime.acknowledgeProcessed(receipt);
    require(commands.executeJson(std::string(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":)") +
                                 (fractional ? "2" : "1") + "}")["error"].isVoid(),
            "retime held voice while paused at the score tail");
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
               "render paused tail");
    require(written == 0, "paused tail does not advance or repeat MIDI");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume at score tail");
    const auto noteEnd = fractional ? 47926U : 95936U;
    eventually([&] { return processedRender(runtime, noteEnd + 1, output, written, consumed) && consumed; },
               "render retimed tail voice");
    require(consumed == noteEnd + 1 && written == 1 && output[0].role == MidiRole::trigger &&
            output[0].message == MidiMessage::noteOff && output[0].number == 40 &&
            output[0].sampleOffset == noteEnd && runtime.lastError().empty(),
            "tail receipt and pause preserve exact retimed duration");
}

void tailRoundedOnsetWithoutWorker(const HummingbirdProfile& profile, bool tempoWhileInFlight = false,
                                  bool tempoBeforeStart = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{
        {"1/96000", {{"1/48000", "1/12000", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start rounded tail with delayed worker");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 97, output, written, consumed) && consumed == 97; },
               "render selection before rounded tail");
    require(written == 1 && output[0].role == MidiRole::selection && output[0].sampleOffset == 49,
            "rounded tail selection is on time");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }), "rounded tail worker reaches read gate");
    }
    if (tempoBeforeStart)
    {
        require(static_cast<int>(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":60})")["revision"]) == 1,
            "accept tempo change at exhausted rounded tail before trigger");
        {
            std::lock_guard lock(mutex);
            release = true;
        }
        cv.notify_all();
    }
    std::uint64_t receipt = 0;
    if (tempoBeforeStart)
        eventually([&] { return runtime.render(1, output, written, consumed, receipt) && consumed; },
                   "render rounded tail after tempo edit");
    else
        require(runtime.render(1, output, written, consumed, receipt) && consumed == 1,
                "rounded tail trigger does not wait for worker preparation");
    require(consumed == 1 && written == 2 &&
            output[0].role == MidiRole::selection && output[0].message == MidiMessage::noteOff &&
            output[1].role == MidiRole::trigger && output[1].message == MidiMessage::noteOn &&
            output[1].number == 40 && output[1].sampleOffset == 0,
            "rounded tail trigger does not wait for worker preparation");
    if (tempoWhileInFlight)
        require(static_cast<int>(runtime.commands().executeJson(
            R"({"type":"setPlaybackTempo","expectedRevision":1,"bpm":60})")["revision"]) == 1,
            "retime rounded tail while its trigger receipt is in flight");
    runtime.acknowledgeProcessed(receipt);
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    eventually([&] { return processedRender(runtime, 3, output, written, consumed) && consumed; },
               "render rounded tail note end after delayed worker");
    require(written == 1 && output[0].message == MidiMessage::noteOff &&
            output[0].number == 40 && output[0].sampleOffset == (tempoBeforeStart ? 2U : 1U),
            "rounded tail trigger keeps its original duration");
}

void statusDuringStorageDelay(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "2/1", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool readEntered = false, releaseRead = false, storageLocked = false, releaseStorage = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        readEntered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return releaseRead; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    const auto first = batch.inserted[0].id;
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start status delay score");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return readEntered; }), "continuation read paused");
    }
    std::thread holder([&] {
        stream.validatePlaybackRange({first, "0/1"}, 1, [&](double, const CandidateNext&) {
            std::unique_lock lock(mutex);
            storageLocked = true;
            cv.notify_all();
            cv.wait(lock, [&] { return releaseStorage; });
        });
    });
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return storageLocked; }), "score storage transaction is locked");
    }
    std::atomic<bool> statusStarted{false};
    juce::var status;
    std::thread reader([&] {
        statusStarted.store(true, std::memory_order_release);
        status = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
    });
    while (!statusStarted.load(std::memory_order_acquire)) std::this_thread::yield();
    std::this_thread::sleep_for(100ms);
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    const bool rendered = processedRender(runtime, 128, output, written, consumed);
    {
        std::lock_guard lock(mutex);
        releaseStorage = true;
        releaseRead = true;
    }
    cv.notify_all();
    holder.join();
    reader.join();
    require(rendered && consumed == 128, "status storage delay must not refuse prepared audio");
    require(status["state"] == "Playing" && static_cast<int>(status["revision"]) == 1,
            "status returns the current state and revision");
}

void progressDuringStorageDelay(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start progress delay score");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed == 128; },
               "initial score block rendered");
    std::this_thread::sleep_for(100ms);
    std::mutex mutex;
    std::condition_variable cv;
    bool storageLocked = false, releaseStorage = false;
    std::thread holder([&] {
        stream.validatePlaybackRange({first, "0/1"}, 1, [&](double, const CandidateNext&) {
            std::unique_lock lock(mutex);
            storageLocked = true;
            cv.notify_all();
            cv.wait(lock, [&] { return releaseStorage; });
        });
    });
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return storageLocked; }), "score storage transaction is locked");
    }
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed == 128; },
               "prepared audio rendered with storage locked");
    std::this_thread::sleep_for(100ms);
    const bool rendered = processedRender(runtime, 128, output, written, consumed);
    {
        std::lock_guard lock(mutex);
        releaseStorage = true;
    }
    cv.notify_all();
    holder.join();
    require(rendered && consumed == 128,
            "acknowledging prepared audio must not block subsequent audio on storage");
}

void handoffDuringStorageDelay(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool ready = false, storageLocked = false, releaseStorage = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    options.beforeContinuationPublish = [&] {
        std::lock_guard lock(mutex);
        ready = true;
        cv.notify_all();
    };
    PlaybackRuntime runtime(stream, std::move(options));
    const auto first = batch.inserted[0].id;
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start handoff delay score");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return ready; }), "continuation plan prepared");
    }
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24048, elapsed, events);
    std::this_thread::sleep_for(100ms);
    std::thread holder([&] {
        stream.validatePlaybackRange({first, "0/1"}, 1, [&](double, const CandidateNext&) {
            std::unique_lock lock(mutex);
            storageLocked = true;
            cv.notify_all();
            cv.wait(lock, [&] { return releaseStorage; });
        });
    });
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return storageLocked; }), "score storage transaction is locked");
    }
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    const bool switched = processedRender(runtime, 128, output, written, consumed) && consumed == 128;
    std::this_thread::sleep_for(100ms);
    const bool rendered = processedRender(runtime, 128, output, written, consumed) && consumed == 128;
    {
        std::lock_guard lock(mutex);
        releaseStorage = true;
    }
    cv.notify_all();
    holder.join();
    require(switched && rendered, "prepared handoff must not block subsequent audio on storage");
}

void tailDuringStorageDelay(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start tail delay score");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24095, elapsed, events);
    std::this_thread::sleep_for(100ms);
    std::mutex mutex;
    std::condition_variable cv;
    bool storageLocked = false, releaseStorage = false;
    std::thread holder([&] {
        stream.validatePlaybackRange({first, "0/1"}, 1, [&](double, const CandidateNext&) {
            std::unique_lock lock(mutex);
            storageLocked = true;
            cv.notify_all();
            cv.wait(lock, [&] { return releaseStorage; });
        });
    });
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return storageLocked; }), "score storage transaction is locked");
    }
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    const bool end = processedRender(runtime, 1, output, written, consumed) && consumed == 1;
    const bool tail = processedRender(runtime, 128, output, written, consumed) && consumed == 128;
    std::this_thread::sleep_for(100ms);
    const bool continued = processedRender(runtime, 128, output, written, consumed) && consumed == 128;
    {
        std::lock_guard lock(mutex);
        releaseStorage = true;
    }
    cv.notify_all();
    holder.join();
    if (!end || !tail || !continued)
        std::cerr << "tail storage delay: end=" << end << " tail=" << tail
                  << " continued=" << continued << '\n';
    require(end && tail && continued, "tail handoff must not block ongoing voices on storage");
}

void handoffAfterBackwardSeek(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + measures[2].id +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start at third measure");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 128, elapsed, events);
    const auto seek = commands.executeJson(R"({"type":"skipPlayback","direction":"previous","measureCount":4})");
    require(seek["error"].isVoid(), "seek back to first measure");
    elapsed = 0;
    renderTo(runtime, 24200, elapsed, events);
    const auto replace = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
        measures[1].id + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[]}]}]})");
    require(replace["error"]["code"] == "PlaybackConflict",
            "handoff after backward seek retains the furthest started measure");
}

void handoffProtectsStartedMeasure(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + measures[0].id +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start at first measure");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24200, elapsed, events);
    const auto replace = [&](const std::string& id) {
        return commands.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
            id + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"1/4","notes":[]}]}]})");
    };
    require(replace(measures[1].id)["error"]["code"] == "PlaybackConflict",
            "handoff protects the newly started measure");
    require(static_cast<int>(replace(measures[2].id)["revision"]) == 2,
            "handoff does not protect an unstarted future measure");
}

void handoffPositionAfterExtraPreroll(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/2", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 0, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + measures[0].id +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start with automatic preroll");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24000, elapsed, events);
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(1, output, written, consumed, receipt) && consumed == 1; },
               "render first sample of successor");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
            "pause while successor receipt is unconfirmed");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Paused" &&
            status["position"]["measureId"] == juce::String(measures[0].id) &&
            status["position"]["beatOffset"] == "499/500",
            "handoff confirms the actual score position without automatic preroll");
    runtime.acknowledgeProcessed(receipt);
}

void delayedStorageRead(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "2/1", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool readEntered = false, releaseRead = false, storageLocked = false, releaseStorage = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        if (readEntered) return;
        readEntered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return releaseRead; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    const auto first = batch.inserted[0].id;
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start storage delay score");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return readEntered; }), "continuation is ready to read storage");
    }
    std::thread holder([&] {
        stream.validatePlaybackRange({first, "0/1"}, 1, [&](double, const CandidateNext&) {
            std::unique_lock lock(mutex);
            storageLocked = true;
            cv.notify_all();
            cv.wait(lock, [&] { return releaseStorage; });
        });
    });
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return storageLocked; }), "score storage transaction is locked");
        releaseRead = true;
    }
    cv.notify_all();
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24048, elapsed, events);
    require(events.size() == 3 && events[2].first == 96 && events[2].second.number == 40,
            "prepared score plays while storage is locked");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    const auto begin = std::chrono::steady_clock::now();
    require(!runtime.render(128, output, written, consumed, receipt) &&
            consumed == 0 && written == 0 && receipt == 0 &&
            std::chrono::steady_clock::now() - begin < 100ms,
            "blocked storage cannot block render or emit incomplete MIDI");
    {
        std::lock_guard lock(mutex);
        releaseStorage = true;
    }
    cv.notify_all();
    holder.join();
    juce::var status;
    eventually([&] {
        status = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
        return status["position"]["measureId"] == juce::String(first) &&
               status["position"]["beatOffset"] == "499/500";
    }, "storage delay preserves the last confirmed score position");
    renderTo(runtime, 24097, elapsed, events);
    require(events.size() == 6 && events[3].first == 24048 &&
            events[3].second.role == MidiRole::selection && events[4].first == 24096 &&
            events[4].second.role == MidiRole::selection && events[5].first == 24096 &&
            events[5].second.role == MidiRole::trigger && events[5].second.number == 41 &&
            runtime.lastError().empty(),
            "storage recovery preserves selection and trigger times");
}

void tempoAtDelayedWindowBoundary(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/2", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/2", "singleNote", "F1", "normal"}}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 32};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        if (entered) return;
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    const auto first = batch.inserted[0].id;
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
            R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start boundary tempo score");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }), "boundary continuation is delayed");
    }
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24048, elapsed, events);
    require(events.size() == 3 && events[2].first == 96 && events[2].second.number == 40,
            "held voice starts before boundary tempo change");
    const auto changed = commands.executeJson(
        R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
    require(static_cast<int>(changed["revision"]) == 1 &&
            changed["position"]["measureId"] == juce::String(first) &&
            changed["position"]["beatOffset"] == "499/500",
            "tempo edit is accepted at the exhausted safe boundary");
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    renderTo(runtime, 48145, elapsed, events);
    const auto has = [&](std::uint64_t at, MidiRole role, MidiMessage message, int key) {
        return std::any_of(events.begin(), events.end(), [&](const auto& event) {
            return event.first == at && event.second.role == role &&
                   event.second.message == message && event.second.number == key;
        });
    };
    if (!(runtime.lastError().empty() && has(24096, MidiRole::selection, MidiMessage::noteOn, 17) &&
            has(24144, MidiRole::selection, MidiMessage::noteOff, 17) &&
            has(24144, MidiRole::trigger, MidiMessage::noteOn, 41) &&
            has(48144, MidiRole::trigger, MidiMessage::noteOff, 40) &&
            has(48144, MidiRole::trigger, MidiMessage::noteOff, 41)))
    {
        std::cerr << "boundary tempo status: " << juce::JSON::toString(
            commands.executeJson(R"({"type":"getPlaybackStatus"})")) << '\n';
        for (const auto& event : events)
            std::cerr << "boundary tempo event: " << event.first << " role=" << int(event.second.role)
                      << " message=" << int(event.second.message) << " key=" << event.second.number << '\n';
    }
    require(runtime.lastError().empty() && has(24096, MidiRole::selection, MidiMessage::noteOn, 17) &&
            has(24144, MidiRole::selection, MidiMessage::noteOff, 17) &&
            has(24144, MidiRole::trigger, MidiMessage::noteOn, 41) &&
            has(48144, MidiRole::trigger, MidiMessage::noteOff, 40) &&
            has(48144, MidiRole::trigger, MidiMessage::noteOff, 41),
            "boundary tempo edit preserves selection, onset, and held durations");
}

void readAheadWindows(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"1/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                           batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start bounded read-ahead");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 96096, elapsed, events);
    require(events.size() == 4 && events[2].second.number == 40 && events[2].first == 96,
            "first note is played before the next measure");
    renderTo(runtime, 120196, elapsed, events);
    require(events.size() == 7 && events[6].second.number == 41 &&
            events[6].first == 120096, "worker replenishes the next bounded window");
    require(runtime.commands().executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause window test");
    eventually([&] { return processedRender(runtime, 30000, output, written, consumed); }, "render paused block");
    require(consumed == 30000 && written == 0, "paused block freezes held voice");
    require(runtime.commands().executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume window test");
    renderTo(runtime, 144097, elapsed, events);
    require(events.size() == 8 && events[7].second.number == 41 &&
            events[7].second.message == MidiMessage::noteOff && events[7].first == 144096,
            "resume preserves paused duration");
    require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop window test");
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return runtime.shutdownReady();
    }, "settle stopped window test");
}

void stopRequiresConfirmedBlock(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop without active notes");
    for (int i = 0; i < 50; ++i)
    {
        std::this_thread::sleep_for(2ms);
        require(!runtime.shutdownReady(), "empty stop requires a processed block");
    }
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, receipt); },
               "emit empty stopped block");
    require(written == 0 && !runtime.shutdownReady(), "unconfirmed empty block does not settle stop");
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "repeat stop before acknowledgement");
    runtime.acknowledgeProcessed(receipt);
    eventually([&] { return runtime.render(128, output, written, consumed, receipt); },
               "emit block for repeated stop");
    require(written == 0 && !runtime.shutdownReady(), "prior stop proof does not settle repeated stop");
    runtime.acknowledgeProcessed(receipt);
    eventually([&] { return runtime.shutdownReady(); }, "processed empty block settles latest stop");
}

void spanningReadAhead(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "6/1", "singleNote", "E1", "normal"}}},
        {"4/4", {}}}}}, 0);
    const auto first = batch.inserted[0].id, second = batch.inserted[1].id;
    stream.updateTempoMap(120, {{{second, "1/1"}, 60}}, {}, 1);
    try
    {
        const auto plan = prepareScorePlan(stream, converter, {first, "0/1"}, 1, 48000, 96, 16, PlanMode::startOrSeek);
        require(plan.plan != nullptr, "spanning plan exists");
    }
    catch (const ScoreError& e)
    {
        std::cerr << "spanning plan failed: " << e.code << '\n';
        std::exit(1);
    }
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                           R"(","beatOffset":"0/1"}})")["error"].isVoid(), "spanning start");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed); }, "spanning onset");
    require(written == 3 && output[2].number == 40 && consumed == 128, "spanning onset is rendered");
    auto changed = runtime.commands().executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":2})");
    require(static_cast<int>(changed["revision"]) == 2 && changed["position"]["beatOffset"] == "1/750",
            "first tempo change is at the next unrendered sample");
    changed = runtime.commands().executeJson(R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":2})");
    require(static_cast<int>(changed["revision"]) == 2 && changed["position"]["beatOffset"] == "1/750",
            "coalesced tempo changes preserve the same boundary");
    std::uint64_t elapsed = 128;
    std::vector<TimedMidi> events;
    renderTo(runtime, 144085, elapsed, events);
    require(events.empty(), "spanning voice survives across the retimed window");
    changed = runtime.commands().executeJson(R"({"type":"setPlaybackTempo","bpm":120,"expectedRevision":2})");
    require(static_cast<int>(changed["revision"]) == 2 && changed["position"]["measureId"] == second &&
            changed["position"]["beatOffset"] == "47999/96000",
            "spanning tempo uses next unrendered position including the preceding window's sample phase");
    renderTo(runtime, 204086, elapsed, events);
    require(events.size() == 1 && events[0].second.message == MidiMessage::noteOff &&
            events[0].second.number == 40 && events[0].first == 204085,
            "spanning note ends according to revised tempo");
}

void spanningAppendedWindows(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "10/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start append spanning voice");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 96096, output, written, consumed); }, "render to waiting");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "enter waiting with long voice");
    require(processedRender(runtime, 12000, output, written, consumed) && written == 0, "advance voice during waiting");
    const auto appended = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]},{"timeSignature":"4/4","notes":[]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append two windows");
    const auto third = appended["inserted"][1]["id"].toString().toStdString();
    const auto changed = commands.executeJson(R"({"type":"updateTempoMap","defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
                                              third + R"(","beatOffset":"0/1"},"bpm":60}],"deletePoints":[],"expectedRevision":2})");
    require(static_cast<int>(changed["revision"]) == 3, "set tempo beyond appended read-ahead");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 96000, elapsed, events);
    require(events.empty(), "held voice survives appended window");
    renderTo(runtime, 168001, elapsed, events);
    require(events.size() == 1 && events[0].second.message == MidiMessage::noteOff &&
            events[0].second.number == 40 && events[0].first == 168000,
            "future appended tempo controls held note end");
}

void waitingAppendUsesNotePreparation(HummingbirdProfile profile)
{
    profile.stageGap = 50ms;
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 9600, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before waiting");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 33600, output, written, consumed) && consumed == 33600; },
               "render empty measure");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait at score end");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append single note");
    eventually([&] { return processedRender(runtime, 2401, output, written, consumed) && consumed; },
               "render appended note preparation");
    require(runtime.lastError().empty() && consumed == 2401 && written == 3 &&
            output[0].role == MidiRole::selection && output[0].sampleOffset == 0 &&
            output[2].role == MidiRole::trigger && output[2].sampleOffset == 2400,
            "waiting append uses the single-note action lead, not the larger startup margin");
}

void waitingAppendChordWithHeldVoice()
{
    const auto profile = loadHummingbirdProfile(HUMMINGBIRD_PROFILE_PATH);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "2/1", "singleNote", "E3", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 4800, 1, 64});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start held note");
    std::array<RenderMidiEvent, 64> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 28800, output, written, consumed) && consumed == 28800; },
               "render held note to waiting");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with held note");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"chord","notation":"C","articulation":"strumDown"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append chord after waiting");
    eventually([&] { return processedRender(runtime, 33600, output, written, consumed) && consumed; },
               "render chord continuation");
    bool selection = false, shape = false, trigger = false;
    for (std::size_t i = 0; i < written; ++i)
    {
        const auto& event = output[i];
        selection |= event.role == MidiRole::selection && event.message == MidiMessage::noteOn && event.sampleOffset == 0;
        shape |= event.role == MidiRole::shape && event.message == MidiMessage::noteOn && event.sampleOffset == 480;
        trigger |= event.role == MidiRole::trigger && event.message == MidiMessage::noteOn && event.sampleOffset == 960;
    }
    require(runtime.lastError().empty() && consumed == 24960 && selection && shape && trigger,
            "waiting chord uses its 20 ms action lead");
    eventually([&] { return processedRender(runtime, 1, output, written, consumed) && written; },
               "render held note ending");
    bool heldEnd = false;
    for (std::size_t i = 0; i < written; ++i)
        heldEnd |= output[i].role == MidiRole::trigger && output[i].number == 64 &&
                   output[i].message == MidiMessage::noteOff && output[i].sampleOffset == 0;
    require(runtime.lastError().empty() && heldEnd, "waiting chord preparation extends the held voice equally");
}

void waitingAppendAtBeatZero(const HummingbirdProfile& profile, std::uint32_t tempoEditAfter = 0,
                             bool heldVoice = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = heldVoice
        ? stream.applyScoreBatch({AppendMeasures{{{"1/4", {
              {"0/1", "2/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id
        : stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before waiting append");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24096, output, written, consumed); },
               "render original measure");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait at original score end");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append beat-zero note");
    eventually([&] {
        const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] == "Playing" || !status["lastError"].isVoid();
    }, "waiting append is processed");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    if (!status["lastError"].isVoid())
        std::cerr << "waiting append failed: " << juce::JSON::toString(status["lastError"]) << '\n';
    require(status["lastError"].isVoid(), "waiting append must not fail");
    if (tempoEditAfter)
    {
        eventually([&] { return processedRender(runtime, tempoEditAfter, output, written, consumed); },
                   "render part of appended preparation");
        const auto changed = commands.executeJson(
            R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":2})");
        require(static_cast<int>(changed["revision"]) == 2, "tempo change during appended preparation");
        bool triggered = false;
        std::uint32_t renderedAfterEdit = 0;
        std::uint32_t triggerAfterEdit = 0;
        eventually([&] {
            if (!runtime.lastError().empty()) return true;
            if (!processedRender(runtime, 128, output, written, consumed)) return false;
            for (std::size_t i = 0; i < written; ++i)
                if (output[i].role == MidiRole::trigger && output[i].number == 41 &&
                    output[i].message == MidiMessage::noteOn)
                {
                    triggered = true;
                    triggerAfterEdit = renderedAfterEdit + output[i].sampleOffset;
                }
            renderedAfterEdit += consumed;
            return triggered;
        }, "tempo edit renders appended note");
        if (!runtime.lastError().empty()) std::cerr << "tempo edit failed: " << runtime.lastError() << '\n';
        require(runtime.lastError().empty() && triggered, "tempo edit preserves appended note");
        require(triggerAfterEdit == 48 - tempoEditAfter,
                "tempo edit does not repeat preparation already rendered");
        if (heldVoice)
        {
            const auto remaining = 32000 + 48 - tempoEditAfter - renderedAfterEdit;
            eventually([&] { return processedRender(runtime, remaining, output, written, consumed); },
                       "render retimed held note to score boundary");
            require(written == 0 && consumed == remaining, "retimed held note remains active");
            eventually([&] { return processedRender(runtime, 1, output, written, consumed); },
                       "finish retimed held note");
            require(written == 2 && output[0].number == 40 && output[1].number == 41 &&
                    output[0].message == MidiMessage::noteOff && output[0].sampleOffset == 0 &&
                    output[1].message == MidiMessage::noteOff && output[1].sampleOffset == 0,
                    "tempo edit retains the original held note's score end");
        }
        return;
    }
    eventually([&] { return processedRender(runtime, 128, output, written, consumed); },
               "render appended note");
    require(written == 3 && output[0].role == MidiRole::selection &&
            output[0].message == MidiMessage::noteOn && output[0].sampleOffset == 0 &&
            output[1].role == MidiRole::selection && output[1].message == MidiMessage::noteOff &&
            output[1].sampleOffset == 48 && output[2].number == 41 &&
            output[2].message == MidiMessage::noteOn && output[2].sampleOffset == 48,
            "appended note emits selection and trigger");
    if (heldVoice)
    {
        eventually([&] { return processedRender(runtime, 23920, output, written, consumed); },
                   "render up to held note end after append");
        require(written == 0 && consumed == 23920, "held note continues through the score boundary");
        eventually([&] { return processedRender(runtime, 1, output, written, consumed); },
                   "render held note end after append");
        require(written == 2 && output[0].number == 40 && output[1].number == 41 &&
                output[0].message == MidiMessage::noteOff && output[0].sampleOffset == 0 &&
                output[1].message == MidiMessage::noteOff && output[1].sampleOffset == 0,
                "waiting preparation preserves held note duration");
    }
}

void waitingAppendAppliesBeatZeroTempoBeforeNotes(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before tempo-bearing waiting append");

    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 24096, elapsed, events);
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData";
    }, "wait at the original score end");

    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","tempoChanges":[{"beatOffset":"0/1","bpm":60}],"notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/1","duration":"1/4","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append the first tempo-bearing measure");
    eventually([&] {
        const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] == "Playing" || !status["lastError"].isVoid();
    }, "resume from waiting with the new measure");

    renderTo(runtime, 72224, elapsed, events);
    std::vector<std::uint64_t> onsets;
    for (const auto& [sample, event] : events)
        if (event.role == MidiRole::trigger && event.message == MidiMessage::noteOn &&
            (event.number == 40 || event.number == 41))
            onsets.push_back(sample);

    require(runtime.lastError().empty() && onsets.size() == 2 &&
            onsets[0] == 24144 && onsets[1] == 72144 &&
            onsets[1] - onsets[0] == 48000,
            "the appended measure's beat-zero tempo controls MIDI timing from its first note");
}

void tempoEditWithSubSampleHeldNote(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/4", {
        {"0/1", "24001/24000", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start short held note");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24096, output, written, consumed); },
               "render short held note to waiting boundary");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with one sample remaining");
    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append after short held note");
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Playing" ||
               !runtime.lastError().empty();
    }, "prepare short held note continuation");
    require(runtime.lastError().empty(), "short held note continuation succeeds");
    eventually([&] { return processedRender(runtime, 24, output, written, consumed); },
               "render preparation before first tempo edit");
    auto changed = commands.executeJson(R"({"type":"setPlaybackTempo","bpm":400,"expectedRevision":2})");
    require(static_cast<int>(changed["revision"]) == 2, "shorten held note below one sample");
    eventually([&] { return processedRender(runtime, 1, output, written, consumed); },
               "render replanned preparation");
    changed = commands.executeJson(R"({"type":"setPlaybackTempo","bpm":90,"expectedRevision":2})");
    require(static_cast<int>(changed["revision"]) == 2, "edit tempo again during preparation");
    eventually([&] {
        return !runtime.lastError().empty() || processedRender(runtime, 25, output, written, consumed);
    }, "finish preparation after second tempo edit");
    if (!runtime.lastError().empty()) std::cerr << "short held note failed: " << runtime.lastError() << '\n';
    require(runtime.lastError().empty(), "zero score remainder must not fail the tempo replan");
    bool released = false;
    bool triggered = false;
    for (std::size_t i = 0; i < written; ++i)
    {
        released |= output[i].number == 40 && output[i].message == MidiMessage::noteOff &&
                    output[i].sampleOffset == 24;
        triggered |= output[i].number == 41 && output[i].message == MidiMessage::noteOn &&
                     output[i].sampleOffset == 23;
    }
    require(released && triggered, "sub-sample held remainder survives repeated preparation tempo edits");
}

void startWithoutPastNotes(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "4/1", "singleNote", "E1", "normal"},
        {"1/1", "1/2", "singleNote", "F1", "normal"},
        {"2/1", "1/1", "singleNote", "G1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                 R"(","beatOffset":"1/1"}})")["error"].isVoid(), "start inside a sustained note");
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24100, output, written, consumed) && consumed; },
               "render notes after start");
    bool past = false, atStart = false, later = false;
    for (std::size_t i = 0; i < written; ++i)
        if (output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn)
        {
            past |= output[i].number == 40;
            atStart |= output[i].number == 41 && output[i].sampleOffset == 96;
            later |= output[i].number == 43 && output[i].sampleOffset == 24096;
        }
    require(runtime.lastError().empty() && !past && atStart && later,
            "start skips past notes but plays notes at and after the requested position");
}

void seekPlaybackReleasesWithoutReplayingPastNotes(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "4/1", "singleNote", "E1", "normal"},
        {"1/1", "1/2", "singleNote", "F1", "normal"},
        {"2/1", "1/1", "singleNote", "G1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 32});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before dedicated seek");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 5000, elapsed, events);
    require(std::any_of(events.begin(), events.end(), [](const auto& event) {
                return event.second.role == MidiRole::trigger &&
                       event.second.message == MidiMessage::noteOn && event.second.number == 40;
            }), "the note before the seek is sounding");
    const auto oldNoteEndedBeforeSeek = std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.second.role == MidiRole::trigger &&
               event.second.message == MidiMessage::noteOff && event.second.number == 40;
    });
    require(!oldNoteEndedBeforeSeek, "the note before the seek remains active");

    const auto result = commands.executeJson(R"({"type":"seekPlayback","position":{"measureId":")" + id +
                                               R"(","beatOffset":"1/1"}})");
    require(result["error"].isVoid(), "seek while playing is accepted");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Playing" && status["position"]["measureId"] == juce::String(id) &&
            status["position"]["beatOffset"] == "1/1", "playing seek publishes exact position");
    const auto afterSeek = events.size();
    const auto target = elapsed + 5000;
    std::array<RenderMidiEvent, 32> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    while (elapsed < target)
    {
        eventually([&] {
            return processedRender(runtime, static_cast<std::uint32_t>(target - elapsed),
                                   output, written, consumed);
        }, "render after seek");
        for (std::size_t i = 0; i < written; ++i)
            events.emplace_back(elapsed + output[i].sampleOffset, output[i]);
        elapsed += consumed;
    }
    const auto seekEvents = events.begin() + static_cast<std::ptrdiff_t>(afterSeek);
    const auto endOldNote = std::any_of(seekEvents, events.end(), [](const auto& event) {
        return event.second.role == MidiRole::trigger && event.second.message == MidiMessage::noteOff &&
               event.second.number == 40;
    });
    const auto replayOldNote = std::any_of(seekEvents, events.end(), [](const auto& event) {
        return event.second.role == MidiRole::trigger && event.second.message == MidiMessage::noteOn &&
               event.second.number == 40;
    });
    const auto playAtTarget = std::any_of(seekEvents, events.end(), [](const auto& event) {
        return event.second.role == MidiRole::trigger && event.second.message == MidiMessage::noteOn &&
               event.second.number == 41;
    });
    require(runtime.lastError().empty() && endOldNote && !replayOldNote && playAtTarget,
            "seek releases the old note, skips its earlier onset and plays the target onset");
    juce::var advancedStatus;
    eventually([&] {
        advancedStatus = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return advancedStatus["state"] == "Playing" &&
               advancedStatus["position"]["measureId"] == juce::String(id) &&
               advancedStatus["position"]["beatOffset"] != "1/1";
    }, "confirmed playback progress replaces the selected seek position");
}

void spanningSeek(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "10/1", "singleNote", "E1", "normal"}}},
        {"4/4", {}}, {"4/4", {{"1/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    const auto second = batch.inserted[1].id, third = batch.inserted[2].id;
    stream.updateTempoMap(120, {{{third, "1/1"}, 60}}, {}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + second +
                                           R"(","beatOffset":"1/1"}})")["error"].isVoid(), "seek into held note");
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 72096, elapsed, events);
    require(events.empty(), "seek does not restore the earlier spanning note");
    renderTo(runtime, 96097, elapsed, events);
    require(events.size() == 3 && events[2].second.message == MidiMessage::noteOn &&
            events[2].second.number == 41 && events[2].first == 96096,
            "seek keeps later notes at their score positions");
}

void failedEditCapture(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "6/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start failed-edit test");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed); }, "render before rejected edit");
    const auto rejected = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":")" +
                                               first + R"(","measureCount":1,"replacementMeasures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(rejected["error"]["code"] == "PlaybackConflict", "rendered measure edit rejected");
    eventually([&] { return processedRender(runtime, 24000, output, written, consumed); },
               "render after rejected edit");
    require(written == 0, "no MIDI after rejected edit");
    const auto changed = commands.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
    require(static_cast<int>(changed["revision"]) == 1 && changed["position"]["beatOffset"] == "751/750",
            "tempo uses position after rejected edit");
    eventually([&] { return processedRender(runtime, 150000, output, written, consumed); }, "render retimed tail");
    require(consumed == 143936 && written == 0, "voice remains active at tail");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait after rejected edit");
    require(processedRender(runtime, 96001, output, written, consumed) && written == 1 &&
            output[0].message == MidiMessage::noteOff && output[0].sampleOffset == 96000,
            "failed edit did not leave a stale voice capture");
}

void stopAfterWindowFailure(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        cv.wait(lock, [&] { return release; });
        throw ScoreError("StorageError", "continuation read failed");
    };
    PlaybackRuntime runtime(stream, std::move(options));
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                           batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start failing continuation");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24097, output, written, consumed) && consumed == 24097; },
               "render completed note before failure");
    require(written == 4 && output[3].message == MidiMessage::noteOff,
            "note is released before continuation failure");
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    eventually([&] { return !runtime.lastError().empty(); }, "continuation failure surfaced");
    require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop works after a failed exhausted window");
    std::uint64_t oldReceipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, oldReceipt); },
               "emit a post-stop block even without cleanup");
    require(written == 0 && !runtime.lastError().empty() && !runtime.shutdownReady(),
            "an unconfirmed empty stop block cannot clear the failure");
    require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "another stop supersedes the pending proof");
    runtime.acknowledgeProcessed(oldReceipt);
    std::uint64_t currentReceipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, currentReceipt); },
               "emit a fresh block after the later stop");
    require(written == 0 && !runtime.lastError().empty() && !runtime.shutdownReady(),
            "the earlier stop receipt cannot clear the later stop");
    runtime.acknowledgeProcessed(currentReceipt);
    eventually([&] { return runtime.shutdownReady() && runtime.lastError().empty(); },
               "failed window can shut down cleanly");
}

void failureConfirmationKeepsOriginalError(const HummingbirdProfile& profile, int failureKind)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {}}}}}, 0);
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    std::atomic<bool> confirmationAttempted{false};
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
        if (failureKind == 0) throw ScoreError("StorageError", "original read failure");
        if (failureKind == 1) throw std::runtime_error("original preparation failure");
        throw 1;
    };
    options.beforeFailureConfirmation = [&] {
        confirmationAttempted.store(true);
        if (failureKind == 0) throw std::bad_alloc{};
        if (failureKind == 1) throw ScoreError("InvalidTempo", "secondary arithmetic failure");
        throw 2;
    };
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before double failure");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }),
                "read is parked before double-failure receipt");
    }
    const auto confirmedPosition = juce::JSON::toString(
        commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"], true);
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    require(runtime.render(128, output, written, consumed, receipt) && consumed == 128,
            "render before double failure");
    runtime.acknowledgeProcessed(receipt);
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    eventually([&] { return !runtime.lastError().empty(); }, "original failure survives confirmation failure");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(confirmationAttempted.load() && status["state"] == "Stopped" &&
            status["lastError"]["code"] == (failureKind == 0 ? "StorageError" : "InternalError") &&
            status["lastError"]["message"] == (failureKind == 0 ? "playback storage read failed" :
                                                               "playback preparation failed") &&
            juce::JSON::toString(status["position"], true) == confirmedPosition,
            "secondary failure keeps the original error and last confirmed position");
}

void releaseActiveVoiceAfterFailure(HummingbirdProfile profile)
{
    HummingbirdMidi fullConverter(profile);
    ScoreStream stream(":memory:", fullConverter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "6/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    profile.singleMaxPitch = 40;
    std::mutex readMutex;
    std::condition_variable readCv;
    bool enteredRead = false, releaseRead = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(readMutex);
        enteredRead = true;
        readCv.notify_all();
        readCv.wait(lock, [&] { return releaseRead; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before unsupported continuation");
    {
        std::unique_lock lock(readMutex);
        require(readCv.wait_for(lock, 10s, [&] { return enteredRead; }),
                "continuation is blocked before the active-voice receipt");
    }
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t initialReceipt = 0;
    eventually([&] { return runtime.render(96096, output, written, consumed, initialReceipt); },
               "render active voice");
    require(consumed == 96048 && written == 3 && output[2].number == 40 &&
            output[2].message == MidiMessage::noteOn,
            "voice remains active at window end");
    runtime.acknowledgeProcessed(initialReceipt);
    {
        std::lock_guard lock(readMutex);
        releaseRead = true;
    }
    readCv.notify_all();
    juce::var status;
    eventually([&] {
        status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["warnings"].isArray() && status["warnings"].size() == 1;
    }, "unsupported continuation is recorded as a warning");
    McpAdapter mcp(commands);
    const auto response = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"getPlaybackStatus","arguments":{}}})");
    require(response.has_value(), "MCP status response");
    const auto wrapped = juce::JSON::parse(*response);
    const auto mcpStatus = juce::JSON::parse(wrapped["result"]["content"][0]["text"].toString());
    require(mcpStatus["lastError"].isVoid() &&
            mcpStatus["warnings"][0]["code"] == "UnsupportedNotation" &&
            mcpStatus["warnings"][0]["details"][0]["measureId"] == juce::String(batch.inserted[1].id) &&
            mcpStatus["warnings"][0]["position"]["measureId"] == juce::String(batch.inserted[1].id) &&
            static_cast<int>(status["warnings"][0]["revision"]) == 1,
            "MCP exposes the recoverable continuation warning");
    require(ix::initNetSystem(), "initialize websocket network");
    {
        const auto port = ix::getFreePort();
        require(port > 0, "obtain websocket test port");
        LocalApi server(commands, port);
        require(server.start(), "start websocket test server");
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
            require(cv.wait_for(lock, 15s, [&] { return opened; }), "websocket connection");
        }
        auto call = [&](const std::string& command) {
            {
                std::lock_guard lock(mutex);
                received = false;
            }
            client.sendText(command);
            std::unique_lock lock(mutex);
            require(cv.wait_for(lock, 15s, [&] { return received; }), "websocket response");
            return juce::JSON::parse(reply);
        };
        const auto wsStatus = call(R"({"type":"getPlaybackStatus"})");
        require(wsStatus["lastError"].isVoid() &&
                wsStatus["warnings"][0]["id"] == status["warnings"][0]["id"] &&
                wsStatus["warnings"][0]["details"][0]["measureId"] ==
                    status["warnings"][0]["details"][0]["measureId"],
                "websocket and MCP expose the same warning history");
        client.stop();
    }
    ix::uninitNetSystem();
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "acknowledge failure");
    require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["lastError"].isVoid(),
            "recoverable warning does not create a fatal failure");
    std::uint64_t cleanupReceipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, cleanupReceipt) && written != 0; },
               "emit active voice cleanup");
    require(written == 1 && output[0].message == MidiMessage::noteOff && output[0].number == 40,
            "failed continuation releases existing note without new note-on");
    runtime.acknowledgeProcessed(initialReceipt);
    require(!runtime.shutdownReady() &&
            commands.executeJson(R"({"type":"getPlaybackStatus"})")["warnings"].size() == 1,
            "stale acknowledgement does not complete cleanup");
    std::uint64_t blockedReceipt = 0;
    require(!runtime.render(128, output, written, consumed, blockedReceipt),
            "unprocessed cleanup blocks later plugin blocks");
    runtime.acknowledgeProcessed(cleanupReceipt);
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped";
    },
               "stop cleanup settles after recoverable warning");
    require(processedRender(runtime, 128, output, written, consumed) && written == 0 && consumed == 128,
            "PCM timeline continues after failure cleanup");
}

void stopDuringPluginBlock(const HummingbirdProfile& profile, bool pauseFirst)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "6/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                           id + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start in-flight test");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t playingReceipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, playingReceipt); }, "begin plugin block");
    require(written == 3 && output[2].message == MidiMessage::noteOn, "block contains active note");
    std::uint64_t cleanupReceipt = 0;
    if (pauseFirst)
    {
        require(runtime.commands().executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
                "pause accepted while plugin block is pending");
        require(runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["position"].isVoid(),
                "generated but unprocessed samples are not reported as confirmed");
        runtime.acknowledgeProcessed(playingReceipt);
        eventually([&] {
            return runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "1/750";
        }, "processed block advances confirmed position despite pause");
    }
    require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop accepted while plugin block is pending");
    if (!pauseFirst)
    {
        require(!runtime.shutdownReady(), "pending block prevents shutdown");
        require(!runtime.render(128, output, written, consumed, cleanupReceipt),
                "cleanup cannot overtake the in-flight block");
        runtime.acknowledgeProcessed(playingReceipt);
    }
    eventually([&] { return runtime.render(128, output, written, consumed, cleanupReceipt) && written != 0; },
               "cleanup follows processed block");
    require(written == 1 && output[0].message == MidiMessage::noteOff && output[0].number == 40,
            "stop releases the in-flight note");
    require(!runtime.shutdownReady(), "unacknowledged cleanup prevents shutdown");
    runtime.acknowledgeProcessed(cleanupReceipt);
    eventually([&] { return runtime.shutdownReady(); }, "processed cleanup completes shutdown");
}

void playbackCapacityFailure(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "1/1", "singleNote", "E1", "normal"},
        {"1/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0).inserted[0].id;
    for (const std::size_t limit : {1, 2})
    {
        PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, limit});
        auto& commands = runtime.commands();
        require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                     id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
                "capacity-limited playback request is accepted");
        juce::var status;
        eventually([&] {
            status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
            return status["state"] == "Stopped" && !status["lastError"].isVoid();
        }, "note and MIDI event limits stop playback");
        if (status["lastError"]["code"] != "PlaybackLimitReached" ||
            static_cast<int>(status["lastError"]["revision"]) != 1)
            std::cerr << "capacity status: " << juce::JSON::toString(status) << '\n';
        require(status["lastError"]["code"] == "PlaybackLimitReached" &&
                static_cast<int>(status["lastError"]["revision"]) == 1,
                "note and MIDI event limits are classified at the public boundary");
    }
}

void failedSkipKeepsConfirmedPosition(HummingbirdProfile profile, bool skipWhileInFlight)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {}}}}}, 0);
    profile.singleMaxPitch = 40;
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 measures.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before failing skip");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }),
                "prefetch is blocked before the failing-skip receipt");
    }
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, receipt); }, "generate first note");
    if (!skipWhileInFlight)
    {
        runtime.acknowledgeProcessed(receipt);
        // The same worker prepares successors and confirms receipts.
        {
            std::lock_guard lock(mutex);
            release = true;
        }
        cv.notify_all();
        eventually([&] {
            return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "1/750";
        }, "first position is confirmed");
    }
    // Inject a score/profile mismatch that public writes would reject.
    stream.applyScoreBatch({ReplaceMeasureRange{measures.inserted[1].id, 1, {
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 1);
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "skip request is accepted");
    if (skipWhileInFlight) runtime.acknowledgeProcessed(receipt);
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    juce::var status;
    eventually([&] {
        status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["warnings"].isArray() && status["warnings"].size() == 1;
    }, "skipped plan records unsupported event warning");
    require(status["lastError"].isVoid() && status["state"] == "Playing" &&
            status["warnings"][0]["code"] == "UnsupportedNotation" &&
            status["warnings"][0]["position"]["measureId"] == juce::String(measures.inserted[1].id),
            "skipping an unsupported event remains nonfatal and identifies its target");
}

void pausedSkipReportsTarget(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {}}}}}, 0);
    profile.singleMaxPitch = 40;
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        std::unique_lock lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release; });
    };
    PlaybackRuntime runtime(stream, std::move(options));
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 measures.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before paused skip");
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }),
                "prefetch is blocked before the paused-skip receipt");
    }
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed); },
               "process first note before paused skip");
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "1/750";
    }, "position before paused skip is confirmed");
    {
        std::lock_guard lock(mutex);
        entered = false;
        release = false;
    }
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause before skip");
    // Pause invalidates the prepared successor. Park its replacement read only
    // after the initial receipt has been confirmed, before injecting bad data.
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 10s, [&] { return entered; }),
                "paused successor read is blocked before skip");
    }
    stream.applyScoreBatch({ReplaceMeasureRange{measures.inserted[1].id, 1, {
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 1);
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "paused skip is accepted");
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    cv.notify_all();
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        for (std::size_t i = 0; i < written; ++i)
            require(output[i].message != MidiMessage::noteOn, "failed paused seek emits no new notes");
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["warnings"].size() == 1;
    }, "unsupported paused target is warned after seek");
    const auto failed = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(failed["state"] == "Paused" && failed["lastError"].isVoid() &&
            failed["warnings"][0]["position"]["measureId"] == juce::String(measures.inserted[1].id),
            "paused seek skips the unsupported event without a fatal error");
}

void waitingRewindStartsImmediately(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    const auto first = measures.inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before waiting rewind");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24096, output, written, consumed); },
               "render first measure before waiting rewind");
    eventually([&] { return processedRender(runtime, 24096, output, written, consumed); },
               "render final measure before waiting rewind");
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData";
    }, "wait at score end before rewind");
    require(commands.executeJson(
        R"({"type":"skipPlayback","direction":"previous","measureCount":1})")["error"].isVoid(),
        "rewind while waiting");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"].toString().toStdString() == first &&
            status["position"]["beatOffset"] == "0/1",
            "waiting rewind starts immediately at the selected position");
}

void pausedWaitingRewindResumesAtSelectedPosition(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}}}}, 0).inserted;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    const auto first = measures.front().id;
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before paused waiting rewind");

    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] {
        processedRender(runtime, 24096, output, written, consumed);
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData";
    }, "render to the score tail before paused waiting rewind");

    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(),
            "pause while waiting before rewind");
    require(commands.executeJson(
        R"({"type":"skipPlayback","direction":"previous","measureCount":1})")["error"].isVoid(),
        "rewind while paused and waiting");
    auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Paused" &&
            status["position"]["measureId"] == juce::String(first) &&
            status["position"]["beatOffset"] == "0/1",
            "paused waiting rewind selects the first measure");

    std::this_thread::sleep_for(20ms);
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(),
            "resume after waiting-skip cleanup");
    status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"] == juce::String(first) &&
            status["position"]["beatOffset"] == "0/1",
            "resume exposes the selected position");

    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] != "Playing" ||
               status["position"]["measureId"] != juce::String(first) ||
               status["position"]["beatOffset"] != "0/1" ||
               !status["lastError"].isVoid();
    }, "advance playback from the selected position without an append");
    if (!status["lastError"].isVoid())
        std::cerr << juce::JSON::toString(status) << '\n';
    require(status["state"] == "Playing" && status["lastError"].isVoid() &&
            status["position"]["measureId"] == juce::String(first) &&
            status["position"]["beatOffset"] != "0/1",
            "playback advances from the selected position without an append");
}

void skipPastScoreTailWaitsForAppend(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream exactTailStream(":memory:", converter.capabilities());
    const auto exactTailMeasures = exactTailStream.applyScoreBatch({AppendMeasures{{
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}, {"1/4", {}},
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0).inserted;
    PlaybackRuntime exactTailRuntime(exactTailStream, {profile, 48000, 96, 1, 16});
    auto& exactTailCommands = exactTailRuntime.commands();
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    const auto getExactTailStatus = [&] {
        std::uint64_t receipt = 0;
        if (exactTailRuntime.render(128, output, written, consumed, receipt))
            exactTailRuntime.acknowledgeProcessed(receipt);
        return exactTailCommands.executeJson(R"({"type":"getPlaybackStatus"})");
    };
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" +
                       exactTailMeasures.front().id + R"(","beatOffset":"0/1"}})";
    require(exactTailCommands.executeJson(start)["error"].isVoid(),
            "start before checking skip boundaries");

    require(exactTailCommands.executeJson(
        R"({"type":"skipPlayback","direction":"next","measureCount":4})")["error"].isVoid(),
        "skip to an existing measure");
    juce::var status;
    eventually([&] {
        status = getExactTailStatus();
        return status["position"]["measureId"] == juce::String(exactTailMeasures[4].id);
    }, "confirm position after skipping to an existing measure");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"] == juce::String(exactTailMeasures[4].id),
            "skip to an existing measure continues playing");

    require(exactTailCommands.executeJson(
        R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
        "skip to the next existing measure");
    eventually([&] {
        status = getExactTailStatus();
        return status["position"]["measureId"] == juce::String(exactTailMeasures[5].id);
    }, "confirm position after skipping to the next existing measure");
    require(exactTailCommands.executeJson(
        R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
        "skip exactly to the final measure");
    eventually([&] {
        status = getExactTailStatus();
        return status["position"]["measureId"] == juce::String(exactTailMeasures.back().id);
    }, "confirm position after skipping exactly to the final measure");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"] == juce::String(exactTailMeasures.back().id),
            "skip exactly to the final measure continues playing");

    ScoreStream overshootStream(":memory:", converter.capabilities());
    const auto measures = overshootStream.applyScoreBatch({AppendMeasures{{
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}, {"1/4", {}},
        {"1/4", {}}, {"1/4", {}}, {"1/4", {}}}}}, 0).inserted;
    PlaybackRuntime overshootRuntime(overshootStream, {profile, 48000, 96, 1, 16});
    auto& commands = overshootRuntime.commands();
    const auto overshootStart = R"({"type":"startPlayback","position":{"measureId":")" +
                                measures.front().id + R"(","beatOffset":"0/1"}})";
    require(commands.executeJson(overshootStart)["error"].isVoid(),
            "start before overshooting the tail");
    require(commands.executeJson(
        R"({"type":"skipPlayback","direction":"next","measureCount":8})")["error"].isVoid(),
        "skip beyond the final measure");
    status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "WaitingForData",
            "overshooting the final measure waits for more data");
    require(status["position"]["measureId"] == juce::String(measures.back().id),
            "overshooting reports the final measure position");

    require(commands.executeJson(
        R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
        "skip forward while waiting");
    status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["state"] == "WaitingForData" &&
            status["position"]["measureId"] == juce::String(measures.back().id),
            "forward skip while waiting preserves the post-score position");

    const auto appended = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append after tail skip");
    const auto appendedId = appended["inserted"][0]["id"].toString();
    eventually([&] {
        status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] == "Playing" ||
               !status["lastError"].isVoid();
    }, "resume after appending beyond the skipped tail");
    require(status["state"] == "Playing" &&
            status["position"]["measureId"] == appendedId,
            "append resumes at the first new measure");
}

void waitingSkipReleasesVoice(const HummingbirdProfile& profile, bool appendImmediately = false)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "4/1", "singleNote", "E1", "normal"}}},
        {"1/4", {}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
        measures.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before waiting skip");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t elapsed = 0;
    std::vector<TimedMidi> events;
    renderTo(runtime, 48096, elapsed, events);
    require(events.size() == 3 && events[2].first == 96 &&
            events[2].second.role == MidiRole::trigger && events[2].second.number == 40 &&
            events[2].second.message == MidiMessage::noteOn,
            "voice remains active through both measures");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "wait with active voice");
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"previous","measureCount":1})")["error"].isVoid(),
            "skip while waiting");
    if (appendImmediately)
        require(static_cast<int>(commands.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})")["revision"]) == 2,
            "append immediately after waiting skip");
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && (consumed || written); },
               "render after waiting skip");
    bool released = false;
    for (std::size_t i = 0; i < written; ++i)
        released |= output[i].role == MidiRole::trigger && output[i].number == 40 &&
                    output[i].message == MidiMessage::noteOff;
    require(released && runtime.lastError().empty() &&
            (appendImmediately || commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Playing"),
            "waiting rewind releases the held voice and starts playback");
    if (appendImmediately)
    {
        bool restarted = false;
        eventually([&] {
            if (processedRender(runtime, 128, output, written, consumed))
                for (std::size_t i = 0; i < written; ++i)
                    restarted |= output[i].role == MidiRole::trigger && output[i].number == 40 &&
                                 output[i].message == MidiMessage::noteOn;
            return restarted || !runtime.lastError().empty();
        }, "append resumes selected position after skip cleanup");
        require(restarted && runtime.lastError().empty(), "append starts only after releasing the prior voice");
    }
}

void skipWithoutPastNotes(const HummingbirdProfile& profile, bool paused)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "8/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
        measures.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before skip");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 128, output, written, consumed) && written == 3; },
               "render active note before skip");
    if (paused)
        require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause before skip");
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "skip to next measure");
    bool released = false;
    eventually([&] {
        if (processedRender(runtime, 128, output, written, consumed))
            for (std::size_t i = 0; i < written; ++i)
                released |= output[i].role == MidiRole::trigger && output[i].number == 40 &&
                            output[i].message == MidiMessage::noteOff;
        return released || !runtime.lastError().empty();
    }, "skip releases the sounding note");
    require(released && runtime.lastError().empty(), "skip ends active note");
    if (paused)
    {
        require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Paused",
                "paused skip stays paused");
        require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume after skip");
    }
    bool past = false, target = false;
    eventually([&] {
        if (processedRender(runtime, 128, output, written, consumed))
            for (std::size_t i = 0; i < written; ++i)
                if (output[i].role == MidiRole::trigger && output[i].message == MidiMessage::noteOn)
                {
                    past |= output[i].number == 40;
                    target |= output[i].number == 41;
                }
        return target || !runtime.lastError().empty();
    }, "render skipped target");
    require(runtime.lastError().empty() && !past && target, "skip plays target without restoring past note");
}

void waitingPauseKeepsPosition(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before waiting pause");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 1000000, output, written, consumed) && consumed; },
               "render to score end");
    juce::var waiting;
    eventually([&] {
        waiting = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return waiting["state"] == "WaitingForData";
    }, "reach waiting state before pause");
    const auto position = juce::JSON::toString(waiting["position"]);
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause waiting state");
    const auto paused = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(paused["state"] == "Paused" && juce::JSON::toString(paused["position"]) == position,
            "pausing at the tail does not rewind the reported position");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume waiting state");
    const auto resumed = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(resumed["state"] == "WaitingForData" && juce::JSON::toString(resumed["position"]) == position,
            "resuming at the tail preserves the reported position");
}

void failedAppendedWindowKeepsTail(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    profile.singleMaxPitch = 40;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before waiting");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return processedRender(runtime, 24096, output, written, consumed); },
               "process final block");
    eventually([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
               "enter waiting after final block");
    const auto waiting = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(waiting["position"]["measureId"] == juce::String(first) &&
            waiting["position"]["beatOffset"] == "23999/24000",
            "waiting retains the last processed sample position");
    const auto appended = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    require(appended["error"]["code"] == "UnsupportedNotation",
            "append rejects notation unsupported by the active profile");
    const auto failed = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(failed["lastError"].isVoid() &&
            failed["position"]["measureId"] == waiting["position"]["measureId"] &&
            failed["position"]["beatOffset"] == waiting["position"]["beatOffset"],
            "rejected append retains processed tail");
}

void stoppedInFlightBlockKeepsHistory(HummingbirdProfile profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {}}}}}, 0);
    profile.singleMaxPitch = 40;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 measures.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before skip and stop");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, receipt); }, "generate in-flight note");
    stream.applyScoreBatch({ReplaceMeasureRange{measures.inserted[1].id, 1, {
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 1);
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "skip while block is in flight");
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop after skip");
    require(!runtime.shutdownReady(), "unacknowledged block prevents stop completion");
    runtime.acknowledgeProcessed(receipt);
    runtime.acknowledgeProcessed(receipt);
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return runtime.shutdownReady();
    }, "stop cleanup processed");
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 measures.inserted[1].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "restart at unsupported note");
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["warnings"].size() == 1;
    }, "restart records unsupported event warning");
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["lastError"].isVoid() && status["warnings"][0]["position"]["measureId"] ==
            juce::String(measures.inserted[1].id), "restart warning preserves its source position");
}

void staleReceiptCannotRewindAfterSkip(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                 measures.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start before successful skip");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t oldReceipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, oldReceipt); }, "generate old block");
    require(commands.executeJson(R"({"type":"skipPlayback","direction":"next","measureCount":1})")["error"].isVoid(),
            "skip while old block is in flight");
    runtime.acknowledgeProcessed(oldReceipt);
    eventually([&] {
        return processedRender(runtime, 128, output, written, consumed) && consumed == 128;
    }, "process new plan");
    eventually([&] {
        const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["position"]["measureId"] == juce::String(measures.inserted[1].id) &&
               status["position"]["beatOffset"] == "1/750";
    }, "new plan position confirmed");
    runtime.acknowledgeProcessed(oldReceipt);
    const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
    require(status["position"]["measureId"] == juce::String(measures.inserted[1].id) &&
            status["position"]["beatOffset"] == "1/750", "duplicate old receipt cannot rewind new position");
}

void pauseAndResumeBeforeAcknowledgement(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    auto& commands = runtime.commands();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start before pause");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, receipt); }, "generate block before pause");
    require(commands.executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause in-flight block");
    require(commands.executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume in-flight block");
    runtime.acknowledgeProcessed(receipt);
    eventually([&] {
        const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] == "Playing" && status["position"]["beatOffset"] == "1/750";
    }, "processed position survives pause and resume");
}

void playbackStoredDataFailure(const HummingbirdProfile& profile, int mode)
{
    const auto file = juce::File::createTempFile(".sqlite");
    const auto archive = juce::File(file.getFullPathName() + ".archive");
    StorageOptions options;
    options.archiveDirectory = archive.getFullPathName().toStdString();
    {
        HummingbirdMidi converter(profile);
        ScoreStream stream(file.getFullPathName().toStdString(), converter.capabilities(), options);
        const auto batch = stream.applyScoreBatch({AppendMeasures{{
            {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
            {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
        sqlite3* db = nullptr;
        require(sqlite3_open(file.getFullPathName().toRawUTF8(), &db) == SQLITE_OK, "open isolated test database");
        sqlite3_stmt* statement = nullptr;
        require(sqlite3_prepare_v2(db, "UPDATE measures SET data=? WHERE id=?", -1, &statement, nullptr) == SQLITE_OK,
                "prepare corrupt second measure");
        std::string blob(1, '\0');
        if (mode)
        {
            blob.clear();
            const std::array<std::string, 6> fields{"4/4", mode == 1 ? "bad" : "0/1",
                                                   mode == 2 || mode == 3 ? "bad" : "1/1", "singleNote",
                                                   mode == 3 ? "Z9" : "F1", "normal"};
            for (const auto& value : fields)
            {
                const auto size = static_cast<std::uint64_t>(value.size());
                for (int i = 0; i < 8; ++i) blob.push_back(static_cast<char>(size >> (8 * i)));
                blob += value;
            }
        }
        require(sqlite3_bind_blob(statement, 1, blob.data(), static_cast<int>(blob.size()), SQLITE_TRANSIENT) == SQLITE_OK &&
                sqlite3_bind_text(statement, 2, batch.inserted[1].id.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
                sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(db) == 1, "inject isolated storage corruption");
        sqlite3_finalize(statement);
        sqlite3_close(db);
        PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
        auto& commands = runtime.commands();
        const auto startId = mode == 2 ? batch.inserted[1].id : batch.inserted[0].id;
        const auto startOffset = mode == 2 ? "1/1" : "0/1";
        require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                     startId + R"(","beatOffset":")" + startOffset + R"("}})")["error"].isVoid(),
                "start before corrupt continuation");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        if (mode == 2)
        {
            eventually([&] { return processedRender(runtime, 128, output, written, consumed) && consumed; },
                       "render past the malformed earlier note");
            require(written == 0 && runtime.lastError().empty(),
                    "a note before the start is not restored or validated for playback");
        }
        else
        {
            eventually([&] { return processedRender(runtime, 96096, output, written, consumed); },
                       "render valid first measure");
            eventually([&] {
                const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
                if (status["state"] != "Stopped") return false;
                if (!mode)
                    return status["lastError"]["code"] == "StorageError" &&
                           status["lastError"]["message"] == "playback storage read failed";
                return status["lastError"]["code"] == "InvalidScore" &&
                       static_cast<int>(status["lastError"]["revision"]) == 1 &&
                       status["lastError"]["details"][0]["measureId"] == juce::String(batch.inserted[1].id) &&
                       static_cast<int>(status["lastError"]["details"][0]["noteIndex"]) == 0;
            }, "malformed stored continuation is classified at the public boundary");
        }
    }
    require(file.deleteFile(), "remove isolated test database");
    require(!archive.exists() || archive.deleteFile(), "remove empty test archive directory");
}

void hostFailureLatches(const HummingbirdProfile& profile, bool inFlight)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "2/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
    auto& commands = runtime.commands();
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" + id +
                       R"(","beatOffset":"0/1"}})";
    std::uint64_t receipt = 0;
    if (inFlight)
    {
        require(commands.executeJson(start)["error"].isVoid(), "start host failure test");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        eventually([&] { return processedRender(runtime, 128, output, written, consumed); },
                   "render confirmed host block");
        eventually([&] {
            return commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "1/750";
        }, "confirmed host position");
        eventually([&] { return runtime.render(128, output, written, consumed, receipt); },
                   "render unconfirmed host block");
        require(receipt != 0, "host block has receipt");
        require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "stop before host failure");
    }
    runtime.notifyHostFailure();
    eventually([&] {
        const auto status = commands.executeJson(R"({"type":"getPlaybackStatus"})");
        return status["state"] == "Stopped" && status["lastError"]["code"] == "InternalError";
    }, "host failure publishes stopped error");
    runtime.acknowledgeProcessed(receipt);
    if (inFlight)
        require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["position"]["beatOffset"] == "1/750",
                "failed block does not advance confirmed position");
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "explicit stop after host failure");
    for (int i = 0; i < 80; ++i)
        require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "repeated stop remains available after host failure");
    std::this_thread::sleep_for(50ms);
    require(!runtime.shutdownReady() &&
            commands.executeJson(R"({"type":"getPlaybackStatus"})")["lastError"]["code"] == "InternalError" &&
            commands.executeJson(start)["error"]["code"] == "InvalidPlaybackState",
            "host failure remains latched after stop and late acknowledgement");
}

void captureStopOrdering(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    CaptureGate gate;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16}, nullptr, &gate);
    auto& commands = runtime.commands();
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" + id +
                       R"(","beatOffset":"0/1"}})";
    auto reservation = gate.tryReserve();
    require(reservation && reservation->tryBeginCapture(), "begin held capture");
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop accepted during capture");
    require(commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData",
            "stop is deferred until capture returns");
    require(commands.executeJson(start)["error"]["code"] == "PluginStateBusy",
            "capture blocks playback start");
    reservation.reset();
    eventually([&] {
        return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped";
    }, "deferred stop applied");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    std::uint64_t receipt = 0;
    eventually([&] { return runtime.render(128, output, written, consumed, receipt); },
               "first stop block issued");
    require(commands.executeJson(start)["error"]["code"] == "PluginStateBusy",
            "start blocked until stop receipt");
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "later stop accepted before first receipt");
    runtime.acknowledgeProcessed(receipt);
    require(commands.executeJson(start)["error"]["code"] == "PluginStateBusy",
            "older receipt does not release later stop");
    eventually([&] {
        if (runtime.render(128, output, written, consumed, receipt))
        {
            const auto response = commands.executeJson(start);
            runtime.acknowledgeProcessed(receipt);
            if (response["error"].isVoid()) return true;
            require(response["error"]["code"] == "PluginStateBusy", "start waits for stop");
        }
        else if (commands.executeJson(start)["error"].isVoid()) return true;
        return false;
    }, "start allowed after latest stop receipt");
}

void captureStopCancellationAndFailure(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    CaptureGate gate;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16}, nullptr, &gate);
    auto& commands = runtime.commands();
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" + id +
                       R"(","beatOffset":"0/1"}})";
    auto reservation = gate.tryReserve();
    require(reservation.has_value(), "reserve before capture");
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop accepted before capture");
    require(reservation->cancelled() && !reservation->tryBeginCapture(),
            "stop cancels capture before plugin entry");
    reservation.reset();
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] {
        processedRender(runtime, 128, output, written, consumed);
        return runtime.shutdownReady() && gate.tryMutation().has_value();
    }, "cancelled capture releases stop after receipt");
    runtime.notifyHostFailure();
    require(commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid() &&
            commands.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop remains accepted after host failure");
    require(commands.executeJson(start)["error"]["code"] == "InvalidPlaybackState",
            "host failure prevents restart without fabricating a receipt");
    const auto edited = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    require(static_cast<int>(edited["revision"]) == 2, "score remains editable after host failure");
    require(!runtime.shutdownReady(), "host failure cannot confirm stop");
}

int main(int argc, char** argv) try
{
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}};
    if (argc == 2 && std::string(argv[1]) == "--cross-measure-connections")
    {
        crossMeasureConnections();
        approvedPlayKeysAndTrillRoundTrip();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delete-played")
    {
        playedDeletionRejectsHeldConflict(profile, 0);
        playedDeletionRejectsHeldConflict(profile, 1);
        playedDeletionRejectsHeldConflict(profile, 2);
        playedDeletionRetimesHeldVoice(profile, false);
        playedDeletionRetimesHeldVoice(profile, true);
        playedDeletionRetimesHeldVoice(profile, false, true);
        playedDeletionRetimesHeldVoice(profile, true, true);
        deleteArchivedPlayedMeasure(profile);
        playedDeletionAtBoundary(profile);
        playedDeletionDuringReceipt(profile);
        playedDeletionAfterRewind(profile);
        playedDeletionAfterPausedForwardSeek(profile, false);
        playedDeletionAfterPausedForwardSeek(profile, true);
        deletePlayedMeasure(profile, false);
        deletePlayedMeasure(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delete-future")
    {
        deleteFutureMeasure(profile, false);
        deleteFutureMeasure(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--paused-empty-waiting-conflict")
    {
        pausedWaitingRejectsHeldConflict(profile, false);
        pausedWaitingRejectsHeldConflict(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--paused-waiting-current")
    {
        pausedWaitingProtectsCurrentAfterDeletion(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delete-waiting")
    {
        deleteWaitingMeasures(profile);
        deleteWaitingAndAppendHeld(profile, false);
        deleteWaitingAndAppendHeld(profile, true);
        deleteWaitingPending(profile);
        deleteWaitingPart(profile, false);
        deleteWaitingPart(profile, true);
        deleteFutureWithCarriedPending(profile);
        deleteOtherWaitingMeasureKeepsPending(profile);
        deleteWaitingTailWithQueuedAppend(profile, false);
        deleteWaitingTailWithQueuedAppend(profile, true);
        waitingDeletionAtomicMcp(profile);
        waitingDeletesTransientAppendMcp(profile, false);
        waitingDeletesTransientAppendMcp(profile, true);
        waitingDeletionRejectsHeldConflict(profile);
        waitingDeletionRejectsHeldPreparationConflict(profile, false, false);
        waitingDeletionRejectsHeldPreparationConflict(profile, true, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delete-boundary")
    {
        protectCurrentBoundary(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--released-chord")
    {
        releasedChordPlayback();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--released-chord-minimal")
    {
        releasedChordPlayback(true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--private-play-key")
    {
        privatePlayKey(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--private-candidates")
    {
        privateCandidates();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--future-range")
    {
        futureRangeConflict(profile);
        websocketSeekRange(profile);
        futureRangeCapacity(profile);
        futureRangeProfile(profile);
        pastRangeIsIgnored(profile);
        fixedStartPhase(profile);
        futureRangeReadFailure(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--invalid-tempo-position")
    {
        invalidSavedTempoPosition(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--current-tempo")
    {
        currentTempoIsRuntimeState(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--read-ahead-boundary")
    {
        readAheadBoundaryOnset(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--mixed-boundary")
    {
        readAheadMixedHeld();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--fractional-continuous")
    {
        fractionalContinuousTiming();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-receipt-pause-tempo")
    {
        tailReceiptPauseTempo(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-fractional-receipt-tempo")
    {
        tailReceiptPauseTempo(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-rounded-worker-delay")
    {
        tailRoundedOnsetWithoutWorker(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-rounded-inflight-tempo")
    {
        tailRoundedOnsetWithoutWorker(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-rounded-boundary-tempo")
    {
        tailRoundedOnsetWithoutWorker(profile, false, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--status-storage-delay")
    {
        statusDuringStorageDelay(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--progress-storage-delay")
    {
        progressDuringStorageDelay(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--handoff-storage-delay")
    {
        handoffDuringStorageDelay(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-storage-delay")
    {
        tailDuringStorageDelay(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--handoff-backward-seek")
    {
        handoffAfterBackwardSeek(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--handoff-edit-guard")
    {
        handoffProtectsStartedMeasure(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--handoff-extra-preroll")
    {
        handoffPositionAfterExtraPreroll(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delayed-storage")
    {
        delayedStorageRead(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delayed-boundary-tempo")
    {
        tempoAtDelayedWindowBoundary(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail")
    {
        roundedTailOnset(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-append")
    {
        roundedTailOnset(profile, RoundedTailCase::append);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-pause")
    {
        roundedTailOnset(profile, RoundedTailCase::pause);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-tempo")
    {
        roundedTailOnset(profile, RoundedTailCase::tempo);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-appended-tempo")
    {
        roundedTailOnset(profile, RoundedTailCase::appendedTempo);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-fractional-tempo")
    {
        roundedTailOnset(profile, RoundedTailCase::fractionalTempo);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-repeat-tempo")
    {
        roundedTailOnset(profile, RoundedTailCase::repeatTempo);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-stop")
    {
        roundedTailOnset(profile, RoundedTailCase::stop);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-fractional-phase")
    {
        roundedTailOnset(profile, RoundedTailCase::fractionalPhase);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-skip")
    {
        roundedTailOnset(profile, RoundedTailCase::skip);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-host-failure")
    {
        roundedTailOnset(profile, RoundedTailCase::hostFailure);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-tempo-after-start")
    {
        roundedTailOnset(profile, RoundedTailCase::tempoAfterStart);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--rounded-tail-same-key")
    {
        roundedTailSameKey(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--precise-tempo")
    {
        preciseTempoPlayback(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--maximum-precision-tempo")
    {
        preciseTempoPlayback(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--short-window-lead")
    {
        readAheadShortWindows(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--pause-selection")
    {
        readAheadPauseDuringSelection(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--delayed-continuation")
    {
        delayedContinuation(profile, false, false);
        delayedContinuation(profile, false, true);
        delayedContinuation(profile, true, false);
        delayedContinuation(profile, true, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--stale-success-continuation")
    {
        delayedContinuation(profile, true, false, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--seek-no-restore")
    {
        startWithoutPastNotes(profile);
        waitingSkipReleasesVoice(profile);
        waitingSkipReleasesVoice(profile, true);
        skipWithoutPastNotes(profile, false);
        skipWithoutPastNotes(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--seek-playback")
    {
        seekPlaybackReleasesWithoutReplayingPastNotes(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--fractional-tempo-windows")
    {
        fractionalTempoWindows();
        fractionalTempoWindows(1);
        fractionalTempoWindows(2);
        fractionalWaitingContinuation(profile);
        fractionalWaitingContinuation(profile, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--dense-tempo")
    {
        stoppedTempoDensePlayback();
        denseLiveTempoPlayback();
        denseLiveTempoPlayback(true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--stopped-tempo")
    {
        stoppedTempoPlayback();
        stoppedTempoDensePlayback();
        denseLiveTempoPlayback();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--paused-skip")
    {
        pausedSkipReportsTarget(profile);
        waitingPauseKeepsPosition(profile);
        waitingRewindStartsImmediately(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--waiting-rewind")
    {
        waitingRewindStartsImmediately(profile);
        pausedWaitingRewindResumesAtSelectedPosition(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--skip-confirmation")
    {
        failedSkipKeepsConfirmedPosition(profile, false);
        failedSkipKeepsConfirmedPosition(profile, true);
        pausedSkipReportsTarget(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--skip-past-tail")
    {
        skipPastScoreTailWaitsForAppend(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--continuation-failure-confirmation")
    {
        releaseActiveVoiceAfterFailure(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--failure-confirmation-exception")
    {
        for (int kind = 0; kind != 3; ++kind)
            failureConfirmationKeepsOriginalError(profile, kind);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--initial-append")
    {
        initialAppendPlayback(profile);
        initialAppendSkipsStoredScore(profile);
        initialPausedAppend(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--explicit-note-map")
    {
        explicitMappingAndLegacyDatabase();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--capture-stop")
    {
        captureStopOrdering(profile);
        captureStopCancellationAndFailure(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--waiting-append-onset")
    {
        waitingAppendUsesNotePreparation(profile);
        waitingAppendChordWithHeldVoice();
        waitingAppendAtBeatZero(profile);
        waitingAppendAtBeatZero(profile, 0, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--waiting-append-tempo")
    {
        waitingAppendAtBeatZero(profile, 12);
        waitingAppendAtBeatZero(profile, 32);
        waitingAppendAtBeatZero(profile, 12, true);
        waitingAppendAtBeatZero(profile, 32, true);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--waiting-append-tempo-event")
    {
        waitingAppendAppliesBeatZeroTempoBeforeNotes(profile);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--waiting-append-short-voice")
    {
        tempoEditWithSubSampleHeldNote(profile);
        return 0;
    }
    pausedSkipReportsTarget(profile);
    waitingPauseKeepsPosition(profile);
    initialAppendPlayback(profile);
    initialAppendSkipsStoredScore(profile);
    initialPausedAppend(profile);
    explicitMappingAndLegacyDatabase();
    targetProfileScheduling();
    chordStartPreparation();
    stoppedTempoPlayback();
    stoppedTempoDensePlayback();
    denseLiveTempoPlayback();
    denseLiveTempoPlayback(true);
    fractionalTempoWindows();
    fractionalTempoWindows(1);
    fractionalTempoWindows(2);
    fractionalWaitingContinuation(profile);
    fractionalWaitingContinuation(profile, true);
    spanningReadAhead(profile);
    spanningAppendedWindows(profile);
    waitingAppendUsesNotePreparation(profile);
    waitingAppendChordWithHeldVoice();
    waitingAppendAtBeatZero(profile);
    waitingAppendAtBeatZero(profile, 0, true);
    waitingAppendAtBeatZero(profile, 12);
    waitingAppendAtBeatZero(profile, 32);
    waitingAppendAtBeatZero(profile, 12, true);
    waitingAppendAtBeatZero(profile, 32, true);
    tempoEditWithSubSampleHeldNote(profile);
    startWithoutPastNotes(profile);
    waitingSkipReleasesVoice(profile);
    waitingSkipReleasesVoice(profile, true);
    skipWithoutPastNotes(profile, false);
    skipWithoutPastNotes(profile, true);
    spanningSeek(profile);
    failedEditCapture(profile);
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"4/4", {
        {"0/1", "6/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    {
        PlaybackRuntime runtime(stream, {profile, 48000, 96, 2, 16});
        auto& api = runtime.commands();
        require(!runtime.initialization().empty(), "host can obtain injected profile initialization");
        const auto start = R"({"type":"startPlayback","position":{"measureId":")" + first +
                           R"(","beatOffset":"0/1"}})";
        require(api.executeJson(start)["error"].isVoid(), "start command");
        std::array<RenderMidiEvent, 32> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        auto render = [&](std::uint32_t frames) {
            rendering = true;
            const auto ok = processedRender(runtime, frames, output, written, consumed);
            rendering = false;
            return ok;
        };
        eventually([&] { return render(128); }, "automatic start");
        require(written == 3 && output[2].number == 40 && output[2].sampleOffset == 96,
                "injected profile reaches mock renderer");
        eventually([&] {
            const auto playingStatus = api.executeJson(R"({"type":"getPlaybackStatus"})");
            return playingStatus["position"]["beatOffset"] == "1/750" && playingStatus["lastError"].isVoid();
        }, "worker updates playback position without status-side clock tracking");
        auto result = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
        require(static_cast<int>(result["revision"]) == 1 && result["position"]["beatOffset"] == "1/750",
                "tempo command captures next unrendered sample");
        eventually([&] { return render(192000); }, "automatic tempo replan");
        require(consumed == 191936, "block is split exactly at the score boundary");
        eventually([&] { return api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
                   "automatic score end");
        eventually([&] { return render(12000); }, "held note advances while waiting");
        require(written == 0, "waiting block contains no MIDI");
        result = api.executeJson(R"({"type":"setPlaybackTempo","bpm":120,"expectedRevision":1})");
        require(static_cast<int>(result["revision"]) == 1 && result["position"]["beatOffset"] == "4/1",
                "waiting tempo command");
        eventually([&] { return render(12000); }, "automatic waiting retime");
        require(written == 0, "voice survives waiting tempo");
        result = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
        require(static_cast<int>(result["revision"]) == 2, "append");
        const auto next = result["inserted"][0]["id"].toString().toStdString();
        eventually([&] { return api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Playing"; },
                   "worker resumes appended score");
        result = api.executeJson(R"({"type":"updateTempoMap","defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
                                 next + R"(","beatOffset":"1/2"},"bpm":60}],"deletePoints":[],"expectedRevision":2})");
        require(static_cast<int>(result["revision"]) == 3, "future tempo edit");
        eventually([&] { return render(40000); }, "replan after waiting");
        require(written == 3 && output[2].number == 41 && output[2].sampleOffset == 36000,
                "future onset uses new tempo");
        eventually([&] { return render(8001); }, "render waiting note end");
        require(written == 1 && output[0].number == 40 &&
                output[0].message == MidiMessage::noteOff && output[0].sampleOffset == 8000,
                "replan preserves time already spent waiting by the held note");
        require(api.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop");
        require(!runtime.shutdownReady(), "shutdown waits for active-note cleanup");
        eventually([&] { return render(128) && written == 1 && consumed == 0; }, "worker emits stop cleanup");
        require(output[0].message == MidiMessage::noteOff && output[0].number == 41,
                "stop ends the active note");
        require(runtime.shutdownReady(), "shutdown is ready after cleanup is delivered");
        require(runtime.lastError().empty() && allocations == 0, "worker succeeded; render does not allocate");
    }
    UnavailablePlayback unavailable;
    ScoreCommands ordinary(stream, converter.capabilities(), unavailable);
    require(ordinary.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"]["code"] == "PlaybackUnavailable",
            "unconfigured server remains unavailable");
    racesAndShutdown(profile);
    serverInjection(profile);
    readAheadBoundaryOnset(profile);
    readAheadShortWindows(profile);
    readAheadPauseDuringSelection(profile);
    readAheadWindows(profile);
    stopAfterWindowFailure(profile);
    stopRequiresConfirmedBlock(profile);
    releaseActiveVoiceAfterFailure(profile);
    stopDuringPluginBlock(profile, false);
    stopDuringPluginBlock(profile, true);
    playbackCapacityFailure(profile);
    failedSkipKeepsConfirmedPosition(profile, false);
    failedSkipKeepsConfirmedPosition(profile, true);
    failedAppendedWindowKeepsTail(profile);
    stoppedInFlightBlockKeepsHistory(profile);
    staleReceiptCannotRewindAfterSkip(profile);
    pauseAndResumeBeforeAcknowledgement(profile);
    playbackStoredDataFailure(profile, 0);
    playbackStoredDataFailure(profile, 1);
    playbackStoredDataFailure(profile, 2);
    playbackStoredDataFailure(profile, 3);
    hostFailureLatches(profile, false);
    hostFailureLatches(profile, true);
}
catch (const std::exception& error)
{
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return 1;
}
