#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
bool makeState(const wchar_t* path, const std::filesystem::path& output)
{
    juce::AudioPluginFormatManager formats;
    formats.addFormat(new juce::VST3PluginFormat());
    juce::OwnedArray<juce::PluginDescription> types;
    formats.getFormat(0)->findAllTypesForFile(types, juce::String(path));
    if (types.size() != 1) return false;
    struct Creation
    {
        std::unique_ptr<juce::AudioPluginInstance> plugin;
        std::atomic<bool> created{false};
    };
    const auto creation = std::make_shared<Creation>();
    formats.createPluginInstanceAsync(*types[0], 48000, 512,
        [creation](std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String&) {
            creation->plugin = std::move(instance);
            creation->created = true;
        });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!creation->created && std::chrono::steady_clock::now() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    if (!creation->created || !creation->plugin) return false;
    juce::MemoryBlock state;
    creation->plugin->getStateInformation(state);
    std::ofstream out(output, std::ios::binary);
    out.write(static_cast<const char*>(state.getData()), static_cast<std::streamsize>(state.getSize()));
    return state.getSize() > 0 && static_cast<bool>(out);
}

BOOL CALLBACK findWindow(HWND window, LPARAM data)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    auto* result = reinterpret_cast<std::pair<DWORD, bool>*>(data);
    if (pid == result->first && IsWindowVisible(window)) result->second = true;
    return TRUE;
}

bool apiReady(HANDLE process)
{
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
    bool connected = false;
    for (int i = 0; i < 600 && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; ++i)
    {
        const auto client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (client == INVALID_SOCKET) break;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(8765);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        connected = connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
        closesocket(client);
        if (connected) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    WSACleanup();
    return connected;
}

bool run(const std::wstring& host, const std::filesystem::path& cwd, bool gui, bool recovery)
{
    const auto name = L"Local\\humming-default-restore-" + std::to_wstring(GetCurrentProcessId());
    HANDLE restored = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    if (!restored || GetLastError() == ERROR_ALREADY_EXISTS) return false;
    const auto readyName = L"Local\\humming-default-ready-" + std::to_wstring(GetCurrentProcessId());
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());
    if (!ready || GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(restored); return false; }
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_RESTORED_EVENT", name.c_str());
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1");
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", readyName.c_str());
    auto command = L"\"" + host + L"\"" + (gui ? L" --gui" : L"");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const bool started = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                                        nullptr, cwd.c_str(), &startup, &process) != FALSE;
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_RESTORED_EVENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", nullptr);
    if (!started) { CloseHandle(ready); CloseHandle(restored); return false; }

    bool ok = true;
    if (recovery)
    {
        ok = WaitForSingleObject(process.hProcess, 15000) == WAIT_OBJECT_0;
        DWORD code = 0;
        ok &= GetExitCodeProcess(process.hProcess, &code) && code != 0;
        ok &= WaitForSingleObject(restored, 0) == WAIT_TIMEOUT;
    }
    else
    {
        const bool restoredOk = WaitForSingleObject(restored, 60000) == WAIT_OBJECT_0;
        ok = restoredOk;
        const auto eventName = L"Local\\humming-synthetic-render-" + std::to_wstring(process.dwProcessId);
        HANDLE rendered = nullptr;
        for (int i = 0; i < 600 && !rendered && WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT; ++i)
        {
            rendered = OpenEventW(SYNCHRONIZE, FALSE, eventName.c_str());
            if (!rendered) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const bool renderedOk = rendered && WaitForSingleObject(rendered, 60000) == WAIT_OBJECT_0;
        ok &= renderedOk;
        if (rendered) CloseHandle(rendered);
        const bool apiOk = gui || apiReady(process.hProcess);
        ok &= apiOk;
        const bool readyOk = WaitForSingleObject(ready, 60000) == WAIT_OBJECT_0;
        ok &= readyOk;
        std::pair<DWORD, bool> window{process.dwProcessId, false};
        for (int i = 0; i < 100; ++i)
        {
            EnumWindows(findWindow, reinterpret_cast<LPARAM>(&window));
            if (window.second || !gui) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const bool windowOk = window.second == gui;
        const bool running = WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT;
        ok &= windowOk && running;
        PostThreadMessageW(process.dwThreadId, WM_QUIT, 0, 0);
        const bool exited = WaitForSingleObject(process.hProcess, 60000) == WAIT_OBJECT_0;
        ok &= exited;
        DWORD code = 1;
        const bool exitOk = GetExitCodeProcess(process.hProcess, &code) && code == 0;
        ok &= exitOk;
        if (!ok) std::cerr << "startup " << (gui ? "gui" : "headless")
                           << ": restore=" << restoredOk << " render=" << renderedOk
                           << " api=" << apiOk << " ready=" << readyOk << " window=" << windowOk
                           << " running=" << running << " exited=" << exited
                           << " exit=" << code << '\n';
    }
    if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
    {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        ok = false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(ready);
    CloseHandle(restored);
    return ok;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 4) return 1;
    juce::ScopedJuceInitialiser_GUI juce;
    const auto cwd = std::filesystem::current_path() /
        (L"default-startup-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    const auto profileDir = cwd / L"vst-host-server" / L"instruments";
    std::filesystem::create_directories(profileDir);
    std::filesystem::copy_file(argv[2], profileDir / L"hummingbird.yaml");
    const auto state = cwd / L"hummingbird_state.bin";
    if (!makeState(argv[3], state)) return 1;
    const bool headless = run(argv[1], cwd, false, false);
    const bool gui = run(argv[1], cwd, true, false);
    std::ifstream originalFile(state, std::ios::binary);
    const std::vector<char> original{std::istreambuf_iterator<char>(originalFile), std::istreambuf_iterator<char>()};
    originalFile.close();
    const auto recovery = cwd / L"hummingbird_state.bin.humming-stream.recovery";
    std::filesystem::create_directory(recovery);
    { std::ofstream marker(recovery / L"intent"); marker << "unresolved"; }
    const bool blocked = run(argv[1], cwd, false, true);
    std::ifstream savedFile(state, std::ios::binary);
    const std::vector<char> saved{std::istreambuf_iterator<char>(savedFile), std::istreambuf_iterator<char>()};
    savedFile.close();
    std::string intent;
    { std::ifstream in(recovery / L"intent"); in >> intent; }
    std::filesystem::remove(recovery / L"intent");
    std::filesystem::remove(recovery);
    auto truncated = original;
    if (!truncated.empty()) truncated.pop_back();
    { std::ofstream out(state, std::ios::binary | std::ios::trunc);
      out.write(truncated.data(), static_cast<std::streamsize>(truncated.size())); }
    const bool truncatedBlocked = run(argv[1], cwd, false, true);
    std::ifstream truncatedFile(state, std::ios::binary);
    const std::vector<char> truncatedAfter{std::istreambuf_iterator<char>(truncatedFile), std::istreambuf_iterator<char>()};
    truncatedFile.close();
    { std::ofstream out(state, std::ios::binary | std::ios::trunc); out << "invalid-vst3-state"; }
    const bool invalidBlocked = run(argv[1], cwd, false, true);
    std::ifstream invalidFile(state, std::ios::binary);
    const std::string invalid{std::istreambuf_iterator<char>(invalidFile), std::istreambuf_iterator<char>()};
    invalidFile.close();
    const auto xml = juce::AudioProcessor::getXmlFromBinary(original.data(), static_cast<int>(original.size()));
    auto* component = xml ? xml->getChildByName("IComponent") : nullptr;
    juce::MemoryBlock malformedEncoding;
    if (component)
    {
        component->deleteAllChildElements();
        component->addTextElement("2.?");
        juce::AudioProcessor::copyXmlToBinary(*xml, malformedEncoding);
    }
    { std::ofstream out(state, std::ios::binary | std::ios::trunc);
      out.write(static_cast<const char*>(malformedEncoding.getData()),
                static_cast<std::streamsize>(malformedEncoding.getSize())); }
    const bool encodingBlocked = component && run(argv[1], cwd, false, true);
    std::ifstream encodingFile(state, std::ios::binary);
    const std::vector<char> encodingAfter{std::istreambuf_iterator<char>(encodingFile), std::istreambuf_iterator<char>()};
    encodingFile.close();
    const auto* encodingBytes = static_cast<const char*>(malformedEncoding.getData());
    const bool encodingPreserved = encodingBytes && encodingAfter ==
        std::vector<char>(encodingBytes, encodingBytes + malformedEncoding.getSize());
    const bool ok = headless && gui && blocked && saved == original && intent == "unresolved" &&
                    truncatedBlocked && truncatedAfter == truncated &&
                    invalidBlocked && invalid == "invalid-vst3-state" && encodingBlocked && encodingPreserved;
    std::filesystem::remove(state);
    std::filesystem::remove(cwd / L"hummingbird_state.bin.humming-stream.lock");
    std::filesystem::remove(cwd / L"score_stream.db");
    std::filesystem::remove(cwd / L"score_stream.db-wal");
    std::filesystem::remove(cwd / L"score_stream.db-shm");
    std::filesystem::remove(profileDir / L"hummingbird.yaml");
    std::filesystem::remove(profileDir);
    std::filesystem::remove(cwd / L"vst-host-server");
    std::filesystem::remove(cwd);
    if (!ok) std::cerr << "default startup: headless=" << headless << " gui=" << gui
                       << " recovery=" << blocked << " state-preserved=" << (saved == original)
                       << " truncated-rejected=" << truncatedBlocked << " truncated-preserved="
                       << (truncatedAfter == truncated) << " invalid-rejected=" << invalidBlocked << " invalid-preserved="
                       << (invalid == "invalid-vst3-state") << " encoding-rejected=" << encodingBlocked
                       << " encoding-preserved=" << encodingPreserved << '\n';
    return ok ? 0 : 1;
}
