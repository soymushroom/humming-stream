#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <juce_core/juce_core.h>
#define NOMINMAX
#include <windows.h>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <queue>
#include <string>

namespace
{
class Client
{
public:
    explicit Client(int port)
    {
        socket_.setUrl("ws://127.0.0.1:" + std::to_string(port));
        socket_.setExtraHeaders({{"Origin", "http://localhost"}});
        socket_.disableAutomaticReconnection();
        socket_.setOnMessageCallback([this](const ix::WebSocketMessagePtr& message) {
            std::lock_guard lock(mutex_);
            if (message->type == ix::WebSocketMessageType::Open) open_ = true;
            if (message->type == ix::WebSocketMessageType::Message) replies_.push(message->str);
            changed_.notify_all();
        });
        socket_.start();
    }
    ~Client() { socket_.stop(); }
    bool waitOpen()
    {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(15), [&] { return open_; });
    }
    void send(const std::string& command) { socket_.sendText(command); }
    std::string reply()
    {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_for(lock, std::chrono::seconds(15), [&] { return !replies_.empty(); })) return {};
        auto result = std::move(replies_.front());
        replies_.pop();
        return result;
    }
private:
    ix::WebSocket socket_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::queue<std::string> replies_;
    bool open_ = false;
};
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3 || !ix::initNetSystem()) return 1;
    juce::StreamingSocket probe;
    if (!probe.createListener(0, "127.0.0.1")) return 1;
    const int port = probe.getBoundPort();
    probe.close();
    const auto cwd = std::filesystem::current_path() /
        (L"safe-transport-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    const auto prefix = L"Local\\humming-transport-" + std::to_wstring(GetCurrentProcessId());
    const auto readyName = prefix + L"-ready", captureName = prefix + L"-capture";
    const auto ready = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());
    const auto begin = CreateEventW(nullptr, TRUE, FALSE, (captureName + L"-begin").c_str());
    const auto end = CreateEventW(nullptr, TRUE, FALSE, (captureName + L"-end").c_str());
    const auto exitEvent = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-exit").c_str());
    if (!ready || !begin || !end || !exitEvent) return 1;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1");
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", captureName.c_str());
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", readyName.c_str());
    SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", (prefix + L"-exit").c_str());
    const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
    std::wstring command = L"\"" + std::wstring(argv[1]) + L"\" --plugin \"" + argv[2] +
        L"\" --profile \"" + profile + L"\" --serve --port " + std::to_wstring(port);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const bool started = CreateProcessW(argv[1], command.data(), nullptr, nullptr, FALSE, 0,
                                        nullptr, cwd.c_str(), &startup, &process) != FALSE;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", nullptr);
    bool ok = started && WaitForSingleObject(ready, 15000) == WAIT_OBJECT_0;
    if (!ok) std::cerr << "host failed to start or reach stop readiness\n";
    ResetEvent(begin);
    ResetEvent(end);
    const auto release = CreateEventW(nullptr, TRUE, FALSE, (captureName + L"-release").c_str());
    ok &= release != nullptr;
    if (ok)
    {
        Client saving(port);
        auto other = std::make_unique<Client>(port);
        ok &= saving.waitOpen() && other->waitOpen();
        saving.send(R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]})");
        const auto added = juce::JSON::parse(saving.reply());
        const auto measureId = added["inserted"][0]["id"].toString().toStdString();
        ok &= !measureId.empty();
        other->send(R"({"type":"stopPlayback"})");
        const auto initialStop = other->reply();
        ok &= !initialStop.empty() && initialStop.find("\"error\"") == std::string::npos;
        ResetEvent(ready);
        ok &= WaitForSingleObject(ready, 15000) == WAIT_OBJECT_0;
        saving.send(R"({"type":"saveState"})");
        ok &= WaitForSingleObject(begin, 15000) == WAIT_OBJECT_0;
        const std::string start = R"({"type":"startPlayback","position":{"measureId":")" + measureId +
                                  R"(","beatOffset":"0/1"}})";
        other->send(start);
        const auto first = other->reply();
        other->send(R"({"type":"stopPlayback"})");
        const auto stop = other->reply();
        other->send(start);
        const auto second = other->reply();
        ok &= first.find("PluginStateBusy") != std::string::npos &&
              stop.find("\"error\"") == std::string::npos && !stop.empty() &&
              second.find("PluginStateBusy") != std::string::npos &&
              WaitForSingleObject(end, 0) == WAIT_TIMEOUT;
        other.reset();
        SetEvent(release);
        ok &= WaitForSingleObject(end, 15000) == WAIT_OBJECT_0;
        const auto saved = saving.reply();
        ok &= !saved.empty() && saved.find("\"error\"") == std::string::npos &&
              std::filesystem::exists(cwd / L"hummingbird_state.bin") &&
              std::filesystem::file_size(cwd / L"hummingbird_state.bin") > 0;
        std::string after;
        for (int i = 0; i < 100; ++i)
        {
            saving.send(start);
            after = saving.reply();
            if (after.find("PluginStateBusy") == std::string::npos) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        ok &= !after.empty() && after.find("\"error\"") == std::string::npos;
        if (!ok) std::cerr << "WebSocket responses: " << first << ' ' << stop << ' ' << second << ' ' << saved << ' ' << after << '\n';
    }
    if (release) { SetEvent(release); CloseHandle(release); }
    if (started)
    {
        SetEvent(exitEvent);
        if (WaitForSingleObject(process.hProcess, 15000) != WAIT_OBJECT_0)
        {
            std::cerr << "host did not exit after transport test\n";
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            ok = false;
        }
        DWORD code = 1;
        ok &= GetExitCodeProcess(process.hProcess, &code) && code == 0;
        if (code != 0) std::cerr << "host exited with code " << code << '\n';
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    CloseHandle(ready);
    CloseHandle(begin);
    CloseHandle(end);
    CloseHandle(exitEvent);
    ix::uninitNetSystem();
    std::filesystem::remove_all(cwd);
    return ok ? 0 : 1;
}
