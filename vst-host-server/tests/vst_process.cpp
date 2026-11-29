#define NOMINMAX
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

struct WindowSearch { DWORD pid; HWND window = nullptr; bool any = false; };
BOOL CALLBACK findWindow(HWND window, LPARAM data)
{
    auto& search = *reinterpret_cast<WindowSearch*>(data);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    wchar_t title[128]{};
    GetWindowTextW(window, title, 128);
    if (pid == search.pid && IsWindowVisible(window) &&
        (search.any || std::wstring(title) == L"Hummingbird setup"))
    { search.window = window; return FALSE; }
    return TRUE;
}
HWND windowFor(DWORD pid, bool any = false)
{
    WindowSearch search{pid, nullptr, any};
    EnumWindows(findWindow, reinterpret_cast<LPARAM>(&search));
    return search.window;
}
std::vector<char> read(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
bool guiRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd)
{
    Process process;
    if (!process.start(host, plugin, cwd, true)) return false;
    HWND window = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !window; ++i)
    {
        window = windowFor(process.info.dwProcessId);
        if (!window) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    if (!process.wait()) { process.terminate(); return false; }
    return window && process.succeeded();
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) return 1;
    const auto cwd = std::filesystem::current_path() / (L"synthetic-host-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    const auto state = cwd / L"hummingbird_state.bin";
    bool ok = guiRun(argv[1], argv[2], cwd.wstring());
    const auto first = read(state);
    ok &= !first.empty();
    ok &= guiRun(argv[1], argv[2], cwd.wstring());
    const auto second = read(state);
    ok &= !second.empty() && first != second;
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
        PostThreadMessageW(headless.info.dwThreadId, WM_QUIT, 0, 0);
        if (!headless.wait()) { headless.terminate(); ok = false; }
    }
    else ok = false;
    std::filesystem::remove(state);
    std::filesystem::remove(cwd);
    if (!ok) std::cerr << "synthetic VST3 process test failed\n";
    return ok ? 0 : 1;
}
