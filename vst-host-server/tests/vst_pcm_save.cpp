#include "pcm_stream.h"
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <juce_core/juce_core.h>
#define NOMINMAX
#include <windows.h>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

class Event
{
public:
    explicit Event(const std::wstring& name, bool existing = false)
        : handle_(existing ? OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name.c_str()) :
                             CreateEventW(nullptr, TRUE, FALSE, name.c_str()))
    {
        require(handle_ != nullptr, "cannot open test event");
    }
    ~Event() { CloseHandle(handle_); }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    void signal() const noexcept { SetEvent(handle_); }
    void reset() const { require(ResetEvent(handle_) != FALSE, "cannot reset test event"); }
    bool wait(DWORD milliseconds = 10000) const { return WaitForSingleObject(handle_, milliseconds) == WAIT_OBJECT_0; }
private:
    HANDLE handle_;
};

class Directory
{
public:
    explicit Directory(const std::wstring& name) : path(std::filesystem::current_path() / name)
    {
        require(std::filesystem::create_directory(path), "test directory already exists");
    }
    ~Directory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
        if (error) std::cerr << "test directory cleanup failed: " << error.message() << '\n';
    }
    const std::filesystem::path path;
};

class Child
{
public:
    Child(const wchar_t* host, std::wstring command, const std::filesystem::path& cwd,
          Event& captureRelease, Event& writerRelease, Event& exit)
        : captureRelease_(captureRelease), writerRelease_(writerRelease), exit_(exit)
    {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        require(CreateProcessW(host, command.data(), nullptr, nullptr, FALSE, 0,
                               nullptr, cwd.c_str(), &startup, &process_) != FALSE, "cannot start test host");
    }
    ~Child() { finish(); }
    DWORD id() const { return process_.dwProcessId; }
    bool finish() noexcept
    {
        if (finished_) return successful_;
        finished_ = true;
        captureRelease_.signal();
        writerRelease_.signal();
        exit_.signal();
        const auto exited = WaitForSingleObject(process_.hProcess, 15000) == WAIT_OBJECT_0;
        if (!exited)
        {
            std::cerr << "PCM test host did not exit\n";
            TerminateProcess(process_.hProcess, 1);
            WaitForSingleObject(process_.hProcess, 5000);
        }
        DWORD code = 1;
        successful_ = exited && GetExitCodeProcess(process_.hProcess, &code) && code == 0;
        CloseHandle(process_.hThread);
        CloseHandle(process_.hProcess);
        return successful_;
    }
private:
    Event& captureRelease_;
    Event& writerRelease_;
    Event& exit_;
    PROCESS_INFORMATION process_{};
    bool finished_ = false, successful_ = false;
};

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
            if (message->type == ix::WebSocketMessageType::Close) closed_ = true;
            if (message->type == ix::WebSocketMessageType::Error) error_ = message->errorInfo.reason;
            if (message->type == ix::WebSocketMessageType::Message)
            {
                auto& queue = message->binary ? binary_ : text_;
                if (queue.size() >= 1024) error_ = "receive FIFO overflow";
                else queue.push_back(message->str);
            }
            changed_.notify_all();
        });
        socket_.start();
    }
    ~Client() { socket_.stop(); }
    void waitOpen()
    {
        std::unique_lock lock(mutex_);
        require(changed_.wait_for(lock, std::chrono::seconds(10),
                                 [&] { return open_ || closed_ || !error_.empty(); }) && open_,
                "WebSocket did not open");
    }
    void send(const char* json) { require(socket_.sendText(json).success, "control send failed"); }
    std::string take(bool binary)
    {
        std::unique_lock lock(mutex_);
        auto& queue = binary ? binary_ : text_;
        require(changed_.wait_for(lock, std::chrono::seconds(10),
                                 [&] { return !queue.empty() || closed_ || !error_.empty(); }),
                "WebSocket response timed out");
        require(error_.empty() && !queue.empty(), "WebSocket closed or receive FIFO overflowed");
        auto result = std::move(queue.front());
        queue.pop_front();
        return result;
    }
    juce::var reply()
    {
        const auto text = take(false);
        const auto json = juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())));
        require(json.isObject(), "invalid JSON response");
        return json;
    }
    juce::var command(const char* json) { send(json); return reply(); }
    bool hasReply()
    {
        std::lock_guard lock(mutex_);
        return !text_.empty();
    }
private:
    ix::WebSocket socket_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::string> binary_, text_;
    std::string error_;
    bool open_ = false, closed_ = false;
};

std::string readFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    require(input.is_open(), "cannot read test state");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void run(const wchar_t* host, const wchar_t* plugin, bool writeFailure)
{
    using humming::PcmQueue;
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + (writeFailure ? L"-failure" : L"-success");
    Directory directory(L"pcm-save-" + suffix);
    const auto stateFile = directory.path / L"hummingbird_state.bin";
    {
        std::ofstream output(stateFile, std::ios::binary);
        const int seed = 17;
        output.write(reinterpret_cast<const char*>(&seed), sizeof(seed));
        output.close();
        require(!output.fail(), "cannot seed old state");
    }
    const auto original = readFile(stateFile);
    const auto prefix = L"Local\\humming-pcm-save-" + suffix;
    const auto capturePrefix = prefix + L"-capture", writerPrefix = prefix + L"-writer";
    Event ready(prefix + L"-ready"), begin(capturePrefix + L"-begin"), end(capturePrefix + L"-end");
    Event captureRelease(capturePrefix + L"-release"), overlap(capturePrefix + L"-overlap");
    Event writing(writerPrefix + L"-started"), writerRelease(writerPrefix + L"-release"), exit(prefix + L"-exit");
    juce::StreamingSocket probe;
    require(probe.createListener(0, "127.0.0.1"), "cannot reserve test port");
    const auto port = probe.getBoundPort();
    probe.close();
    require(SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1") &&
            SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", capturePrefix.c_str()) &&
            SetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", writerPrefix.c_str()) &&
            SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", writeFailure ? L"1" : L"0") &&
            SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", (prefix + L"-ready").c_str()) &&
            SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", (prefix + L"-exit").c_str()),
            "cannot set test environment");
    const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
    const auto command = L"\"" + std::wstring(host) + L"\" --plugin \"" + plugin +
        L"\" --profile \"" + profile + L"\" --serve --port " + std::to_wstring(port);
    // Keep clients alive until child cleanup has released every held phase.
    std::unique_ptr<Client> saving, control, pcm;
    // JUCE can query initial plugin state before the host reaches stop readiness.
    captureRelease.signal();
    Child child(host, command, directory.path, captureRelease, writerRelease, exit);
    for (const auto* name : {L"HUMMING_SYNTHETIC_SILENT", L"HUMMING_SYNTHETIC_REENTRY",
                             L"HUMMING_TEST_PREFIX", L"HUMMING_TEST_WRITE_FAILURE",
                             L"HUMMING_TEST_MCP_STOP_READY_EVENT", L"HUMMING_TEST_EXIT_EVENT"})
        SetEnvironmentVariableW(name, nullptr);
    require(ready.wait(15000), "host did not observe stop receipt and silence");
    Event rendered(L"Local\\humming-synthetic-render-" + std::to_wstring(child.id()), true);
    saving = std::make_unique<Client>(port);
    control = std::make_unique<Client>(port);
    saving->waitOpen();
    control->waitOpen();
    auto stopped = [&] {
        const auto status = control->command(R"({"type":"getPlaybackStatus"})");
        require(status["error"].isVoid() && status["state"] == "Stopped", "score did not remain stopped");
    };
    auto dropped = [&] {
        const auto stats = control->command(R"({"type":"pcmStats"})");
        require(stats["type"] == "pcmStats", "missing PCM statistics");
        return static_cast<juce::int64>(stats["droppedBlocks"]);
    };
    stopped();
    const auto droppedBefore = dropped();
    begin.reset();
    end.reset();
    overlap.reset();
    captureRelease.reset();
    saving->send(R"({"type":"saveState"})");
    require(begin.wait(), "state capture did not begin");
    rendered.reset();
    pcm = std::make_unique<Client>(port);
    pcm->waitOpen();
    require(static_cast<bool>(pcm->command(R"({"type":"subscribePcm"})")["ok"]), "PCM subscription rejected");
    bool seen = false;
    std::uint64_t lastPosition = 0;
    auto frames = [&](int count) {
        for (int frame = 0; frame < count; ++frame)
        {
            const auto bytes = pcm->take(true);
            require(bytes.size() == PcmQueue::bytes, "wrong PCM frame size");
            std::uint64_t position = 0;
            for (unsigned i = 0; i < 8; ++i)
                position |= std::uint64_t(static_cast<unsigned char>(bytes[i])) << (8 * i);
            require(position % PcmQueue::frames == 0 && position > 0 &&
                    (!seen || position == lastPosition + PcmQueue::frames), "PCM position stopped, skipped or rewound");
            for (std::size_t sample = 8; sample < bytes.size(); sample += sizeof(float))
            {
                std::uint32_t bits = 0;
                for (unsigned i = 0; i < 4; ++i)
                    bits |= std::uint32_t(static_cast<unsigned char>(bytes[sample + i])) << (8 * i);
                const auto value = std::bit_cast<float>(bits);
                require(std::isfinite(value) && value == 0.0f, "capture PCM was not finite silence");
            }
            seen = true;
            lastPosition = position;
        }
    };
    frames(8);
    require(!end.wait(0) && !writing.wait(0) && !rendered.wait(0) && !overlap.wait(0) && !saving->hasReply(),
            "capture exclusion or deferred response was lost");
    stopped();
    captureRelease.signal();
    require(end.wait() && writing.wait(), "save did not reach writer");
    rendered.reset();
    require(rendered.wait(), "processBlock did not resume while writer was held");
    frames(8);
    stopped();
    const auto secondSave = control->command(R"({"type":"saveState"})");
    require(secondSave["error"]["code"] == "PluginStateBusy", "writer did not exclude another save");
    require(!saving->hasReply() && readFile(stateFile) == original && !overlap.wait(0),
            "writer completed early, overwrote old state early, or capture overlapped processing");
    writerRelease.signal();
    const auto result = saving->reply();
    require(writeFailure ? result["error"]["code"] == "PluginStateError" : result["error"].isVoid(),
            "unexpected save result");
    frames(4);
    require(dropped() == droppedBefore, "PCM queue dropped frames during continuity check");
    if (writeFailure) require(readFile(stateFile) == original, "failed save changed old state");
    else require(readFile(stateFile) == readFile(directory.path / L"humming-test-expected.bin"),
                 "saved state differs from captured state");
    require(child.finish(), "test host exited with an error");
    std::cout << "PCM save continuity: writeFailure=" << writeFailure << " lastPosition=" << lastPosition << '\n';
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3 || !ix::initNetSystem()) return 1;
    int result = 0;
    try
    {
        run(argv[1], argv[2], false);
        run(argv[1], argv[2], true);
    }
    catch (const std::exception& error)
    {
        std::cerr << "PCM save test failed: " << error.what() << '\n';
        result = 1;
    }
    ix::uninitNetSystem();
    return result;
}
