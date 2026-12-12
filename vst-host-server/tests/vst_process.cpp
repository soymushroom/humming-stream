#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <UIAutomation.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#endif

namespace
{
struct Process
{
    PROCESS_INFORMATION info{};
    HANDLE guiReady = nullptr;
    HANDLE stopReady = nullptr;
    ~Process()
    {
        if (guiReady) CloseHandle(guiReady);
        if (stopReady) CloseHandle(stopReady);
        if (info.hThread) CloseHandle(info.hThread);
        if (info.hProcess) CloseHandle(info.hProcess);
    }
    bool prepareEnvironment(bool gui)
    {
        if (!SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1")) return false;
        if (!gui) return true;
        static unsigned sequence = 0;
        const auto name = L"Local\\humming-process-ready-" + std::to_wstring(GetCurrentProcessId()) +
                          L"-" + std::to_wstring(++sequence);
        guiReady = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        return guiReady && GetLastError() != ERROR_ALREADY_EXISTS &&
               SetEnvironmentVariableW(L"HUMMING_TEST_GUI_READY_EVENT", name.c_str());
    }
    static void clearEnvironment()
    {
        SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
        SetEnvironmentVariableW(L"HUMMING_TEST_GUI_READY_EVENT", nullptr);
    }
    bool start(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd, bool gui)
    {
        const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
        std::wstring command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" --profile \"" +
                               profile + L"\"" + (gui ? L" --gui" : L"");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        const bool started = prepareEnvironment(gui) &&
            CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                           nullptr, cwd.c_str(), &startup, &info) != FALSE;
        clearEnvironment();
        return started;
    }
    bool exited() const { return WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0; }
    bool wait() const { return WaitForSingleObject(info.hProcess, 15000) == WAIT_OBJECT_0; }
    bool terminate() const
    {
        return TerminateProcess(info.hProcess, 1) &&
               WaitForSingleObject(info.hProcess, 5000) == WAIT_OBJECT_0;
    }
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

class GuiReadiness
{
public:
    GuiReadiness()
        : initialized_(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
    {
        if (FAILED(initialized_) && initialized_ != RPC_E_CHANGED_MODE) return;
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&automation_)))) return;
        VARIANT name{};
        name.vt = VT_BSTR;
        name.bstrVal = SysAllocString(L"Ready to save (rechecked on save)");
        if (name.bstrVal) automation_->CreatePropertyCondition(UIA_NamePropertyId, name, &condition_);
        VariantClear(&name);
    }
    ~GuiReadiness()
    {
        if (condition_) condition_->Release();
        if (automation_) automation_->Release();
        if (SUCCEEDED(initialized_)) CoUninitialize();
    }
    bool ready(HWND window) const
    {
        if (!automation_ || !condition_) return false;
        IUIAutomationElement* root = nullptr;
        if (FAILED(automation_->ElementFromHandle(window, &root)) || !root) return false;
        IUIAutomationElement* found = nullptr;
        const bool matched = SUCCEEDED(root->FindFirst(TreeScope_Descendants, condition_, &found)) && found;
        if (found) found->Release();
        root->Release();
        return matched;
    }
    bool invokeStop(HWND window) const
    {
        if (!automation_) return false;
        IUIAutomationElement* root = nullptr;
        if (FAILED(automation_->ElementFromHandle(window, &root)) || !root) return false;
        VARIANT name{};
        name.vt = VT_BSTR;
        name.bstrVal = SysAllocString(L"Stop");
        IUIAutomationCondition* condition = nullptr;
        if (name.bstrVal) automation_->CreatePropertyCondition(UIA_NamePropertyId, name, &condition);
        VariantClear(&name);
        IUIAutomationElement* found = nullptr;
        if (condition) root->FindFirst(TreeScope_Descendants, condition, &found);
        IUIAutomationInvokePattern* invoke = nullptr;
        CONTROLTYPEID type = 0;
        if (found && SUCCEEDED(found->get_CurrentControlType(&type)) && type == UIA_ButtonControlTypeId)
            found->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke));
        const bool invoked = invoke && SUCCEEDED(invoke->Invoke());
        if (invoke) invoke->Release();
        if (found) found->Release();
        if (condition) condition->Release();
        root->Release();
        return invoked;
    }
private:
    HRESULT initialized_;
    IUIAutomation* automation_ = nullptr;
    IUIAutomationCondition* condition_ = nullptr;
};

HWND waitForWindow(const Process& process, const wchar_t* title = L"Hummingbird setup")
{
    HWND window = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !window; ++i)
    {
        window = windowFor(process.info.dwProcessId, false, title);
        if (!window) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return window;
}

bool stopAndWaitReady(const Process& process, HWND window)
{
    if (!window || process.exited()) return false;
    if (process.guiReady && !ResetEvent(process.guiReady)) return false;
    GuiReadiness status;
    if (!status.invokeStop(window)) return false;
    // The production host has no test event, so observe its actual status label.
    for (int i = 0; i < 300 && !process.exited(); ++i)
    {
        if ((process.guiReady && WaitForSingleObject(process.guiReady, 0) == WAIT_OBJECT_0) ||
            status.ready(window))
            return !process.exited();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::cerr << "GUI stop did not reach observed save readiness\n";
    return false;
}

std::string readMcpResponse(const Process& process, HANDLE pipe, int id)
{
    const auto marker = "\"id\": " + std::to_string(id);
    std::string response;
    for (int i = 0; i < 300 && !process.exited(); ++i)
    {
        DWORD available = 0, count = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available)
        {
            char buffer[2048];
            if (!ReadFile(pipe, buffer, std::min<DWORD>(sizeof(buffer), available), &count, nullptr)) break;
            response.append(buffer, count);
            const auto position = response.find(marker);
            if (position != std::string::npos && response.find('\n', position) != std::string::npos) break;
        }
        else std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return response;
}

struct ChildBoundsCheck { RECT client; unsigned children = 0; bool fits = true; };
BOOL CALLBACK checkChildBounds(HWND child, LPARAM data)
{
    if (!IsWindowVisible(child)) return TRUE;
    auto& check = *reinterpret_cast<ChildBoundsCheck*>(data);
    RECT bounds{};
    ++check.children;
    check.fits &= GetWindowRect(child, &bounds) &&
        bounds.left >= check.client.left && bounds.top >= check.client.top &&
        bounds.right <= check.client.right && bounds.bottom <= check.client.bottom;
    return TRUE;
}

bool editorResizeRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd)
{
    const auto prefix = L"Local\\humming-editor-resize-" + std::to_wstring(GetCurrentProcessId());
    const auto request = CreateEventW(nullptr, FALSE, FALSE, (prefix + L"-request").c_str());
    const bool requestCreated = request && GetLastError() != ERROR_ALREADY_EXISTS;
    const auto resized = CreateEventW(nullptr, FALSE, FALSE, (prefix + L"-resized").c_str());
    const bool resizedCreated = resized && GetLastError() != ERROR_ALREADY_EXISTS;
    if (!requestCreated || !resizedCreated)
    { if (request) CloseHandle(request); if (resized) CloseHandle(resized); return false; }
    Process process;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_EDITOR_RESIZE", prefix.c_str());
    const bool started = process.start(host, plugin, cwd, true);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_EDITOR_RESIZE", nullptr);
    const auto window = started ? waitForWindow(process) : nullptr;
    bool ok = window != nullptr;
    for (const bool growing : {true, false})
    {
        RECT before{}, after{};
        bool followed = false;
        if (!window || process.exited() || !GetClientRect(window, &before) || !SetEvent(request) ||
            WaitForSingleObject(resized, 5000) != WAIT_OBJECT_0)
        { ok = false; break; }
        for (int i = 0; i < 100 && !process.exited(); ++i)
        {
            if (!GetClientRect(window, &after)) break;
            const auto widthChange = after.right - before.right;
            const auto heightChange = after.bottom - before.bottom;
            ChildBoundsCheck check{after};
            MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&check.client), 2);
            EnumChildWindows(window, checkChildBounds, reinterpret_cast<LPARAM>(&check));
            followed = check.children && check.fits &&
                (growing ? widthChange > 100 && heightChange > 100
                         : widthChange < -100 && heightChange < -100);
            if (followed) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (!followed)
        {
            std::cerr << "editor resize not followed: " << before.right << 'x' << before.bottom
                      << " -> " << after.right << 'x' << after.bottom << '\n';
            ok = false;
            break;
        }
    }
    if (started)
    {
        const bool ready = stopAndWaitReady(process, window);
        ok &= ready;
        if (ready) PostMessageW(window, WM_CLOSE, 0, 0);
        if (!ready || !process.wait()) { process.terminate(); ok = false; }
        ok &= process.succeeded() && !read(std::filesystem::path(cwd) / L"hummingbird_state.bin").empty();
    }
    CloseHandle(request);
    CloseHandle(resized);
    return ok;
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
    if (!stopAndWaitReady(process, window))
    {
        process.terminate();
        return false;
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

bool guiRecoveryRun(const std::wstring& host, const std::wstring& testHost,
                    const std::wstring& plugin, const std::wstring& cwd)
{
    const auto eventName = L"Local\\humming-test-exit-" + std::to_wstring(GetCurrentProcessId());
    const auto exitEvent = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());
    if (!exitEvent || GetLastError() == ERROR_ALREADY_EXISTS)
    { if (exitEvent) CloseHandle(exitEvent); return false; }
    Process process;
    SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", eventName.c_str());
    const auto started = process.start(testHost, plugin, cwd, true);
    SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", nullptr);
    if (!started) { CloseHandle(exitEvent); return false; }
    HWND window = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !window; ++i)
    {
        window = windowFor(process.info.dwProcessId);
        if (!window) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
    const auto recovery = std::filesystem::path(cwd) / L"hummingbird_state.bin.humming-stream.recovery";
    const auto previous = read(state);
    bool ok = window && stopAndWaitReady(process, window) && std::filesystem::create_directory(recovery);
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
        if (alert && IsWindow(alert)) ok = false;
        if (ok)
        {
            ok &= std::filesystem::remove(recovery);
            PostMessageW(window, WM_CLOSE, 0, 0);
            alert = nullptr;
            for (int i = 0; i < 300 && !process.exited() && !alert; ++i)
            {
                alert = windowFor(process.info.dwProcessId, false, L"Save failed");
                if (!alert) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            ok &= alert && !process.exited() && IsWindow(window) && read(state) == previous;
            if (alert) PostMessageW(alert, WM_CLOSE, 0, 0);
        }
    }
    const bool signalled = SetEvent(exitEvent) != FALSE;
    if (!signalled || !process.wait())
    {
        if (!process.exited() && !process.terminate())
        {
            std::cerr << "Could not terminate synthetic host process " << process.info.dwProcessId << '\n';
            std::exit(1);
        }
        CloseHandle(exitEvent);
        return false;
    }
    CloseHandle(exitEvent);
    if (!ok) std::cerr << "recovery test did not preserve the GUI after resolution\n";
    if (!process.succeeded()) std::cerr << "recovery test host exited with an error\n";
    const bool restarted = ok && process.succeeded() && guiRun(host, plugin, cwd);
    if (!restarted) std::cerr << "recovery test restart failed\n";
    return ok && process.succeeded() && restarted;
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
    const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
    std::wstring command = L"\"" + host + L"\" --plugin \"intentionally-missing.vst3\" --profile \"" +
                           profile + L"\"";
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
    ok &= output.find("target: ") != std::string::npos && output.find("new state: ") != std::string::npos &&
          output.find("backup: ") != std::string::npos && output.find("intent: ") != std::string::npos &&
          output.find("restore: ") != std::string::npos && output.find("resolution: ") != std::string::npos &&
          output.find("recovery directory: ") != std::string::npos &&
          output.find("intent (present)") != std::string::npos &&
          output.find("new-state (missing)") != std::string::npos;
    ok &= output.find("intentionally-missing") == std::string::npos;
    ok &= std::filesystem::exists(recovery);
    return ok;
}

bool guiFailureRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd)
{
    const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
    const auto before = read(state);
    Process process;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", L"1");
    const bool started = process.start(host, plugin, cwd, true);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", nullptr);
    if (!started) return false;
    HWND window = nullptr, alert = nullptr;
    for (int i = 0; i < 300 && !process.exited() && (!window || !alert); ++i)
    {
        window = windowFor(process.info.dwProcessId);
        alert = windowFor(process.info.dwProcessId, false, L"Plugin processing failed");
        if (!window || !alert) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    bool ok = window && alert && !process.exited();
    if (!ok) std::cerr << "GUI failure: initial window=" << !!window << " alert=" << !!alert
                       << " exited=" << process.exited() << '\n';
    if (alert) PostMessageW(alert, WM_CLOSE, 0, 0);
    for (int i = 0; i < 100 && alert && IsWindow(alert); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    for (const int choice : {IDCANCEL, IDOK})
    {
        if (!window || process.exited()) { std::cerr << "GUI failure: window unavailable before choice " << choice << '\n'; ok = false; break; }
        PostMessageW(window, WM_CLOSE, 0, 0);
        HWND confirm = nullptr;
        for (int i = 0; i < 300 && !process.exited() && !confirm; ++i)
        {
            confirm = windowFor(process.info.dwProcessId, false, L"Plugin processing failed");
            if (!confirm) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (!confirm) { std::cerr << "GUI failure: missing confirmation for choice " << choice << '\n'; ok = false; break; }
        PostMessageW(confirm, WM_COMMAND, choice, 0);
        for (int i = 0; i < 100 && IsWindow(confirm); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (choice == IDCANCEL)
        {
            const bool cancelled = !process.exited() && IsWindow(window) && read(state) == before;
            if (!cancelled) std::cerr << "GUI failure: cancel check failed\n";
            ok &= cancelled;
        }
    }
    if (!process.wait()) { std::cerr << "GUI failure: exit timeout\n"; process.terminate(); return false; }
    if (!process.succeeded()) std::cerr << "GUI failure: host exit failure\n";
    if (read(state) != before) std::cerr << "GUI failure: state changed\n";
    return ok && process.succeeded() && read(state) == before;
}

bool guiFailureDuringWrite(const std::wstring& host, const std::wstring& plugin,
                           const std::wstring& cwd, unsigned scenario)
{
    const auto prefix = L"Local\\humming-gui-race-" + std::to_wstring(GetCurrentProcessId()) +
                        L"-" + std::to_wstring(scenario);
    std::vector<HANDLE> events;
    for (const auto* suffix : {L"-started", L"-release", L"-fault", L"-completed", L"-exit",
                               L"-answered", L"-success", L"-timeout", L"-cancel-applied"})
    {
        const auto event = CreateEventW(nullptr, TRUE, FALSE, (prefix + suffix).c_str());
        if (!event || GetLastError() == ERROR_ALREADY_EXISTS)
        {
            if (event) CloseHandle(event);
            for (const auto handle : events) CloseHandle(handle);
            return false;
        }
        events.push_back(event);
    }
    const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
    const auto before = read(state);
    const auto expectedPath = std::filesystem::path(cwd) / L"humming-test-expected.bin";
    Process process;
    SetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix.c_str());
    SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", (prefix + L"-exit").c_str());
    const bool writeFailure = scenario == 1 || scenario == 2;
    SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", writeFailure ? L"1" : L"0");
    const bool started = process.start(host, plugin, cwd, true);
    SetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", nullptr);
    if (!started) { for (const auto handle : events) CloseHandle(handle); return false; }
    const auto waitWindow = [&](const wchar_t* title) {
        HWND result = nullptr;
        for (int i = 0; i < 300 && !process.exited() && !result; ++i)
        {
            result = windowFor(process.info.dwProcessId, false, title);
            if (!result) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return result;
    };
    const auto window = waitWindow(L"Hummingbird setup");
    bool ok = window != nullptr;
    ok &= stopAndWaitReady(process, window);
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    ok &= WaitForSingleObject(events[0], 15000) == WAIT_OBJECT_0;
    SetEvent(events[2]);
    auto alert = waitWindow(L"Plugin processing failed");
    ok &= alert != nullptr;
    if (alert) PostMessageW(alert, WM_CLOSE, 0, 0);
    for (int i = 0; i < 100 && alert && IsWindow(alert); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    auto confirm = waitWindow(L"Plugin processing failed");
    ok &= confirm != nullptr && !process.exited() &&
          WaitForSingleObject(events[3], 0) == WAIT_TIMEOUT &&
          WaitForSingleObject(events[7], 0) == WAIT_TIMEOUT;
    if (confirm)
    {
        DWORD_PTR result = 0;
        ok &= SendMessageTimeoutW(window, WM_CLOSE, 0, 0, SMTO_ABORTIFHUNG, 3000, &result) != 0;
        ok &= IsWindow(confirm) && !process.exited();
    }
    if ((scenario == 2 || scenario == 3 || scenario == 4) && confirm)
    {
        PostMessageW(confirm, WM_COMMAND, scenario == 3 ? IDCANCEL : IDOK, 0);
        ok &= WaitForSingleObject(events[5], 15000) == WAIT_OBJECT_0 &&
              WaitForSingleObject(events[3], 0) == WAIT_TIMEOUT &&
              WaitForSingleObject(events[7], 0) == WAIT_TIMEOUT &&
              !process.exited() && IsWindow(window);
        if (scenario == 3) ok &= WaitForSingleObject(events[8], 15000) == WAIT_OBJECT_0;
        for (int i = 0; i < 100 && IsWindow(confirm); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ok &= !IsWindow(confirm);
    }
    SetEvent(events[1]);
    ok &= WaitForSingleObject(events[3], 15000) == WAIT_OBJECT_0;
    ok &= WaitForSingleObject(events[7], 0) == WAIT_TIMEOUT;
    ok &= WaitForSingleObject(events[6], 0) == (writeFailure ? WAIT_TIMEOUT : WAIT_OBJECT_0);
    if ((scenario == 0 || scenario == 1) && confirm)
    {
        ok &= IsWindow(confirm) && !process.exited();
        PostMessageW(confirm, WM_COMMAND, scenario == 0 ? IDCANCEL : IDOK, 0);
        for (int i = 0; i < 100 && IsWindow(confirm); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ok &= !IsWindow(confirm);
        if (scenario == 0) ok &= WaitForSingleObject(events[8], 15000) == WAIT_OBJECT_0;
    }
    if (writeFailure)
    {
        auto saveAlert = waitWindow(L"Save failed");
        ok &= saveAlert != nullptr && !process.exited() && read(state) == before;
        if (saveAlert) PostMessageW(saveAlert, WM_CLOSE, 0, 0);
    }
    else
    {
        ok &= !read(expectedPath).empty() && read(state) == read(expectedPath);
        if (scenario != 4) ok &= !process.exited() && IsWindow(window);
    }
    if (scenario == 3 && window)
    {
        PostMessageW(window, WM_CLOSE, 0, 0);
        auto secondConfirm = waitWindow(L"Plugin processing failed");
        ok &= secondConfirm != nullptr && !process.exited();
        if (secondConfirm) PostMessageW(secondConfirm, WM_COMMAND, IDOK, 0);
    }
    if (!ok) std::cerr << "race detail " << scenario
                       << " success-event=" << WaitForSingleObject(events[6], 0)
                       << " timeout-event=" << WaitForSingleObject(events[7], 0)
                       << " before-size=" << before.size() << " expected-size=" << read(expectedPath).size()
                       << " actual-size=" << read(state).size()
                       << " expected-match=" << (read(state) == read(expectedPath))
                       << " process-exited=" << process.exited() << '\n';
    if (confirm && IsWindow(confirm)) PostMessageW(confirm, WM_COMMAND, IDCANCEL, 0);
    if (scenario < 3 || !ok) SetEvent(events[4]);
    if (!process.wait()) { process.terminate(); ok = false; }
    ok &= process.succeeded();
    ok &= std::filesystem::remove(expectedPath);
    for (const auto handle : events) CloseHandle(handle);
    return ok;
}

bool mcpRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd,
            bool failProcessing = false, int responseFailure = 0, int errorMode = 0,
            bool trackWrites = false, bool gui = false, bool recovery = false)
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
    const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
    const bool prepareViaStopHook = responseFailure != 0 && !gui;
    std::wstring command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" --profile \"" +
                           profile + L"\" --mcp --port " +
                           std::to_wstring(ntohs(address.sin_port)) + (gui ? L" --gui" : L"");
    const auto stopReadyName = L"Local\\humming-mcp-stop-ready-" + std::to_wstring(GetCurrentProcessId());
    if (prepareViaStopHook)
    {
        process.stopReady = CreateEventW(nullptr, TRUE, FALSE, stopReadyName.c_str());
        if (!process.stopReady || GetLastError() == ERROR_ALREADY_EXISTS)
        {
            CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
            return false;
        }
    }
    const auto exitName = L"Local\\humming-mcp-failure-exit-" + std::to_wstring(GetCurrentProcessId());
    const auto exitEvent = (responseFailure || gui) ? CreateEventW(nullptr, TRUE, FALSE, exitName.c_str()) : nullptr;
    if ((responseFailure || gui) && (!exitEvent || GetLastError() == ERROR_ALREADY_EXISTS))
    {
        if (exitEvent) CloseHandle(exitEvent);
        CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
        return false;
    }
    const auto semaphoreName = L"Local\\humming-mcp-failure-writes-" + std::to_wstring(GetCurrentProcessId());
    const auto writes = (responseFailure || trackWrites) ? CreateSemaphoreW(nullptr, 0, 100, semaphoreName.c_str()) : nullptr;
    if ((responseFailure || trackWrites) && (!writes || GetLastError() == ERROR_ALREADY_EXISTS))
    {
        if (writes) CloseHandle(writes);
        if (exitEvent) CloseHandle(exitEvent);
        CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
        return false;
    }
    const auto streamsName = L"Local\\humming-mcp-failure-streams-" + std::to_wstring(GetCurrentProcessId());
    const auto streams = responseFailure ? CreateEventW(nullptr, TRUE, FALSE, streamsName.c_str()) : nullptr;
    if (responseFailure && (!streams || GetLastError() == ERROR_ALREADY_EXISTS))
    {
        if (streams) CloseHandle(streams);
        CloseHandle(writes); CloseHandle(exitEvent);
        CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
        return false;
    }
    const auto eofName = L"Local\\humming-mcp-gui-eof-" + std::to_wstring(GetCurrentProcessId());
    const auto eofEvent = gui ? CreateEventW(nullptr, TRUE, FALSE, eofName.c_str()) : nullptr;
    if (gui && (!eofEvent || GetLastError() == ERROR_ALREADY_EXISTS))
    {
        if (eofEvent) CloseHandle(eofEvent);
        if (streams) CloseHandle(streams);
        if (writes) CloseHandle(writes);
        if (exitEvent) CloseHandle(exitEvent);
        CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
        return false;
    }
    HANDLE childError = nullptr, parentError = nullptr;
    if (errorMode)
    {
        const bool errorCreated = errorMode == 1
            ? DuplicateHandle(GetCurrentProcess(), childOut, GetCurrentProcess(), &childError,
                              0, TRUE, DUPLICATE_SAME_ACCESS) != FALSE
            : CreatePipe(&parentError, &childError, &security, 0) != FALSE;
        if (!errorCreated)
        {
            if (streams) CloseHandle(streams);
            if (writes) CloseHandle(writes);
            if (exitEvent) CloseHandle(exitEvent);
            if (eofEvent) CloseHandle(eofEvent);
            CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
            return false;
        }
        if (parentError) SetHandleInformation(parentError, HANDLE_FLAG_INHERIT, 0);
        startup.hStdError = childError;
    }
    const auto probeName = L"Local\\humming-mcp-recovery-probe-" + std::to_wstring(GetCurrentProcessId());
    HANDLE recoveryProbe = nullptr, exceptionProbe = nullptr;
    if (recovery && responseFailure)
    {
        recoveryProbe = CreateEventW(nullptr, TRUE, FALSE, probeName.c_str());
        const bool probeCreated = recoveryProbe && GetLastError() != ERROR_ALREADY_EXISTS;
        exceptionProbe = CreateEventW(nullptr, TRUE, FALSE, (probeName + L"-exception").c_str());
        const bool exceptionCreated = exceptionProbe && GetLastError() != ERROR_ALREADY_EXISTS;
        if (!probeCreated || !exceptionCreated)
        {
            if (recoveryProbe) CloseHandle(recoveryProbe);
            if (exceptionProbe) CloseHandle(exceptionProbe);
            if (parentError) CloseHandle(parentError);
            if (childError) CloseHandle(childError);
            if (streams) CloseHandle(streams);
            if (writes) CloseHandle(writes);
            if (exitEvent) CloseHandle(exitEvent);
            if (eofEvent) CloseHandle(eofEvent);
            CloseHandle(childIn); CloseHandle(parentIn); CloseHandle(childOut); CloseHandle(parentOut);
            return false;
        }
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY_PROBE", probeName.c_str());
    }
    if (failProcessing) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", L"1");
    if (exitEvent) SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", exitName.c_str());
    if (eofEvent) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_EOF_EVENT", eofName.c_str());
    if (responseFailure)
    {
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RESPONSE_FAILURE", responseFailure == 1 ? L"1" : L"2");
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STREAM_EVENT", streamsName.c_str());
    }
    if (writes) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_WRITER_SEMAPHORE", semaphoreName.c_str());
    if (recovery) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY", L"1");
    if (errorMode == 2) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_SEPARATE_ERROR", L"1");
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STDOUT_PROBE", L"1");
    if (prepareViaStopHook)
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", stopReadyName.c_str());
    const bool started = process.prepareEnvironment(gui) &&
        CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                       nullptr, cwd.c_str(), &startup, &process.info) != FALSE;
    Process::clearEnvironment();
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STDOUT_PROBE", nullptr);
    if (prepareViaStopHook) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", nullptr);
    if (failProcessing) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", nullptr);
    if (exitEvent) SetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", nullptr);
    if (eofEvent) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_EOF_EVENT", nullptr);
    if (responseFailure)
    {
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RESPONSE_FAILURE", nullptr);
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STREAM_EVENT", nullptr);
    }
    if (writes) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_WRITER_SEMAPHORE", nullptr);
    if (recovery) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY", nullptr);
    if (errorMode == 2) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_SEPARATE_ERROR", nullptr);
    if (recoveryProbe) SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY_PROBE", nullptr);
    CloseHandle(childIn);
    CloseHandle(childOut);
    if (childError) CloseHandle(childError);
    if (!started) { CloseHandle(parentIn); CloseHandle(parentOut); if (parentError) CloseHandle(parentError); if (exitEvent) CloseHandle(exitEvent); if (writes) CloseHandle(writes); if (streams) CloseHandle(streams); if (eofEvent) CloseHandle(eofEvent); if (recoveryProbe) CloseHandle(recoveryProbe); if (exceptionProbe) CloseHandle(exceptionProbe); return false; }
    if (failProcessing) std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    const std::string request = R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"savePluginState","arguments":{}}})" "\n";
    const auto beforeRecovery = recovery ? read(std::filesystem::path(cwd) / L"hummingbird_state.bin") : std::vector<char>{};
    DWORD written = 0;
    bool ok = true;
    if (!failProcessing)
    {
        if (prepareViaStopHook)
        {
            // The test host must request stop through the shared gate and signal only
            // after its receipt and silence checks, without capturing or writing state.
            const auto prepared = WaitForSingleObject(process.stopReady, 15000);
            if (prepared != WAIT_OBJECT_0 || process.exited())
            {
                std::cerr << "headless stop/silence preparation was not confirmed; "
                             "HUMMING_TEST_MCP_STOP_READY_EVENT host hook is required; wait="
                          << prepared << " exited=" << process.exited() << '\n';
                CloseHandle(parentIn);
                SetEvent(exitEvent);
                if (!process.wait() && !process.terminate())
                {
                    std::cerr << "Could not terminate synthetic host process " << process.info.dwProcessId << '\n';
                    std::exit(1);
                }
                CloseHandle(parentOut);
                if (parentError) CloseHandle(parentError);
                if (exitEvent) CloseHandle(exitEvent);
                if (writes) CloseHandle(writes);
                if (streams) CloseHandle(streams);
                if (eofEvent) CloseHandle(eofEvent);
                if (recoveryProbe) CloseHandle(recoveryProbe);
                if (exceptionProbe) CloseHandle(exceptionProbe);
                return false;
            }
            ok &= !windowFor(process.info.dwProcessId, true) &&
                  WaitForSingleObject(writes, 0) == WAIT_TIMEOUT;
        }
        else if (gui)
            ok &= stopAndWaitReady(process, waitForWindow(process));
        else
        {
            const std::string stop = R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"stopPlayback","arguments":{}}})" "\n";
            const bool sent = WriteFile(parentIn, stop.data(), static_cast<DWORD>(stop.size()), &written, nullptr) &&
                              written == stop.size();
            const auto stopped = sent ? readMcpResponse(process, parentOut, 8) : std::string{};
            ok &= sent && stopped.find("\"id\": 8") != std::string::npos &&
                  stopped.find("\"result\"") != std::string::npos &&
                  stopped.find("\"isError\"") == std::string::npos &&
                  stopped.find("mcp-stdout-probe") == std::string::npos;
        }
    }
    ok &= WriteFile(parentIn, request.data(), static_cast<DWORD>(request.size()), &written, nullptr) &&
          written == request.size();
    std::string response;
    if (responseFailure)
    {
        bool brokenPipe = false;
        for (int i = 0; i < 300 && !process.exited(); ++i)
        {
            DWORD available = 0, count = 0;
            if (!PeekNamedPipe(parentOut, nullptr, 0, nullptr, &available, nullptr))
            {
                brokenPipe = GetLastError() == ERROR_BROKEN_PIPE;
                break;
            }
            if (available)
            {
                char buffer[1024];
                if (!ReadFile(parentOut, buffer, std::min<DWORD>(sizeof(buffer), available), &count, nullptr)) break;
                response.append(buffer, count);
            }
            else std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        ok &= brokenPipe && !process.exited() &&
              response.find("\"id\": 9") == std::string::npos &&
              (responseFailure != 2 || (!response.empty() && response.back() == '{')) &&
              WaitForSingleObject(streams, 1000) == WAIT_OBJECT_0 &&
              WaitForSingleObject(writes, 0) == WAIT_OBJECT_0 &&
              WaitForSingleObject(writes, 500) == WAIT_TIMEOUT &&
              (!recovery || read(std::filesystem::path(cwd) / L"hummingbird_state.bin") == beforeRecovery);
        CloseHandle(parentIn);
        SetEvent(exitEvent);
        if (!process.wait())
        {
            if (!process.terminate())
            {
                std::cerr << "Could not terminate synthetic host process " << process.info.dwProcessId << '\n';
                std::exit(1);
            }
            ok = false;
        }
        ok &= process.succeeded();
        ok &= WaitForSingleObject(writes, 0) == WAIT_TIMEOUT;
        if (recoveryProbe)
        {
            const auto marker = std::filesystem::path(cwd) / L"hummingbird_state.bin.humming-stream.recovery" / L"writer-marker";
            const auto expected = std::vector<char>{'p', 'r', 'e', 's', 'e', 'r', 'v', 'e'};
            ok &= WaitForSingleObject(exceptionProbe, 0) == WAIT_OBJECT_0 &&
                  WaitForSingleObject(recoveryProbe, 0) == WAIT_OBJECT_0 &&
                  read(std::filesystem::path(cwd) / L"hummingbird_state.bin") == beforeRecovery &&
                  read(marker) == expected;
            CloseHandle(recoveryProbe);
            CloseHandle(exceptionProbe);
            if (std::filesystem::exists(marker)) ok &= std::filesystem::remove(marker);
            const auto directory = marker.parent_path();
            if (std::filesystem::exists(directory)) ok &= std::filesystem::remove(directory);
        }
        if (parentError)
        {
            std::string errorOutput;
            char buffer[1024];
            DWORD count = 0;
            while (ReadFile(parentError, buffer, sizeof(buffer), &count, nullptr) && count)
                errorOutput.append(buffer, count);
            ok &= errorOutput.find("separate-stderr-intact") != std::string::npos;
        }
        if (!ok) std::cerr << "MCP failed response was not terminated safely: " << response << '\n';
        CloseHandle(exitEvent);
        CloseHandle(writes);
        CloseHandle(streams);
        CloseHandle(parentOut);
        if (parentError) CloseHandle(parentError);
        return ok;
    }
    response = readMcpResponse(process, parentOut, 9);
    ok &= response.find("mcp-stdout-probe") == std::string::npos;
    if (!failProcessing)
        for (int i = 0; i < 150 &&
             (response.find("PluginStateNotSilent") != std::string::npos ||
              response.find("PluginStateNotStopped") != std::string::npos); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const bool sent = WriteFile(parentIn, request.data(), static_cast<DWORD>(request.size()), &written, nullptr) &&
                              written == request.size();
            ok &= sent;
            if (!sent) break;
            response = readMcpResponse(process, parentOut, 9);
        }
    ok &= response.find("\"id\": 9") != std::string::npos &&
          response.find("\"result\"") != std::string::npos;
    if (failProcessing)
        ok &= response.find("\"isError\"") != std::string::npos &&
              response.find("PluginStateUnavailable") != std::string::npos && !process.exited();
    else if (recovery)
        ok &= response.find("\"isError\"") != std::string::npos &&
              response.find("PluginStateRecoveryRequired") != std::string::npos;
    else ok &= response.find("\"isError\"") == std::string::npos;
    CloseHandle(parentIn);
    if (gui)
    {
        ok &= WaitForSingleObject(eofEvent, 15000) == WAIT_OBJECT_0 &&
              !process.exited() && windowFor(process.info.dwProcessId);
        SetEvent(exitEvent);
    }
    if (!process.wait())
    {
        if (!process.terminate())
        {
            std::cerr << "Could not terminate synthetic host process " << process.info.dwProcessId << '\n';
            std::exit(1);
        }
        ok = false;
    }
    DWORD exitCode = 0;
    ok &= GetExitCodeProcess(process.info.hProcess, &exitCode) &&
          exitCode == (recovery ? 1u : 0u);
    if (recovery)
    {
        char buffer[1024];
        DWORD count = 0;
        while (ReadFile(parentOut, buffer, sizeof(buffer), &count, nullptr) && count)
            response.append(buffer, count);
        ok &= response.find("PluginStateRecoveryRequired: synthetic recovery") != std::string::npos &&
              read(std::filesystem::path(cwd) / L"hummingbird_state.bin") == beforeRecovery;
    }
    if (writes)
    {
        ok &= WaitForSingleObject(writes, 0) == WAIT_OBJECT_0 &&
              WaitForSingleObject(writes, 0) == WAIT_TIMEOUT;
        CloseHandle(writes);
    }
    if (parentError)
    {
        std::string errorOutput;
        char buffer[1024];
        DWORD count = 0;
        while (ReadFile(parentError, buffer, sizeof(buffer), &count, nullptr) && count)
            errorOutput.append(buffer, count);
        ok &= errorOutput.find("mcp-stdout-probe-crt") != std::string::npos &&
              errorOutput.find("mcp-stdout-probe-win32") != std::string::npos;
    }
    if (!ok) std::cerr << "MCP process response: " << response << '\n';
    if (exitEvent) CloseHandle(exitEvent);
    if (eofEvent) CloseHandle(eofEvent);
    CloseHandle(parentOut);
    if (parentError) CloseHandle(parentError);
    return ok;
}

bool safeMcpRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd,
                bool chordPreroll = false)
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
    auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
    if (chordPreroll)
    {
        profile = (std::filesystem::path(cwd) / L"profile.yaml").wstring();
        std::ofstream fixture{std::filesystem::path(profile)};
        fixture << R"(schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: 5
  velocity: 100
  stageGapMs: 50
  chordStageGapMs: 100
  singleNoteMappings: {}
  chordShapeKeys: {shape1: 19}
  strumKeys: {fullDown: 40}
  controllers: {autoSustain: 54}
  controllerValues: {autoSustainOff: 127}
notationMappings:
  chords: {C: major}
logicalActions:
  singleNote:
    instrumentSelection: {method: instrumentSelectKey, midiNote: 17}
  major:
    chordSelection: {method: chordRecognition, midiNotes: [17, 20, 24]}
    shapeSelection: {method: keySwitch, midiNote: 19}
articulations:
  normal: {trigger: normalKey}
  strumDown: {triggerKey: fullDown}
)";
        if (!fixture)
        {
            CloseHandle(childIn);
            CloseHandle(parentIn);
            CloseHandle(parentOut);
            CloseHandle(childOut);
            return false;
        }
    }
    std::wstring command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" --profile \"" +
                           profile + L"\" --mcp --port " + std::to_wstring(ntohs(address.sin_port));
    Process process;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1");
    const bool started = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, cwd.c_str(), &startup, &process.info) != FALSE;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
    CloseHandle(childIn);
    CloseHandle(childOut);
    if (!started) { CloseHandle(parentIn); CloseHandle(parentOut); return false; }

    auto call = [&](int id, const char* name, const std::string& arguments = "{}") {
        const auto request = std::string("{\"jsonrpc\":\"2.0\",\"id\":") + std::to_string(id) +
            ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + name + "\",\"arguments\":" +
            arguments + "}}\n";
        DWORD written = 0;
        if (!WriteFile(parentIn, request.data(), static_cast<DWORD>(request.size()), &written, nullptr) ||
            written != request.size()) return std::string{};
        std::string response;
        for (int i = 0; i < 300 && !process.exited(); ++i)
        {
            DWORD available = 0, count = 0;
            if (!PeekNamedPipe(parentOut, nullptr, 0, nullptr, &available, nullptr)) break;
            if (available)
            {
                char buffer[2048];
                if (!ReadFile(parentOut, buffer, std::min<DWORD>(sizeof(buffer), available), &count, nullptr)) break;
                response.append(buffer, count);
                const auto marker = response.find("\"id\": " + std::to_string(id));
                if (marker != std::string::npos && response.find('\n', marker) != std::string::npos) break;
            }
            else std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return response;
    };
    const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
    const auto first = call(1, "savePluginState");
    bool ok = first.find("PluginStateNotStopped") != std::string::npos && !std::filesystem::exists(state);
    if (chordPreroll)
    {
        const auto added = call(101, "applyScoreBatch",
            R"({"expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[{"kind":"chord","notation":"C","articulation":"strumDown","beatOffset":"0/1","duration":"2/1"}]}]}]})");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto status = call(102, "getPlaybackStatus");
        const bool played = added.find("\"isError\"") == std::string::npos &&
                            status.find("measureId") != std::string::npos &&
                            status.find("lastError\\\": null") != std::string::npos;
        if (!played) std::cerr << "100ms chord playback failed: " << added << status << '\n';
        ok &= played;
    }
    const auto stop = call(2, "stopPlayback");
    ok &= stop.find("\"isError\"") == std::string::npos && stop.find("\"result\"") != std::string::npos;
    std::string saved;
    for (int i = 0; i < 30; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        saved = call(3 + i, "savePluginState");
        if (saved.find("\"result\"") != std::string::npos &&
            saved.find("\"isError\"") == std::string::npos) break;
        if (saved.find("PluginStateNotSilent") == std::string::npos &&
            saved.find("PluginStateNotStopped") == std::string::npos) break;
    }
    ok &= saved.find("\"result\"") != std::string::npos &&
          saved.find("\"isError\"") == std::string::npos && !read(state).empty();
    CloseHandle(parentIn);
    if (!process.wait()) { process.terminate(); ok = false; }
    ok &= process.succeeded();
    CloseHandle(parentOut);
    if (!ok) std::cerr << "safe host responses: " << first << stop << saved << '\n';
    return ok;
}

bool safeGuiRun(const std::wstring& host, const std::wstring& plugin, const std::wstring& cwd,
                bool reentrant = false, bool recoveryTest = false)
{
    const auto name = L"Local\\humming-safe-gui-ready-" + std::to_wstring(GetCurrentProcessId());
    const auto ready = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    if (!ready || GetLastError() == ERROR_ALREADY_EXISTS)
    { if (ready) CloseHandle(ready); return false; }
    const auto captureName = L"Local\\humming-safe-capture-" + std::to_wstring(GetCurrentProcessId());
    const auto begin = reentrant ? CreateEventW(nullptr, TRUE, FALSE, (captureName + L"-begin").c_str()) : nullptr;
    const bool beginCreated = !reentrant || (begin && GetLastError() != ERROR_ALREADY_EXISTS);
    const auto end = reentrant ? CreateEventW(nullptr, TRUE, FALSE, (captureName + L"-end").c_str()) : nullptr;
    const bool endCreated = !reentrant || (end && GetLastError() != ERROR_ALREADY_EXISTS);
    const auto overlap = reentrant ? CreateEventW(nullptr, TRUE, FALSE, (captureName + L"-overlap").c_str()) : nullptr;
    const bool overlapCreated = !reentrant || (overlap && GetLastError() != ERROR_ALREADY_EXISTS);
    if (!beginCreated || !endCreated || !overlapCreated)
    { if (begin) CloseHandle(begin); if (end) CloseHandle(end); if (overlap) CloseHandle(overlap); CloseHandle(ready); return false; }
    const auto recoveryName = L"Local\\humming-safe-recovery-" + std::to_wstring(GetCurrentProcessId());
    const auto recovery = recoveryTest ? CreateEventW(nullptr, TRUE, FALSE, recoveryName.c_str()) : nullptr;
    const bool recoveryCreated = !recoveryTest || (recovery && GetLastError() != ERROR_ALREADY_EXISTS);
    const auto writerName = recoveryName + L"-writer";
    const auto writer = recoveryTest ? CreateSemaphoreW(nullptr, 0, 10, writerName.c_str()) : nullptr;
    const bool writerCreated = !recoveryTest || (writer && GetLastError() != ERROR_ALREADY_EXISTS);
    if (!recoveryCreated || !writerCreated)
    { if (recovery) CloseHandle(recovery); if (writer) CloseHandle(writer); CloseHandle(ready); return false; }
    const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
    std::wstring command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" --profile \"" +
                           profile + L"\" --gui";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    Process process;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1");
    SetEnvironmentVariableW(L"HUMMING_TEST_GUI_READY_EVENT", name.c_str());
    if (reentrant) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", captureName.c_str());
    if (recoveryTest)
    {
        SetEnvironmentVariableW(L"HUMMING_TEST_GUI_RECOVERY_EVENT", recoveryName.c_str());
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_WRITER_SEMAPHORE", writerName.c_str());
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY", L"1");
    }
    const bool started = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                                        nullptr, cwd.c_str(), &startup, &process.info) != FALSE;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_GUI_READY_EVENT", nullptr);
    if (reentrant) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", nullptr);
    if (recoveryTest)
    {
        SetEnvironmentVariableW(L"HUMMING_TEST_GUI_RECOVERY_EVENT", nullptr);
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_WRITER_SEMAPHORE", nullptr);
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY", nullptr);
    }
    if (!started) { if (begin) CloseHandle(begin); if (end) CloseHandle(end); if (overlap) CloseHandle(overlap); if (recovery) CloseHandle(recovery); if (writer) CloseHandle(writer); CloseHandle(ready); return false; }
    HWND window = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !window; ++i)
    {
        window = windowFor(process.info.dwProcessId);
        if (!window) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto state = std::filesystem::path(cwd) / L"hummingbird_state.bin";
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    HWND alert = nullptr;
    for (int i = 0; i < 300 && !process.exited() && !alert; ++i)
    {
        alert = windowFor(process.info.dwProcessId, false, L"Save failed");
        if (!alert) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    bool ok = window && alert && !process.exited() && !std::filesystem::exists(state);
    if (alert) PostMessageW(alert, WM_CLOSE, 0, 0);
    for (int i = 0; i < 100 && alert && IsWindow(alert); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (window && !process.exited())
        ok &= GuiReadiness().invokeStop(window);
    ok &= WaitForSingleObject(ready, 15000) == WAIT_OBJECT_0 && !process.exited();
    if (reentrant) { ResetEvent(begin); ResetEvent(end); ResetEvent(overlap); }
    if (window && !process.exited()) PostMessageW(window, WM_CLOSE, 0, 0);
    if (recoveryTest)
    {
        ok &= WaitForSingleObject(writer, 15000) == WAIT_OBJECT_0;
        ok &= WaitForSingleObject(recovery, 15000) == WAIT_OBJECT_0 && !process.exited();
        ok &= !std::filesystem::exists(state);
        if (!process.terminate()) ok = false;
        CloseHandle(writer);
        CloseHandle(recovery);
        CloseHandle(ready);
        if (!ok) std::cerr << "safe GUI recovery status failed\n";
        return ok;
    }
    if (reentrant)
    {
        const auto began = WaitForSingleObject(begin, 15000) == WAIT_OBJECT_0;
        const auto aliveAtBegin = !process.exited();
        ok &= began && aliveAtBegin;
        if (window && !process.exited())
        {
            PostMessageW(window, WM_CLOSE, 0, 0);
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
        const auto stillCapturing = WaitForSingleObject(end, 200) == WAIT_TIMEOUT;
        const auto aliveDuringCapture = !process.exited();
        const auto finishedCapture = WaitForSingleObject(end, 15000) == WAIT_OBJECT_0;
        const auto exclusive = WaitForSingleObject(overlap, 0) == WAIT_TIMEOUT;
        ok &= stillCapturing && aliveDuringCapture && finishedCapture && exclusive;
        if (!(began && aliveAtBegin && stillCapturing && aliveDuringCapture && finishedCapture && exclusive))
            std::cerr << "capture: " << began << ' ' << aliveAtBegin << ' ' << stillCapturing << ' '
                      << aliveDuringCapture << ' ' << finishedCapture << ' ' << exclusive << '\n';
    }
    if (!process.wait()) { process.terminate(); ok = false; }
    const bool exitSuccess = process.succeeded(), stateWritten = !read(state).empty();
    ok &= exitSuccess && stateWritten;
    CloseHandle(ready);
    if (begin) CloseHandle(begin);
    if (end) CloseHandle(end);
    if (overlap) CloseHandle(overlap);
    if (!ok) std::cerr << "safe GUI stop or retry failed; exit=" << exitSuccess << " state=" << stateWritten << '\n';
    return ok;
}
}

int wmain(int argc, wchar_t** argv)
{
    const bool guiFailureOnly = argc == 5 && std::wstring(argv[4]) == L"--gui-failure";
    const bool safeHostOnly = argc == 5 && std::wstring(argv[4]) == L"--safe-host";
    const bool safeGuiOnly = argc == 5 && std::wstring(argv[4]) == L"--safe-gui";
    const bool reentrantOnly = argc == 5 && std::wstring(argv[4]) == L"--reentrant-close";
    const bool recoveryOnly = argc == 5 && std::wstring(argv[4]) == L"--safe-gui-recovery";
    const bool mcpGuiOnly = argc == 5 && std::wstring(argv[4]) == L"--mcp-gui";
    const bool responseFailuresOnly = argc == 5 && std::wstring(argv[4]) == L"--response-failures";
    const bool mcpOutputOnly = argc == 5 && std::wstring(argv[4]) == L"--mcp-output";
    const bool editorResizeOnly = argc == 5 && std::wstring(argv[4]) == L"--editor-resize";
    const bool chordPrerollOnly = argc == 5 && std::wstring(argv[4]) == L"--chord-preroll";
    if (argc != 4 && !guiFailureOnly && !safeHostOnly && !safeGuiOnly && !reentrantOnly &&
        !recoveryOnly && !responseFailuresOnly && !mcpGuiOnly && !editorResizeOnly &&
        !chordPrerollOnly && !mcpOutputOnly) return 1;
    const auto cwd = std::filesystem::current_path() / (L"synthetic-host-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    if (mcpOutputOnly)
    {
        bool ok = true;
        for (int errorMode = 0; errorMode != 3; ++errorMode)
            ok &= mcpRun(argv[3], argv[2], cwd.wstring(), false, 0, errorMode);
        std::filesystem::remove_all(cwd);
        return ok ? 0 : 1;
    }
    const auto state = cwd / L"hummingbird_state.bin";
    if (editorResizeOnly)
    {
        const bool ok = editorResizeRun(argv[1], argv[2], cwd.wstring());
        std::filesystem::remove_all(cwd);
        return ok ? 0 : 1;
    }
    if (mcpGuiOnly)
    {
        const bool ok = mcpRun(argv[3], argv[2], cwd.wstring(), false, 0, false, true, true);
        std::filesystem::remove_all(cwd);
        return ok ? 0 : 1;
    }
    if (safeHostOnly || chordPrerollOnly)
    {
        const bool ok = safeMcpRun(argv[1], argv[2], cwd.wstring(), chordPrerollOnly);
        std::filesystem::remove_all(cwd);
        return ok ? 0 : 1;
    }
    if (safeGuiOnly || reentrantOnly || recoveryOnly)
    {
        const bool ok = safeGuiRun(argv[3], argv[2], cwd.wstring(), reentrantOnly, recoveryOnly);
        std::filesystem::remove_all(cwd);
        return ok ? 0 : 1;
    }
    if (guiFailureOnly)
    {
        const bool ok = guiFailureRun(argv[1], argv[2], cwd.wstring());
        std::filesystem::remove(state);
        std::filesystem::remove(cwd / L"score_stream.db");
        std::filesystem::remove(cwd / L"score_stream.db-wal");
        std::filesystem::remove(cwd / L"score_stream.db-shm");
        std::filesystem::remove(cwd / L"hummingbird_state.bin.humming-stream.lock");
        std::filesystem::remove(cwd);
        return ok ? 0 : 1;
    }
    const auto runResponseFailures = [&] {
        bool ok = true;
        for (int failure = 1; failure <= 2; ++failure)
            for (int errorMode = 0; errorMode != 3; ++errorMode)
                ok &= mcpRun(argv[3], argv[2], cwd.wstring(), false, failure, errorMode);
        ok &= mcpRun(argv[3], argv[2], cwd.wstring(), false, 1, false, true, false, true);
        return ok;
    };
    if (responseFailuresOnly)
    {
        const bool initialized = guiRun(argv[1], argv[2], cwd.wstring());
        if (!initialized) std::cerr << "response failure fixture initialization failed\n";
        const bool ok = initialized && runResponseFailures();
        std::filesystem::remove_all(cwd);
        return ok ? 0 : 1;
    }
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
    const bool recoveryRun = guiRecoveryRun(argv[1], argv[3], argv[2], cwd.wstring());
    if (!recoveryRun) std::cerr << "GUI recovery guard failed\n";
    ok &= recoveryRun;
    const bool guiFailureOk = guiFailureRun(argv[1], argv[2], cwd.wstring());
    if (!guiFailureOk) std::cerr << "GUI render failure handling failed\n";
    ok &= guiFailureOk;
    for (unsigned scenario = 0; scenario < 5; ++scenario)
    {
        const bool raceOk = guiFailureDuringWrite(argv[3], argv[2], cwd.wstring(), scenario);
        if (!raceOk) std::cerr << "GUI failure/write race failed: " << scenario << '\n';
        ok &= raceOk;
    }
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
    ok &= mcpRun(argv[3], argv[2], cwd.wstring(), false, 0, false, true);
    ok &= mcpRun(argv[3], argv[2], cwd.wstring(), false, 0, false, true, true);
    ok &= mcpRun(argv[3], argv[2], cwd.wstring(), false, 0, false, true, false, true);
    ok &= runResponseFailures();
    const auto beforeFailure = read(state);
    const bool mcpFailureOk = mcpRun(argv[1], argv[2], cwd.wstring(), true);
    if (!mcpFailureOk) std::cerr << "MCP render failure handling failed\n";
    ok &= mcpFailureOk && read(state) == beforeFailure;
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
