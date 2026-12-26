#define NOMINMAX
#include "local_api.h"
#include "mcp_adapter.h"
#include "plugin_state_coordinator.h"
#include "server_composition.h"
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <new>
#include <thread>

using namespace humming;
using namespace std::chrono_literals;

namespace
{
void require(bool ok, const char* message)
{
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}
template<class F> void eventually(F condition, const char* message)
{
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (!condition() && std::chrono::steady_clock::now() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    require(condition(), message);
}
struct Observer final : RenderObserver
{
    std::atomic<int> flags{0}, onset{-1};
    std::atomic<bool> sounding{false};
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override
    {
        if (audio.getNumChannels() < 2) return;
        flags = static_cast<int>(std::lround(audio.getSample(1, audio.getNumSamples() - 1) * 100));
        bool audible = false;
        for (int i = 0; i < audio.getNumSamples(); ++i)
            if (audio.getSample(0, i) > 0.2f)
            {
                audible = true;
                int unset = -1;
                onset.compare_exchange_strong(unset, i);
                break;
            }
        sounding = audible;
    }
};
struct AllocationFailureState final : PluginStateService
{
    std::atomic<int> calls{0};
    void save() override { ++calls; throw std::bad_alloc(); }
};

struct ContinuousObserver final : RenderObserver
{
    PluginRender* render = nullptr;
    std::atomic<bool> complete{false};
    std::atomic<std::uint64_t> duration{0}, refusedAtStart{0}, refusedAtEnd{0};
    bool started = false;
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override
    {
        if (complete.load(std::memory_order_relaxed) || audio.getNumChannels() == 0) return;
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const bool audible = audio.getSample(0, i) > 0.2f;
            if (audible && !started)
            {
                started = true;
                refusedAtStart = render->refusedBlocks();
            }
            if (started && audible) ++duration;
            if (started && !audible)
            {
                refusedAtEnd = render->refusedBlocks();
                complete.store(true, std::memory_order_release);
                return;
            }
        }
    }
};

struct TempoObserver final : RenderObserver
{
    PluginRender* render = nullptr;
    std::atomic<bool> complete{false};
    std::uint64_t samples = 0, first = 0, second = 0;
    std::uint64_t refusedAtFirst = 0, refusedAtSecond = 0;
    int onsets = 0;
    bool sounding = false;
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override
    {
        if (complete.load(std::memory_order_relaxed) || audio.getNumChannels() == 0) return;
        for (int i = 0; i < audio.getNumSamples(); ++i, ++samples)
        {
            const bool now = audio.getSample(0, i) > 0.2f;
            if (now && !sounding)
            {
                if (++onsets == 1) { first = samples; refusedAtFirst = render->refusedBlocks(); }
                else if (onsets == 2) { second = samples; refusedAtSecond = render->refusedBlocks(); }
            }
            if (!now && sounding && onsets == 2)
            {
                complete.store(true, std::memory_order_release);
                return;
            }
            sounding = now;
        }
    }
};

std::uint64_t followingPieceTempo(juce::AudioPluginInstance& plugin, bool insert, bool compensate)
{
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 1ms, {}, {}, {}};
    ServerComposition server(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 8, 64});
    auto& commands = server.commands();
    const std::string following =
        R"({"timeSignature":"2/4","notes":[{"beatOffset":"0/1","duration":"1/4","kind":"singleNote","notation":"E1","articulation":"normal"},{"beatOffset":"1/1","duration":"1/4","kind":"singleNote","notation":"E1","articulation":"normal"}]})";
    const auto added = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":120}]},)" +
        following + "]}]}");
    require(added["error"].isVoid(), "create synthetic two-piece score");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto next = added["inserted"][1]["id"].toString().toStdString();
    if (insert)
    {
        std::string operations =
            R"({"op":"insertMeasuresBefore","beforeMeasureId":")" + next +
            R"(","measures":[{"timeSignature":"1/4","notes":[],"tempoChanges":[{"beatOffset":"0/1","bpm":60}]}]})";
        if (compensate)
        {
            auto replacement = following;
            replacement.pop_back();
            replacement += R"(,"tempoChanges":[{"beatOffset":"0/1","bpm":120}]})";
            operations += R"(,{"op":"replaceMeasureRange","firstMeasureId":")" + next +
                          R"(","measureCount":1,"replacementMeasures":[)" + replacement + "]}";
        }
        const auto edited = commands.executeJson(
            R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[)" + operations + "]}");
        require(edited["error"].isVoid() && static_cast<int>(edited["revision"]) == 2,
                "insert continuation and optional compensation atomically");
        const auto saved = commands.executeJson(R"({"type":"getMeasure","measureId":")" + next + R"("})");
        require(saved["measure"]["notes"].getArray()->size() == 2,
                "following piece retains its notes and measure ID");
    }

    TempoObserver observer;
    PluginRender render(plugin, server.playback(), &observer);
    observer.render = &render;
    render.start();
    require(commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                 R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start synthetic continuous playback");
    eventually([&] { return observer.complete.load(std::memory_order_acquire) || render.failed(); },
               "capture both following-piece notes");
    require(!render.failed() && server.playback()->lastError().empty() &&
            observer.refusedAtFirst == observer.refusedAtSecond,
            "capture completed without playback errors or refused blocks between notes");
    const auto interval = observer.second - observer.first;
    render.stop();
    return interval;
}

void continuousPluginPlayback(juce::AudioPluginInstance& plugin)
{
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 1ms, {}, {}, {}};
    ServerComposition server(":memory:", PlaybackRuntimeOptions{profile, 48000, 96, 1, 64});
    ContinuousObserver observer;
    PluginRender render(plugin, server.playback(), &observer);
    observer.render = &render;
    const auto added = server.commands().executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"5/1","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[]}]}]})");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    require(!id.empty(), "append continuous plugin score");
    render.start();
    require(server.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                          R"(","beatOffset":"0/1"}})")["error"].isVoid(),
            "start continuous plugin score");
    eventually([&] { return observer.complete.load(std::memory_order_acquire) || render.failed(); },
               "render held note across multiple windows");
    require(!render.failed() && server.playback()->lastError().empty() &&
            observer.duration == 120000 && observer.refusedAtStart == observer.refusedAtEnd,
            "continuous plugin playback preserves held duration without refused blocks");
    render.stop();
}
}

int main(int argc, char** argv)
{
    require(argc == 2 || argc == 3, "expected synthetic VST3 path and optional test selector");
    juce::ScopedJuceInitialiser_GUI juce;
    juce::AudioPluginFormatManager formats;
    formats.addFormat(new juce::VST3PluginFormat());
    juce::OwnedArray<juce::PluginDescription> types;
    formats.getFormat(0)->findAllTypesForFile(types, argv[1]);
    require(types.size() == 1, "find synthetic VST3");
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::atomic<bool> created{false};
    formats.createPluginInstanceAsync(*types[0], 48000, 512,
        [&](std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String&) {
            plugin = std::move(instance);
            created = true;
        });
    eventually([&] { return created.load(); }, "plugin creation");
    require(plugin != nullptr, "synthetic VST3 loaded");
    plugin->setRateAndBufferSizeDetails(48000, 512);
    plugin->prepareToPlay(48000, 512);

    if (argc == 3 && std::string(argv[2]) == "--following-piece-tempo")
    {
        const auto before = followingPieceTempo(*plugin, false, false);
        const auto after = followingPieceTempo(*plugin, true, true);
        const auto uncompensated = followingPieceTempo(*plugin, true, false);
        std::cout << "following-piece onset intervals at 48000 Hz: before=" << before
                  << ", compensated=" << after << ", uncompensated=" << uncompensated << '\n';
        require(before == 24000 && after == before && uncompensated == 48000,
                "compensation preserves following-piece playback tempo");
        return 0;
    }

    continuousPluginPlayback(*plugin);
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, 100ms, {}, {}, {}};
    ServerComposition server(":memory:", PlaybackRuntimeOptions{profile, 48000, 4800, 2, 64});
    Observer observer;
    PluginRender render(*plugin, server.playback(), &observer);
    render.start();
    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("vst-integration-state");
    require(!folder.exists(), "test state folder must not exist");
    const auto file = folder.getChildFile("state.bin");
    PluginStateCoordinator state(*plugin, render, file);
    server.commands().setPluginStateService(&state);

    const auto added = server.commands().executeJson(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"beatOffset":"0/1","duration":"4/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    const auto id = added["inserted"][0]["id"].toString().toStdString();
    require(!id.empty(), "append score");
    require(server.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" + id +
                                          R"(","beatOffset":"0/1"}})")["error"].isVoid(), "start playback");
    eventually([&] { return (observer.flags.load() & 15) == 15 && observer.sounding.load(); },
               "initialization and score MIDI reach synthetic VST audio output");
    require(observer.onset == 192, "sample-accurate MIDI onset");

    eventually([&] {
        return server.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData" &&
               !observer.sounding.load();
    }, "reach score end before appending");
    observer.onset = -1;
    const auto appended = server.commands().executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/1","kind":"singleNote","notation":"E1","articulation":"normal"}]}]}]})");
    require(static_cast<int>(appended["revision"]) == 2, "append beat-zero note at waiting tail");
    eventually([&] {
        return observer.sounding.load() || !server.playback()->lastError().empty();
    }, "appended note reaches synthetic VST");
    require(server.playback()->lastError().empty() && observer.sounding.load(),
            "waiting append produces audio without schedule conflict");

    std::atomic<bool> done{false};
    juce::var failed;
    std::thread first([&] { failed = server.commands().executeJson(R"({"type":"saveState"})"); done = true; });
    eventually([&] { return done.load(); }, "failed save responds");
    first.join();
    require(failed["error"]["code"] == "PluginStateError", "missing parent rejects save");
    const auto beforeResume = render.blocks();
    eventually([&] { return render.blocks() > beforeResume; }, "render resumes after save failure");
    require(folder.createDirectory().wasOk(), "create isolated state folder");

    done = false;
    juce::var saved;
    std::thread saving([&] { saved = server.commands().executeJson(R"({"type":"saveState"})"); done = true; });
    for (int i = 0; i < 500 && !state.busy(); ++i) std::this_thread::sleep_for(2ms);
    require(state.busy(), "first save entered coordinator");
    McpAdapter mcp(server.commands());
    std::optional<std::string> busy;
    std::thread competing([&] {
        busy = mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"savePluginState","arguments":{}}})");
    });
    competing.join();
    require(busy && static_cast<bool>(juce::JSON::parse(*busy)["result"]["isError"]), "concurrent MCP save rejected");
    const auto busyResult = juce::JSON::parse(juce::JSON::parse(*busy)["result"]["content"][0]["text"].toString());
    require(busyResult["error"]["code"] == "PluginStateBusy", "concurrent save returns busy");
    eventually([&] { return done.load(); }, "API save completes");
    saving.join();
    require(saved["error"].isVoid() && file.existsAsFile(), "API save succeeds");
    done = false;
    std::optional<std::string> mcpSaved;
    std::thread mcpSaving([&] {
        mcpSaved = mcp.handleLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"savePluginState","arguments":{}}})");
        done = true;
    });
    eventually([&] { return done.load(); }, "MCP save completes");
    mcpSaving.join();
    require(mcpSaved && juce::JSON::parse(*mcpSaved)["result"]["isError"].isVoid(), "MCP save succeeds");

    // Exercise the real loopback WebSocket adapter with an ephemeral test port.
    require(ix::initNetSystem(), "initialize test networking");
    juce::StreamingSocket probe;
    require(probe.createListener(0, "127.0.0.1"), "reserve loopback test port");
    const int port = probe.getBoundPort();
    probe.close();
    LocalApi api(server.commands(), port);
    require(api.start(), "start test API");
    ix::WebSocket client;
    client.setUrl("ws://127.0.0.1:" + std::to_string(port));
    client.setExtraHeaders({{"Origin", "http://localhost"}});
    std::atomic<bool> reply{false}, wsOk{false};
    client.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
        if (message->type == ix::WebSocketMessageType::Open) client.sendText(R"({"type":"saveState"})");
        if (message->type == ix::WebSocketMessageType::Message)
        {
            const auto response = juce::JSON::parse(message->str);
            wsOk = response.getDynamicObject() && response["error"].isVoid();
            reply = true;
        }
    });
    client.start();
    eventually([&] { return reply.load(); }, "WebSocket save response");
    require(wsOk, "WebSocket save succeeds");
    client.stop();

    ix::WebSocket seekClient;
    seekClient.setUrl("ws://127.0.0.1:" + std::to_string(port));
    seekClient.setExtraHeaders({{"Origin", "http://localhost"}});
    std::atomic<int> seekStage{0};
    std::atomic<bool> seekCompleted{false}, seekOk{false};
    seekClient.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
        if (message->type == ix::WebSocketMessageType::Open)
            seekClient.sendText(R"({"type":"seekPlayback","position":{"measureId":")" + id +
                                R"(","beatOffset":"1/2"}})");
        if (message->type != ix::WebSocketMessageType::Message) return;
        const auto response = juce::JSON::parse(message->str);
        const auto stage = seekStage.load();
        if (stage == 0)
        {
            if (response.getDynamicObject() && response["error"].isVoid())
            {
                seekStage = 1;
                seekClient.sendText(R"({"type":"getPlaybackStatus"})");
            }
        }
        else if (stage == 1)
        {
            const auto state = response["state"].toString();
            seekOk = response.getDynamicObject() && response["error"].isVoid() &&
                     (state == "Playing" || state == "Paused") &&
                     response["position"]["measureId"].toString().toStdString() == id &&
                     response["position"]["beatOffset"] == "1/2";
            seekStage = 2;
            seekClient.sendText(R"({"type":"stopPlayback"})");
        }
        else if (stage == 2)
        {
            seekCompleted = response.getDynamicObject() && response["error"].isVoid();
            seekStage = 3;
        }
    });
    seekClient.start();
    eventually([&] { return seekCompleted.load(); }, "WebSocket seek response and stop");
    require(seekOk, "WebSocket seek publishes the selected playback position");
    seekClient.stop();

    AllocationFailureState allocationFailure;
    server.commands().setPluginStateService(&allocationFailure);
    bool commandThrew = false;
    try { server.commands().executeJson(R"({"type":"saveState"})"); }
    catch (const std::bad_alloc&) { commandThrew = true; }
    require(commandThrew, "save notification allocation failure is not InternalError");
    bool mcpThrew = false;
    try
    {
        mcp.handleLine(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"savePluginState","arguments":{}}})");
    }
    catch (const std::bad_alloc&) { mcpThrew = true; }
    require(mcpThrew, "MCP does not translate save notification allocation failure");

    ix::WebSocket failedClient;
    failedClient.disableAutomaticReconnection();
    failedClient.setUrl("ws://127.0.0.1:" + std::to_string(port));
    failedClient.setExtraHeaders({{"Origin", "http://localhost"}});
    std::atomic<bool> failedClosed{false}, failedReply{false};
    failedClient.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
        if (message->type == ix::WebSocketMessageType::Open)
            failedClient.sendText(R"({"type":"saveState"})");
        if (message->type == ix::WebSocketMessageType::Message) failedReply = true;
        if (message->type == ix::WebSocketMessageType::Close) failedClosed = true;
    });
    failedClient.start();
    eventually([&] { return failedClosed.load(); }, "failed WebSocket response closes connection");
    failedClient.stop();
    require(!failedReply && allocationFailure.calls == 3,
            "failed WebSocket response does not misclassify or repeat save");
    server.commands().setPluginStateService(&state);

    require(server.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid(), "stop score");
    eventually([&] { return (observer.flags.load() & 16) != 0 && !observer.sounding.load(); },
               "stop sends note-off and audio becomes silent");
    eventually([&] { return server.playback()->shutdownReady(); }, "playback shutdown cleanup");
    done = false;
    juce::var closeSave;
    std::thread closingSave([&] { closeSave = server.commands().executeJson(R"({"type":"saveState"})"); done = true; });
    for (int i = 0; i < 500 && !state.busy(); ++i) std::this_thread::sleep_for(2ms);
    require(state.busy(), "close save entered coordinator");
    bool closeDone = false, closeOk = false;
    state.saveAndClose([&](const std::string& code, const std::string&) { closeOk = code.empty(); closeDone = true; });
    eventually([&] { return done.load() && closeDone; }, "close joins pending save");
    closingSave.join();
    require(closeOk && closeSave["error"].isVoid(), "concurrent close and save both succeed");
    state.shutdown();
    PluginStateCoordinator stoppingState(*plugin, render, file);
    server.commands().setPluginStateService(&stoppingState);
    done = false;
    juce::var cancelled;
    std::thread pending([&] { cancelled = server.commands().executeJson(R"({"type":"saveState"})"); done = true; });
    for (int i = 0; i < 500 && !stoppingState.busy(); ++i) std::this_thread::sleep_for(2ms);
    require(stoppingState.busy(), "shutdown save entered coordinator");
    stoppingState.shutdown();
    pending.join();
    require(done && cancelled["error"]["code"] == "PluginStateUnavailable", "shutdown wakes a pending save");
    PluginStateCoordinator recoveryState(*plugin, render, file);
    server.commands().setPluginStateService(&recoveryState);

    const auto recovery = pluginStateRecoveryPath(file);
    require(!recovery.exists() && recovery.createDirectory().wasOk(), "create synthetic recovery marker");
    const auto backup = recovery.getChildFile("backup");
    require(backup.replaceWithText("preserve backup"), "create synthetic backup");
    const auto hasRecoveryPaths = [&](const juce::String& message) {
        return message.contains("target: " + file.getFullPathName() + " (present)") &&
               message.contains("new state: " + recovery.getChildFile("new-state").getFullPathName() + " (missing)") &&
               message.contains("backup: " + backup.getFullPathName() + " (present)") &&
               message.contains("intent: " + recovery.getChildFile("intent").getFullPathName() + " (missing)") &&
               message.contains("restore: " + recovery.getChildFile("restore").getFullPathName() + " (missing)") &&
               message.contains("resolution: " + recovery.getChildFile("resolution").getFullPathName() + " (missing)") &&
               message.contains("recovery directory: " + recovery.getFullPathName() + " (present)");
    };
    juce::MemoryBlock previous;
    require(file.loadFileAsData(previous), "read synthetic state before recovery");
    done = false;
    std::optional<std::string> mcpRecovery;
    std::thread blockedMcp([&] {
        mcpRecovery = mcp.handleLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"savePluginState","arguments":{}}})");
        done = true;
    });
    eventually([&] { return done.load(); }, "MCP recovery response");
    blockedMcp.join();
    require(mcpRecovery && static_cast<bool>(juce::JSON::parse(*mcpRecovery)["result"]["isError"]),
            "MCP recovery error");
    const auto mcpError = juce::JSON::parse(juce::JSON::parse(*mcpRecovery)["result"]["content"][0]["text"].toString());
    require(mcpError["error"]["code"] == "PluginStateRecoveryRequired" &&
            hasRecoveryPaths(mcpError["error"]["message"].toString()),
            "MCP exposes recovery code and all candidate paths");
    ix::WebSocket blockedClient;
    blockedClient.setUrl("ws://127.0.0.1:" + std::to_string(port));
    blockedClient.setExtraHeaders({{"Origin", "http://localhost"}});
    reply = false;
    wsOk = false;
    blockedClient.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
        if (message->type == ix::WebSocketMessageType::Open) blockedClient.sendText(R"({"type":"saveState"})");
        if (message->type == ix::WebSocketMessageType::Message)
        {
            const auto response = juce::JSON::parse(message->str);
            wsOk = response["error"]["code"] == "PluginStateRecoveryRequired" &&
                   hasRecoveryPaths(response["error"]["message"].toString());
            reply = true;
        }
    });
    blockedClient.start();
    eventually([&] { return reply.load(); }, "WebSocket recovery response");
    require(wsOk, "WebSocket exposes recovery code and all candidate paths");
    blockedClient.stop();
    juce::MemoryBlock after;
    require(file.loadFileAsData(after) && after == previous &&
            backup.loadFileAsString() == "preserve backup" && backup.deleteFile() && recovery.deleteFile(),
            "preserve state and remove test marker");
    api.stop();
    ix::uninitNetSystem();

    done = false;
    juce::var stillBlocked;
    std::thread blockedAfterRemoval([&] {
        stillBlocked = server.commands().executeJson(R"({"type":"saveState"})");
        done = true;
    });
    eventually([&] { return done.load(); }, "recovery remains latched");
    blockedAfterRemoval.join();
    require(stillBlocked["error"]["code"] == "PluginStateRecoveryRequired",
            "removing the marker does not clear the process-local latch");
    recoveryState.shutdown();
    render.stop();
    plugin->releaseResources();
    require(file.deleteFile() && folder.deleteFile(), "remove synthetic state");
    return 0;
}
