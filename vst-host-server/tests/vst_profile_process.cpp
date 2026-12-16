#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace
{
bool rejected(const std::wstring& host, const std::wstring& plugin,
              const std::filesystem::path& cwd, const std::wstring& option)
{
    auto command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" " + option;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, cwd.c_str(), &startup, &process)) return false;
    bool ok = WaitForSingleObject(process.hProcess, 15000) == WAIT_OBJECT_0;
    if (!ok)
    {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    DWORD code = 0;
    ok &= GetExitCodeProcess(process.hProcess, &code) && code != 0;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    std::ifstream input(cwd / L"hummingbird_state.bin", std::ios::binary);
    const std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    return ok && contents == "untouched" && !std::filesystem::exists(cwd / L"score_stream.db");
}

bool controlledShutdown(const std::wstring& host, const std::wstring& plugin,
                        bool parentEof = false, bool renderFailure = false,
                        std::filesystem::path cwdOverride = {}, bool writeFailure = false,
                        bool rollback = false)
{
    if (renderFailure &&
        !SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", L"1")) return false;
    if (writeFailure && !SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", L"1"))
    {
        if (renderFailure) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", nullptr);
        return false;
    }
    const bool ownsDirectory = cwdOverride.empty();
    const auto cwd = ownsDirectory ? std::filesystem::current_path() /
        (L"controlled-host-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64())) : std::move(cwdOverride);
    const bool directoryReady = ownsDirectory ? std::filesystem::create_directory(cwd) :
        std::filesystem::is_directory(cwd);
    if (!directoryReady)
    {
        if (renderFailure) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", nullptr);
        if (writeFailure) SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", nullptr);
        return false;
    }
    std::string previousState;
    const auto statePath = cwd / L"hummingbird_state.bin";
    const bool hadPriorState = std::filesystem::exists(statePath);
    if (hadPriorState)
    {
        std::ifstream input(statePath, std::ios::binary);
        if (!input) return false;
        previousState.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    if (writeFailure && !hadPriorState)
    {
        SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", nullptr);
        return false;
    }

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE childInput = nullptr, parentInput = nullptr;
    HANDLE parentOutput = nullptr, childOutput = nullptr;
    PROCESS_INFORMATION process{};
    bool ok = false;
    if (CreatePipe(&childInput, &parentInput, &security, 0) &&
        CreatePipe(&parentOutput, &childOutput, &security, 0) &&
        SetHandleInformation(parentInput, HANDLE_FLAG_INHERIT, 0) &&
        SetHandleInformation(parentOutput, HANDLE_FLAG_INHERIT, 0))
    {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = childInput;
        startup.hStdOutput = childOutput;
        startup.hStdError = childOutput;
        const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
        auto command = L"\"" + host + L"\" --serve --controlled-shutdown --plugin \"" + plugin +
                       L"\" --profile \"" + profile + L"\"";
        if (CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                           nullptr, cwd.c_str(), &startup, &process))
        {
            CloseHandle(childInput);
            childInput = nullptr;
            CloseHandle(childOutput);
            childOutput = nullptr;

            std::string output;
            bool ready = false;
            const auto deadline = GetTickCount64() + 15000;
            while (GetTickCount64() < deadline && WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
            {
                DWORD available = 0;
                if (PeekNamedPipe(parentOutput, nullptr, 0, nullptr, &available, nullptr) && available > 0)
                {
                    char buffer[256]{};
                    DWORD count = 0;
                    if (ReadFile(parentOutput, buffer,
                                 std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr))
                    {
                        output.append(buffer, count);
                        if (output.find("HUMMING_HOST_READY") != std::string::npos &&
                            (!renderFailure || output.find("plugin processing failed") != std::string::npos))
                        {
                            ready = true;
                            break;
                        }
                    }
                }
                Sleep(25);
            }
            DWORD written = 0;
            bool sent = ready;
            if (sent && parentEof)
            {
                CloseHandle(parentInput);
                parentInput = nullptr;
            }
            else if (sent)
            {
                const auto command = rollback ? "rollback\n" : "stop\n";
                const auto commandSize = static_cast<DWORD>(std::strlen(command));
                sent = WriteFile(parentInput, command, commandSize, &written, nullptr) &&
                       written == commandSize;
            }
            const bool exited = sent && WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0;
            if (!exited)
            {
                TerminateProcess(process.hProcess, 1);
                WaitForSingleObject(process.hProcess, 5000);
            }
            DWORD code = 0;
            const bool hasCode = GetExitCodeProcess(process.hProcess, &code) != FALSE;
            DWORD available = 0;
            if (PeekNamedPipe(parentOutput, nullptr, 0, nullptr, &available, nullptr) && available > 0)
            {
                char buffer[1024]{};
                DWORD count = 0;
                if (ReadFile(parentOutput, buffer,
                             std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr))
                    output.append(buffer, count);
            }
            const auto expectedOutput = renderFailure ? "plugin processing failed" :
                (writeFailure ? "PluginStateError" : "");
            const bool acknowledged =
                output.find(rollback ? "HUMMING_HOST_ROLLED_BACK" : "HUMMING_HOST_STOPPED") !=
                std::string::npos;
            const bool stateExists = std::filesystem::exists(statePath);
            if (rollback)
            {
                std::string currentState;
                if (stateExists)
                {
                    std::ifstream input(statePath, std::ios::binary);
                    currentState.assign(std::istreambuf_iterator<char>(input),
                                        std::istreambuf_iterator<char>());
                }
                ok = ready && sent && exited && hasCode && code == 0 && acknowledged &&
                     hadPriorState && stateExists && currentState == previousState;
            }
            else if (renderFailure || writeFailure)
            {
                std::string currentState;
                if (hadPriorState)
                {
                    std::ifstream input(statePath, std::ios::binary);
                    currentState.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
                }
                const bool statePreserved = hadPriorState
                    ? stateExists && currentState == previousState : !stateExists;
                ok = ready && sent && exited && hasCode && code != 0 &&
                     (!*expectedOutput || output.find(expectedOutput) != std::string::npos) &&
                     !acknowledged && statePreserved;
            }
            else
                ok = ready && sent && exited && hasCode && code == 0 && acknowledged && stateExists;
            if (!ok)
                std::cerr << "controlled shutdown failed: parentEof=" << parentEof
                          << " renderFailure=" << renderFailure << " writeFailure=" << writeFailure
                          << " ready=" << ready << " sent=" << sent << " exited=" << exited
                          << " hasCode=" << hasCode << " code=" << code
                          << " acknowledged=" << acknowledged << " stateExists=" << stateExists
                          << " cwd=" << cwd.string() << " output=" << output << '\n';
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }

    if (childInput) CloseHandle(childInput);
    if (parentInput) CloseHandle(parentInput);
    if (parentOutput) CloseHandle(parentOutput);
    if (childOutput) CloseHandle(childOutput);
    if (ownsDirectory) std::filesystem::remove_all(cwd);
    if (renderFailure) SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", nullptr);
    if (writeFailure) SetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", nullptr);
    return ok;
}

bool controlledStartupRollback(const std::wstring& host, const std::wstring& plugin)
{
    const auto cwd = std::filesystem::current_path() /
        (L"controlled-rollback-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    if (!std::filesystem::create_directory(cwd)) return false;
    const bool seeded = controlledShutdown(host, plugin, false, false, cwd);
    const bool preserved = seeded && controlledShutdown(host, plugin, false, false, cwd, false, true);
    std::filesystem::remove_all(cwd);
    return preserved;
}

bool controlledShutdownPreservesStateOnWriteFailure(const std::wstring& host,
                                                     const std::wstring& plugin,
                                                     const std::wstring& testHost)
{
    const auto cwd = std::filesystem::current_path() /
        (L"controlled-save-failure-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    if (!std::filesystem::create_directory(cwd)) return false;
    const auto prefix = L"Local\\humming-controlled-save-failure-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const auto started = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-started").c_str());
    const auto release = CreateEventW(nullptr, TRUE, TRUE, (prefix + L"-release").c_str());
    if (!started || !release)
    {
        if (started) CloseHandle(started);
        if (release) CloseHandle(release);
        std::filesystem::remove_all(cwd);
        return false;
    }
    SetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix.c_str());
    const bool seeded = controlledShutdown(host, plugin, false, false, cwd);
    const bool preserved = seeded && controlledShutdown(testHost, plugin, false, false, cwd, true);
    SetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", nullptr);
    CloseHandle(started);
    CloseHandle(release);
    std::filesystem::remove_all(cwd);
    return preserved;
}

bool controlledShutdownPreservesStateOnStopFailure(const std::wstring& host,
                                                    const std::wstring& plugin)
{
    const auto cwd = std::filesystem::current_path() /
        (L"controlled-stop-failure-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    if (!std::filesystem::create_directory(cwd)) return false;
    const bool seeded = controlledShutdown(host, plugin, false, false, cwd);
    const bool preserved = seeded && controlledShutdown(host, plugin, false, true, cwd);
    std::filesystem::remove_all(cwd);
    return preserved;
}

bool controlledShutdownAfterParentEof(const std::wstring& host, const std::wstring& plugin,
                                      const std::filesystem::path& directoryOverride = {})
{
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
                        std::to_wstring(GetTickCount64());
    const auto prefix = L"Local\\humming-parent-eof-" + suffix;
    const auto readyName = prefix + L"-ready";
    const auto beginName = prefix + L"-begin";
    const auto releaseName = prefix + L"-release";
    const auto endName = prefix + L"-end";
    HANDLE readyEvent = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());
    HANDLE beginEvent = CreateEventW(nullptr, TRUE, FALSE, beginName.c_str());
    HANDLE releaseEvent = CreateEventW(nullptr, TRUE, TRUE, releaseName.c_str());
    HANDLE endEvent = CreateEventW(nullptr, TRUE, FALSE, endName.c_str());
    if (!readyEvent || !beginEvent || !releaseEvent || !endEvent)
    {
        if (readyEvent) CloseHandle(readyEvent);
        if (beginEvent) CloseHandle(beginEvent);
        if (releaseEvent) CloseHandle(releaseEvent);
        if (endEvent) CloseHandle(endEvent);
        return false;
    }

    const auto cwd = directoryOverride.empty()
        ? std::filesystem::current_path() / (L"parent-eof-host-" + suffix)
        : directoryOverride;
    const bool ownsDirectory = std::filesystem::create_directory(cwd);
    bool ok = ownsDirectory &&
              SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1") &&
              SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", readyName.c_str()) &&
              SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", prefix.c_str());
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE childInput = nullptr, parentInput = nullptr;
    HANDLE parentOutput = nullptr, childOutput = nullptr;
    PROCESS_INFORMATION process{};
    bool processCreated = false;
    DWORD processCreateError = ERROR_SUCCESS;
    bool pipesCreated = false;
    bool ready = false;
    bool captureStarted = false;
    bool hostStayedAliveDuringCapture = false;
    bool exited = false;
    bool processStopped = true;
    bool hostReady = false;
    bool readySignaled = false;
    bool hostExitedBeforeCleanup = false;
    DWORD exitCodeBeforeCleanup = STILL_ACTIVE;
    DWORD code = 1;
    std::string output;
    if (ok)
    {
        pipesCreated = CreatePipe(&childInput, &parentInput, &security, 0) &&
                       CreatePipe(&parentOutput, &childOutput, &security, 0) &&
                       SetHandleInformation(parentInput, HANDLE_FLAG_INHERIT, 0) &&
                       SetHandleInformation(parentOutput, HANDLE_FLAG_INHERIT, 0);
        ok = pipesCreated;
    }
    if (ok)
    {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = childInput;
        startup.hStdOutput = childOutput;
        startup.hStdError = childOutput;
        const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
        auto command = L"\"" + host + L"\" --serve --controlled-shutdown --plugin \"" + plugin +
                       L"\" --profile \"" + profile + L"\"";
        processCreated = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, cwd.c_str(), &startup, &process) != FALSE;
        if (!processCreated) processCreateError = GetLastError();
        processStopped = !processCreated;
        ok = processCreated;
    }
    if (processCreated)
    {
        CloseHandle(childInput);
        childInput = nullptr;
        CloseHandle(childOutput);
        childOutput = nullptr;

        const auto deadline = GetTickCount64() + 15000;
        while (GetTickCount64() < deadline &&
               WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
        {
            DWORD available = 0;
            if (PeekNamedPipe(parentOutput, nullptr, 0, nullptr, &available, nullptr) && available > 0)
            {
                char buffer[256]{};
                DWORD count = 0;
                if (ReadFile(parentOutput, buffer,
                             std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr))
                {
                    output.append(buffer, count);
                    hostReady = output.find("HUMMING_HOST_READY") != std::string::npos;
                }
            }
            readySignaled = hostReady && WaitForSingleObject(readyEvent, 0) == WAIT_OBJECT_0;
            if (readySignaled) break;
            Sleep(25);
        }

        DWORD outputAvailable = 0;
        while (PeekNamedPipe(parentOutput, nullptr, 0, nullptr, &outputAvailable, nullptr) && outputAvailable > 0)
        {
            char buffer[256]{};
            DWORD count = 0;
            if (!ReadFile(parentOutput, buffer,
                          std::min<DWORD>(outputAvailable, static_cast<DWORD>(sizeof(buffer))), &count, nullptr) ||
                count == 0) break;
            output.append(buffer, count);
            hostReady = output.find("HUMMING_HOST_READY") != std::string::npos;
        }
        readySignaled = hostReady && WaitForSingleObject(readyEvent, 0) == WAIT_OBJECT_0;
        ready = hostReady && readySignaled;
        if (ready)
        {
            ready = ResetEvent(beginEvent) && ResetEvent(endEvent) && ResetEvent(releaseEvent);
            if (ready)
            {
                CloseHandle(parentInput);
                parentInput = nullptr;
            }
        }
        hostExitedBeforeCleanup = WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0;
        if (hostExitedBeforeCleanup) GetExitCodeProcess(process.hProcess, &exitCodeBeforeCleanup);
        captureStarted = ready &&
            WaitForSingleObject(beginEvent, 15000) == WAIT_OBJECT_0;
        hostStayedAliveDuringCapture = captureStarted &&
            WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT;
        if (captureStarted) SetEvent(releaseEvent);
        exited = hostStayedAliveDuringCapture &&
            WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0;
        processStopped = exited;
        if (!exited)
        {
            if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
            {
                TerminateProcess(process.hProcess, 1);
                processStopped = WaitForSingleObject(process.hProcess, 5000) == WAIT_OBJECT_0;
            }
            else processStopped = true;
        }
        DWORD remaining = 0;
        while (PeekNamedPipe(parentOutput, nullptr, 0, nullptr, &remaining, nullptr) && remaining > 0)
        {
            char buffer[256]{};
            DWORD count = 0;
            if (!ReadFile(parentOutput, buffer,
                          std::min<DWORD>(remaining, static_cast<DWORD>(sizeof(buffer))), &count, nullptr) ||
                count == 0) break;
            output.append(buffer, count);
        }
        const bool hasCode = GetExitCodeProcess(process.hProcess, &code) != FALSE;
        ok = ready && captureStarted && hostStayedAliveDuringCapture && exited && hasCode && code == 0 &&
             WaitForSingleObject(endEvent, 0) == WAIT_OBJECT_0 &&
             output.find("HUMMING_HOST_STOPPED") != std::string::npos &&
             std::filesystem::exists(cwd / L"hummingbird_state.bin");
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }

    if (childInput) CloseHandle(childInput);
    if (parentInput) CloseHandle(parentInput);
    if (parentOutput) CloseHandle(parentOutput);
    if (childOutput) CloseHandle(childOutput);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", nullptr);
    if (ownsDirectory && (!processCreated || processStopped)) std::filesystem::remove_all(cwd);
    CloseHandle(readyEvent);
    CloseHandle(beginEvent);
    CloseHandle(releaseEvent);
    CloseHandle(endEvent);
    if (!ok && (directoryOverride.empty() || ownsDirectory))
        std::cerr << "parent EOF shutdown failed: ownsDirectory=" << ownsDirectory
                  << " pipesCreated=" << pipesCreated << " processCreated=" << processCreated
                  << " processCreateError=" << processCreateError
                  << " hostReady=" << hostReady
                  << " readySignaled=" << readySignaled
                  << " ready=" << ready
                  << " captureStarted=" << captureStarted
                  << " hostStayedAliveDuringCapture=" << hostStayedAliveDuringCapture
                  << " exited=" << exited << " code=" << code
                  << " hostExitedBeforeCleanup=" << hostExitedBeforeCleanup
                  << " exitCodeBeforeCleanup=" << exitCodeBeforeCleanup
                  << " output=" << output << '\n';
    return ok;
}

bool parentEofCollisionPreservesDirectory(const std::wstring& host, const std::wstring& plugin)
{
    const auto cwd = std::filesystem::current_path() /
        (L"parent-eof-collision-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    const bool ownsDirectory = std::filesystem::create_directory(cwd);
    if (!ownsDirectory) return false;

    const auto sentinel = cwd / L"keep.txt";
    { std::ofstream out(sentinel, std::ios::binary); out << "unowned fixture"; }
    const bool rejectedCollision = !controlledShutdownAfterParentEof(host, plugin, cwd);
    std::string contents;
    {
        std::ifstream input(sentinel, std::ios::binary);
        contents.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    const bool preserved = rejectedCollision && contents == "unowned fixture";
    std::filesystem::remove_all(cwd);
    return preserved;
}

bool forcedTerminationDuringTeardownHasNoAcknowledgement(const std::wstring& host,
                                                         const std::wstring& plugin)
{
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
                        std::to_wstring(GetTickCount64());
    const auto prefix = L"Local\\humming-teardown-" + suffix;
    const auto enteredName = prefix + L"-entered";
    const auto releaseName = prefix + L"-release";
    const auto saveReadyName = prefix + L"-save-ready";
    const auto entered = CreateEventW(nullptr, TRUE, FALSE, enteredName.c_str());
    const auto release = CreateEventW(nullptr, TRUE, FALSE, releaseName.c_str());
    const auto saveReady = CreateEventW(nullptr, TRUE, FALSE, saveReadyName.c_str());
    const auto cwd = std::filesystem::current_path() / (L"forced-teardown-" + suffix);
    const bool ownsDirectory = std::filesystem::create_directory(cwd);
    if (!entered || !release || !saveReady || !ownsDirectory)
    {
        if (entered) CloseHandle(entered);
        if (release) CloseHandle(release);
        if (saveReady) CloseHandle(saveReady);
        if (ownsDirectory) std::filesystem::remove_all(cwd);
        return false;
    }

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE childInput = nullptr, parentInput = nullptr;
    HANDLE parentOutput = nullptr, childOutput = nullptr;
    PROCESS_INFORMATION process{};
    bool processCreated = false;
    bool processStopped = false;
    bool ok = false;
    std::string output;
    const bool environmentSet =
        SetEnvironmentVariableW(L"HUMMING_TEST_TEARDOWN_PREFIX", prefix.c_str()) != FALSE &&
        SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", L"1") != FALSE &&
        SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", saveReadyName.c_str()) != FALSE;
    if (environmentSet &&
        CreatePipe(&childInput, &parentInput, &security, 0) &&
        CreatePipe(&parentOutput, &childOutput, &security, 0) &&
        SetHandleInformation(parentInput, HANDLE_FLAG_INHERIT, 0) &&
        SetHandleInformation(parentOutput, HANDLE_FLAG_INHERIT, 0))
    {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = childInput;
        startup.hStdOutput = childOutput;
        startup.hStdError = childOutput;
        const auto profile = std::filesystem::path(HUMMINGBIRD_PROFILE_PATH).wstring();
        auto command = L"\"" + host + L"\" --serve --controlled-shutdown --plugin \"" + plugin +
                       L"\" --profile \"" + profile + L"\"";
        processCreated = CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, cwd.c_str(), &startup, &process) != FALSE;
    }
    SetEnvironmentVariableW(L"HUMMING_TEST_TEARDOWN_PREFIX", nullptr);
    SetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", nullptr);
    SetEnvironmentVariableW(L"HUMMING_TEST_MCP_STOP_READY_EVENT", nullptr);

    bool ready = false;
    bool sent = false;
    bool teardownEntered = false;
    bool terminatedWithZero = false;
    bool saveCompleted = false;
    DWORD exitCode = 1;
    if (processCreated)
    {
        CloseHandle(childInput);
        childInput = nullptr;
        CloseHandle(childOutput);
        childOutput = nullptr;
        const auto readAvailable = [&] {
            DWORD available = 0;
            while (PeekNamedPipe(parentOutput, nullptr, 0, nullptr, &available, nullptr) && available > 0)
            {
                char buffer[512]{};
                DWORD count = 0;
                if (!ReadFile(parentOutput, buffer,
                              std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr) ||
                    count == 0) break;
                output.append(buffer, count);
            }
        };
        const auto readyDeadline = GetTickCount64() + 15000;
        while (GetTickCount64() < readyDeadline &&
               WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
        {
            readAvailable();
            ready = output.find("HUMMING_HOST_READY") != std::string::npos;
            if (ready) break;
            Sleep(25);
        }
        const bool saveReadySignaled =
            ready && WaitForSingleObject(saveReady, 15000) == WAIT_OBJECT_0;
        DWORD written = 0;
        sent = saveReadySignaled && WriteFile(parentInput, "stop\n", 5, &written, nullptr) && written == 5;
        teardownEntered = sent && WaitForSingleObject(entered, 15000) == WAIT_OBJECT_0;
        const auto stateFile = cwd / L"hummingbird_state.bin";
        saveCompleted = teardownEntered && std::filesystem::exists(stateFile) &&
                        std::filesystem::file_size(stateFile) > 0;
        readAvailable();
        if (teardownEntered)
            terminatedWithZero = TerminateProcess(process.hProcess, 0) != FALSE;
        else if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
            TerminateProcess(process.hProcess, 1);
        processStopped = WaitForSingleObject(process.hProcess, 5000) == WAIT_OBJECT_0;
        readAvailable();
        if (processStopped)
        {
            const bool hasExitCode = GetExitCodeProcess(process.hProcess, &exitCode) != FALSE;
            ok = ready && sent && teardownEntered && saveCompleted && terminatedWithZero && hasExitCode &&
                 exitCode == 0 && output.find("HUMMING_HOST_STOPPED") == std::string::npos;
        }
        if (!ok)
            std::cerr << "forced teardown termination check failed: ready=" << ready
                      << " sent=" << sent << " teardownEntered=" << teardownEntered
                      << " saveCompleted=" << saveCompleted
                      << " terminatedWithZero=" << terminatedWithZero << " processStopped=" << processStopped
                      << " exitCode=" << exitCode << " output=" << output << '\n';
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }

    if (childInput) CloseHandle(childInput);
    if (parentInput) CloseHandle(parentInput);
    if (parentOutput) CloseHandle(parentOutput);
    if (childOutput) CloseHandle(childOutput);
    if (ownsDirectory && processStopped) std::filesystem::remove_all(cwd);
    CloseHandle(entered);
    CloseHandle(release);
    CloseHandle(saveReady);
    return ok;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 4) return 1;
    const auto cwd = std::filesystem::current_path() /
        (L"profile-host-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    { std::ofstream out(cwd / L"hummingbird_state.bin", std::ios::binary); out << "untouched"; }
    { std::ofstream out(cwd / L"bad.yaml", std::ios::binary); out << "invalid: ["; }
    const bool ok = rejected(argv[1], argv[2], cwd, L"") &&
                    rejected(argv[1], argv[2], cwd, L"--profile missing.yaml") &&
                    rejected(argv[1], argv[2], cwd, L"--profile bad.yaml") &&
                    rejected(argv[1], argv[2], cwd, L"--profile \"\"") &&
                    rejected(argv[1], argv[2], cwd, L"--controlled-shutdown") &&
                    rejected(argv[1], argv[2], cwd, L"--mcp --controlled-shutdown") &&
                    rejected(argv[1], argv[2], cwd, L"--serve --gui --controlled-shutdown") &&
                    controlledShutdown(argv[1], argv[2]) &&
                    controlledShutdown(argv[1], argv[2], true) &&
                    controlledShutdown(argv[1], argv[2], false, true) &&
                    controlledStartupRollback(argv[1], argv[2]) &&
                    controlledShutdownPreservesStateOnWriteFailure(argv[1], argv[2], argv[3]) &&
                    controlledShutdownPreservesStateOnStopFailure(argv[1], argv[2]) &&
                    controlledShutdownAfterParentEof(argv[3], argv[2]) &&
                    parentEofCollisionPreservesDirectory(argv[3], argv[2]) &&
                    forcedTerminationDuringTeardownHasNoAcknowledgement(argv[3], argv[2]);
    std::filesystem::remove(cwd / L"hummingbird_state.bin");
    std::filesystem::remove(cwd / L"bad.yaml");
    std::filesystem::remove(cwd);
    if (!ok) std::cerr << "profile validation or controlled shutdown safety test failed\n";
    return ok ? 0 : 1;
}
