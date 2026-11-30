#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace
{
struct Process
{
    PROCESS_INFORMATION info{};
    ~Process() { if (info.hThread) CloseHandle(info.hThread); if (info.hProcess) CloseHandle(info.hProcess); }
    bool start(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd, bool gui)
    {
        std::wstring command = L"\"" + host + L"\" --plugin \"" + plugin + L"\"" + (gui ? L" --gui" : L"");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        return CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                              nullptr, cwd.c_str(), &startup, &info) != FALSE;
    }
    bool exited() const { return WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0; }
    bool wait() const { return WaitForSingleObject(info.hProcess, 15000) == WAIT_OBJECT_0; }
    void terminate() const { TerminateProcess(info.hProcess, 1); WaitForSingleObject(info.hProcess, 5000); }
    bool succeeded() const { DWORD code = 1; return GetExitCodeProcess(info.hProcess, &code) && code == 0; }
};

struct WindowSearch { DWORD pid; HWND window = nullptr; bool any = false; const wchar_t* title = L"Hummingbird setup"; };
BOOL CALLBACK findWindow(HWND window, LPARAM data)
{
    auto& search = *reinterpret_cast<WindowSearch*>(data);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    wchar_t title[128]{};
    GetWindowTextW(window, title, 128);
    if (pid == search.pid && IsWindowVisible(window) &&
        (search.any || std::wstring(title) == search.title))
    { search.window = window; return FALSE; }
    return TRUE;
}
HWND windowFor(DWORD pid, bool any = false, const wchar_t* title = L"Hummingbird setup")
{
    WindowSearch search{pid, nullptr, any, title};
    EnumWindows(findWindow, reinterpret_cast<LPARAM>(&search));
    return search.window;
}
std::vector<char> read(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
bool guiRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd, bool failFirst = false)
{
    Process process;
    if (!process.start(host, plugin, cwd, true)) return false;
    HWND window = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !window; ++i)
    {
        window = windowFor(process.info.dwProcessId);
        if (!window) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    bool retryOk = true;
    if (window && failFirst)
    {
        const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
        const auto previous = read(state);
        const auto lock = CreateFileW(state.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
        if (lock == INVALID_HANDLE_VALUE) retryOk = false;
        else
        {
            PostMessageW(window, WM_CLOSE, 0, 0);
            HWND alert = nullptr;
            for (int i = 0; i < 300 && !process.exited() && !alert; ++i)
            {
                alert = windowFor(process.info.dwProcessId, false, L"Save failed");
                if (!alert) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            retryOk = alert && !process.exited() && IsWindow(window) && read(state) == previous;
            if (alert) PostMessageW(alert, WM_CLOSE, 0, 0);
            CloseHandle(lock);
            for (int i = 0; i < 100 && alert && IsWindow(alert); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    if (!process.wait()) { process.terminate(); return false; }
    return window && retryOk && process.succeeded();
}

bool guiRecoveryRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd)
{
    Process process;
    if (!process.start(host, plugin, cwd, true)) return false;
    HWND window = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !window; ++i)
    {
        window = windowFor(process.info.dwProcessId);
        if (!window) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
    const auto recovery = std::filesystem::path(cwd) / L"hummingbird_state.bin.humming-stream.recovery";
    const auto previous = read(state);
    bool ok = window && std::filesystem::create_directory(recovery);
    if (ok)
    {
        PostMessageW(window, WM_CLOSE, 0, 0);
        HWND alert = nullptr;
        for (int i = 0; i < 300 && !process.exited() && !alert; ++i)
        {
            alert = windowFor(process.info.dwProcessId, false, L"Save failed");
            if (!alert) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        ok &= alert && !process.exited() && IsWindow(window) && read(state) == previous;
        if (alert) PostMessageW(alert, WM_CLOSE, 0, 0);
        for (int i = 0; i < 100 && alert && IsWindow(alert); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ok &= std::filesystem::remove(recovery);
    }
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    if (!process.wait()) { process.terminate(); return false; }
    return ok && process.succeeded();
}

bool recoveryStartup(const std::wstring& host, const std::wstring& cwd, const std::wstring& recovery)
{
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &security, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdError = writePipe;
    Process process;
    std::wstring command = L"\"" + host + L"\" --plugin \"intentionally-missing.vst3\"";
    const bool started = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, cwd.c_str(), &startup, &process.info) != FALSE;
    CloseHandle(writePipe);
    bool ok = started;
    if (started && !process.wait()) { process.terminate(); ok = false; }
    if (started) ok &= !process.succeeded();
    std::string output;
    char buffer[1024];
    DWORD count = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &count, nullptr) && count)
        output.append(buffer, count);
    CloseHandle(readPipe);
    ok &= output.find("PluginStateRecoveryRequired") != std::string::npos;
    ok &= output.find("hummingbird_state.bin.humming-stream.recovery") != std::string::npos;
    ok &= output.find("intentionally-missing") == std::string::npos;
    ok &= std::filesystem::exists(recovery);
    return ok;
}

bool mcpRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd)
{
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
    const SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(address);
    const bool reserved = probe != INVALID_SOCKET &&
        bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
        getsockname(probe, reinterpret_cast<sockaddr*>(&address), &size) == 0;
    if (probe != INVALID_SOCKET) closesocket(probe);
    WSACleanup();
    if (!reserved) return false;

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE childIn = nullptr, parentIn = nullptr, parentOut = nullptr, childOut = nullptr;
    if (!CreatePipe(&childIn, &parentIn, &security, 0) || !CreatePipe(&parentOut, &childOut, &security, 0))
    {
        if (childIn) CloseHandle(childIn);
        if (parentIn) CloseHandle(parentIn);
        if (parentOut) CloseHandle(parentOut);
        if (childOut) CloseHandle(childOut);
        return false;
    }
    SetHandleInformation(parentIn, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentOut, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = childIn;
    startup.hStdOutput = childOut;
    startup.hStdError = childOut;
    Process process;
    std::wstring command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" --mcp --port " +
                           std::to_wstring(ntohs(address.sin_port));
    const bool started = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, cwd.c_str(), &startup, &process.info) != FALSE;
    CloseHandle(childIn);
    CloseHandle(childOut);
    if (!started) { CloseHandle(parentIn); CloseHandle(parentOut); return false; }
    const std::string request = R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"savePluginState","arguments":{}}})" "\n";
    DWORD written = 0;
    bool ok = WriteFile(parentIn, request.data(), static_cast<DWORD>(request.size()), &written, nullptr) &&
              written == request.size();
    std::string response;
    for (int i = 0; i < 300 && !process.exited() && response.find('\n') == std::string::npos; ++i)
    {
        DWORD available = 0, count = 0;
        if (!PeekNamedPipe(parentOut, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available)
        {
            char buffer[1024];
            if (!ReadFile(parentOut, buffer, std::min<DWORD>(sizeof(buffer), available), &count, nullptr)) break;
            response.append(buffer, count);
        }
        else std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ok &= response.find("\"id\": 9") != std::string::npos &&
          response.find("\"isError\"") == std::string::npos &&
          response.find("\"result\"") != std::string::npos;
    CloseHandle(parentIn);
    if (!process.wait()) { process.terminate(); ok = false; }
    ok &= process.succeeded();
    if (!ok) std::cerr << "MCP process response: " << response << '\n';
    CloseHandle(parentOut);
    return ok;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) return 1;
    const auto cwd = std::filesystem::current_path() / (L"synthetic-host-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    const auto state = cwd / L"hummingbird_state.bin";
    bool ok = guiRun(argv[1], argv[2], cwd.wstring());
    if (!ok) std::cerr << "first GUI run failed\n";
    const auto first = read(state);
    ok &= !first.empty();
    const bool secondRun = guiRun(argv[1], argv[2], cwd.wstring());
    if (!secondRun) std::cerr << "second GUI run failed\n";
    ok &= secondRun;
    const auto second = read(state);
    ok &= !second.empty() && first != second;
    const bool retryRun = guiRun(argv[1], argv[2], cwd.wstring(), true);
    if (!retryRun) std::cerr << "GUI save retry failed\n";
    ok &= retryRun;
    const bool recoveryRun = guiRecoveryRun(argv[1], argv[2], cwd.wstring());
    if (!recoveryRun) std::cerr << "GUI recovery guard failed\n";
    ok &= recoveryRun;
    Process headless;
    if (headless.start(argv[1], argv[2], cwd.wstring(), false))
    {
        const auto name = L"Local\\humming-synthetic-render-" + std::to_wstring(headless.info.dwProcessId);
        HANDLE ready = nullptr;
        for (int i = 0; i < 300 && !headless.exited() && !ready; ++i)
        {
            ready = OpenEventW(SYNCHRONIZE, FALSE, name.c_str());
            if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        ok &= ready && WaitForSingleObject(ready, 15000) == WAIT_OBJECT_0;
        if (ready) CloseHandle(ready);
        ok &= !headless.exited() && !windowFor(headless.info.dwProcessId, true);
        Process duplicate;
        if (duplicate.start(argv[1], argv[2], cwd.wstring(), false))
        {
            if (!duplicate.wait()) { duplicate.terminate(); ok = false; }
            else ok &= !duplicate.succeeded();
        }
        else ok = false;
        ok &= !headless.exited();
        PostThreadMessageW(headless.info.dwThreadId, WM_QUIT, 0, 0);
        if (!headless.wait()) { headless.terminate(); ok = false; }
    }
    else ok = false;
    const bool mcpOk = mcpRun(argv[1], argv[2], cwd.wstring());
    if (!mcpOk) std::cerr << "MCP run failed\n";
    ok &= mcpOk;
    const auto recovery = cwd / L"hummingbird_state.bin.humming-stream.recovery";
    if (!std::filesystem::create_directory(recovery)) ok = false;
    else
    {
        const auto marker = recovery / L"intent";
        { std::ofstream out(marker, std::ios::binary); out << "unresolved"; }
        const auto previous = read(state);
        const auto intent = read(marker);
        ok &= recoveryStartup(argv[1], cwd.wstring(), recovery.wstring()) &&
              read(state) == previous && read(marker) == intent;
        ok &= std::filesystem::remove(marker);
        ok &= std::filesystem::remove(recovery);
    }
    std::filesystem::remove(state);
    std::filesystem::remove(cwd / L"score_stream.db");
    std::filesystem::remove(cwd / L"score_stream.db-wal");
    std::filesystem::remove(cwd / L"score_stream.db-shm");
    std::filesystem::remove(cwd / L"hummingbird_state.bin.humming-stream.lock");
    std::filesystem::remove(cwd);
    if (!ok) std::cerr << "synthetic VST3 process test failed\n";
    return ok ? 0 : 1;
}
