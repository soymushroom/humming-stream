#include "server_composition.h"
#include "mcp_adapter.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <thread>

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
                if (runtime.render(64, output, written, consumed) && consumed) ++blocks;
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
        require((static_cast<int>(a["revision"]) == 2 && b["error"]["code"] == "RevisionConflict") ||
                (static_cast<int>(b["revision"]) == 2 && a["error"]["code"] == "RevisionConflict"),
                "concurrent commands serialize and reject stale write");
        require(api.executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop during replan");
        eventually([&] { return runtime.lastError().empty() &&
                               api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped"; },
                   "stop wins over in-flight replan");
        active.store(false);
        audio.join();
    }
    {
        PlaybackRuntime failing(stream, {profile, 48000, 0, 2, 16});
        require(failing.commands().executeJson(start)["error"].isVoid(), "start with insufficient preroll");
        eventually([&] { return !failing.lastError().empty(); }, "worker reports invalid scheduling");
        std::array<RenderMidiEvent, 16> output{};
        std::size_t written = 0;
        std::uint32_t consumed = 0;
        require(!failing.render(128, output, written, consumed), "worker error leaves transport fenced");
        require(failing.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
                "stop recovers failed worker");
        eventually([&] { return failing.render(128, output, written, consumed) && failing.lastError().empty(); },
                   "stop settles failed worker");
    }
    {
        PlaybackRuntime closing(stream, {profile, 48000, 96, 2, 16});
        require(closing.commands().executeJson(start)["error"].isVoid(), "start before shutdown");
    }
}

void serverInjection(const HummingbirdProfile& profile)
{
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
    eventually([&] { return configured.playback()->render(128, output, written, consumed); }, "server render start");
    require(written == 3 && output[2].number == 40, "server injection reaches audio host");
    require(configured.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "server stop command");
    eventually([&] { return configured.playback()->render(128, output, written, consumed) && written == 1 && consumed == 0; },
               "server host receives stop cleanup");

    ServerComposition ordinary(":memory:");
    const auto append = ordinary.commands().executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
    const auto ordinaryId = append["inserted"][0]["id"].toString().toStdString();
    require(!ordinary.playback() &&
            ordinary.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                            ordinaryId + R"(","beatOffset":"0/1"}})")["error"]["code"] == "PlaybackUnavailable",
            "ordinary server composition has no playback profile");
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
    eventually([&] { return runtime.render(97000, output, written, consumed); }, "render first window");
    require(consumed == 96096 && written == 4 && output[2].number == 40,
            "first window stops exactly at measure end");
    eventually([&] { return runtime.render(24100, output, written, consumed); }, "automatic next window");
    require(consumed == 24100 && written == 3 && output[2].number == 41 &&
            output[2].sampleOffset == 24000, "worker replenishes the next bounded window");
    require(runtime.commands().executeJson(R"({"type":"pausePlayback"})")["error"].isVoid(), "pause window test");
    eventually([&] { return runtime.render(30000, output, written, consumed); }, "render paused block");
    require(consumed == 30000 && written == 0, "paused block freezes held voice");
    require(runtime.commands().executeJson(R"({"type":"resumePlayback"})")["error"].isVoid(), "resume window test");
    eventually([&] { return runtime.render(23901, output, written, consumed); }, "resume window block");
    require(written == 1 && output[0].number == 41 && output[0].message == MidiMessage::noteOff &&
            output[0].sampleOffset == 23900, "resume preserves paused duration");
    require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop window test");
    eventually([&] { return runtime.shutdownReady(); }, "settle stopped window test");
}

void stopAfterWindowFailure(const HummingbirdProfile& profile)
{
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto batch = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "1/1", "singleNote", "E1", "normal"}}},
        {"4/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    require(runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                                           batch.inserted[0].id + R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start failing continuation");
    std::array<RenderMidiEvent, 16> output{};
    std::size_t written = 0;
    std::uint32_t consumed = 0;
    eventually([&] { return runtime.render(96096, output, written, consumed); }, "render before failure");
    eventually([&] { return !runtime.lastError().empty(); }, "continuation failure surfaced");
    require(runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(),
            "stop works after a failed exhausted window");
    eventually([&] { return runtime.shutdownReady() && runtime.lastError().empty(); },
               "failed window can shut down cleanly");
}

int main()
{
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 1000us, {}, {}, {}};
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
            const auto ok = runtime.render(frames, output, written, consumed);
            rendering = false;
            return ok;
        };
        eventually([&] { return render(128); }, "automatic start");
        require(written == 3 && output[2].number == 40 && output[2].sampleOffset == 96,
                "injected profile reaches mock renderer");
        auto result = api.executeJson(R"({"type":"setPlaybackTempo","bpm":60,"expectedRevision":1})");
        require(static_cast<int>(result["revision"]) == 2 && result["position"]["beatOffset"] == "1/750",
                "tempo command captures next unrendered sample");
        eventually([&] { return render(192000); }, "automatic tempo replan");
        require(consumed == 191936, "block is split exactly at the score boundary");
        eventually([&] { return api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; },
                   "automatic score end");
        require(render(12000) && written == 0, "held note advances while waiting");
        result = api.executeJson(R"({"type":"setPlaybackTempo","bpm":120,"expectedRevision":2})");
        require(static_cast<int>(result["revision"]) == 3 && result["position"]["beatOffset"] == "4/1",
                "waiting tempo command");
        eventually([&] { return render(12000); }, "automatic waiting retime");
        require(written == 0, "voice survives waiting tempo");
        result = api.executeJson(R"({"type":"applyScoreBatch","expectedRevision":3,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"1/1","duration":"1/1","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
        require(static_cast<int>(result["revision"]) == 4, "append");
        const auto next = result["inserted"][0]["id"].toString().toStdString();
        eventually([&] { return api.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Playing"; },
                   "worker resumes appended score");
        result = api.executeJson(R"({"type":"updateTempoMap","defaultBpm":120,"upsertPoints":[{"position":{"measureId":")" +
                                 next + R"(","beatOffset":"1/2"},"bpm":60}],"deletePoints":[],"expectedRevision":4})");
        require(static_cast<int>(result["revision"]) == 5, "future tempo edit");
        eventually([&] { return render(40000); }, "replan after waiting");
        require(written == 3 && output[2].number == 41 && output[2].sampleOffset == 36000,
                "future onset uses new tempo");
        require(render(8001) && written == 1 && output[0].number == 40 &&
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
    readAheadWindows(profile);
    stopAfterWindowFailure(profile);
}
