#include "recovery_intent.h"

#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <fstream>
#include <iostream>
#include <new>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
std::vector<unsigned char> read(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool valid(const humming::RecoveryIntent& intent)
{
    const auto bytes = read(intent.intent);
    if (bytes.size() < 21 || bytes[0] != 'H' || bytes[1] != 'S' ||
        bytes[2] != 'I' || bytes[3] != '1' ||
        bytes[20] != static_cast<unsigned char>(intent.hadTarget)) return false;
    for (std::size_t i = 0; i < intent.id.size(); ++i)
        if (bytes[4 + i] != intent.id[i]) return false;
    std::size_t offset = 21;
    const auto checkPath = [&](const std::filesystem::path& path) {
        if (offset + 4 > bytes.size()) return false;
        std::uint32_t count = 0;
        for (unsigned shift = 0; shift < 32; shift += 8)
            count |= static_cast<std::uint32_t>(bytes[offset++]) << shift;
        if (count > (bytes.size() - offset) / 2) return false;
        std::wstring text;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            const auto code = static_cast<unsigned>(bytes[offset]) |
                              (static_cast<unsigned>(bytes[offset + 1]) << 8);
            text.push_back(static_cast<wchar_t>(code));
            offset += 2;
        }
        return text == path.native();
    };
    return checkPath(intent.target) && checkPath(intent.newState) &&
           checkPath(intent.hadTarget ? intent.backup : std::filesystem::path{}) &&
           checkPath(intent.restore) && checkPath(intent.resolution) && offset == bytes.size();
}

bool validResolution(const humming::RecoveryIntent& intent, unsigned char outcome)
{
    const auto bytes = read(intent.resolution);
    if (bytes.size() < 25 || bytes[0] != 'H' || bytes[1] != 'S' ||
        bytes[2] != 'R' || bytes[3] != '1' || bytes[20] != outcome) return false;
    for (std::size_t i = 0; i < intent.id.size(); ++i)
        if (bytes[4 + i] != intent.id[i]) return false;
    std::uint32_t count = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
        count |= static_cast<std::uint32_t>(bytes[21 + shift / 8]) << shift;
    const auto& path = intent.target.native();
    if (count != path.size() || bytes.size() != 25 + path.size() * 2) return false;
    for (std::size_t i = 0; i < path.size(); ++i)
        if ((static_cast<unsigned>(bytes[25 + i * 2]) |
             (static_cast<unsigned>(bytes[26 + i * 2]) << 8)) != static_cast<unsigned>(path[i])) return false;
    return true;
}

bool interruptChild(const std::filesystem::path& target, unsigned stage, bool cleanup = false,
                    bool restored = false, bool resolution = false, bool initial = false)
{
    const auto eventName = L"Local\\humming-recovery-crash-" +
                           std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(stage);
    const auto event = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());
    if (!event || GetLastError() == ERROR_ALREADY_EXISTS)
    { if (event) CloseHandle(event); return false; }
    wchar_t executable[32768]{};
    const auto length = GetModuleFileNameW(nullptr, executable, 32768);
    if (!length || length == 32768) { CloseHandle(event); return false; }
    const auto* mode = initial ? L"\" --initial-interrupt \"" :
                       resolution ? L"\" --resolution-interrupt \"" :
                       restored ? L"\" --restore-cleanup-interrupt \"" :
                       cleanup ? L"\" --cleanup-interrupt \"" : L"\" --interrupt \"";
    std::wstring command = L"\"" + std::wstring(executable) + mode +
                           target.native() + L"\" \"" + eventName + L"\" " + std::to_wstring(stage);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &startup, &process))
    { CloseHandle(event); return false; }
    const bool ready = WaitForSingleObject(event, 15000) == WAIT_OBJECT_0;
    const bool terminated = TerminateProcess(process.hProcess, 42) != FALSE;
    const bool stopped = WaitForSingleObject(process.hProcess, 15000) == WAIT_OBJECT_0;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(event);
    return ready && terminated && stopped;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc == 5 && (std::wstring(argv[1]) == L"--interrupt" ||
                      std::wstring(argv[1]) == L"--cleanup-interrupt" ||
                      std::wstring(argv[1]) == L"--restore-cleanup-interrupt" ||
                      std::wstring(argv[1]) == L"--resolution-interrupt" ||
                      std::wstring(argv[1]) == L"--initial-interrupt"))
    {
        const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[3]);
        if (!event) return 2;
        const auto pause = [event] {
            if (!SetEvent(event)) ExitProcess(3);
            Sleep(INFINITE);
        };
        if (std::wstring(argv[1]) == L"--interrupt")
        {
            const bool atDirectory = std::wstring(argv[4]) == L"0";
            humming::createRecoveryIntentForTest(argv[2], [&](const auto&) {
                if (atDirectory) pause();
            }, [&] {
                if (!atDirectory) pause();
            });
        }
        else
        {
            const std::vector<unsigned char> state{'n', 'e', 'w', 0, 's', 't', 'a', 't', 'e'};
            const auto intent = humming::createRecoveryIntent(argv[2]);
            const auto staged = humming::createRecoveryCandidate(intent, state);
            const auto step = static_cast<unsigned>(std::wcstoul(argv[4], nullptr, 10));
            if (std::wstring(argv[1]) == L"--initial-interrupt")
            {
                if (!staged.success || staged.intent.hadTarget) ExitProcess(4);
                if (step == 0) pause();
                const auto initialPlaced = humming::placeRecoveryCandidateForTest(
                    staged, state, humming::RecoveryPlacementFault::none, {}, [&] {
                        if (step == 1) pause();
                    });
                if (!initialPlaced.success) ExitProcess(4);
                if (step == 2) pause();
                ExitProcess(4);
            }
            const bool restored = std::wstring(argv[1]) == L"--restore-cleanup-interrupt";
            const auto placed = restored
                ? humming::placeRecoveryCandidateForTest(staged, state,
                    humming::RecoveryPlacementFault::targetMovedToBackup)
                : humming::placeRecoveryCandidate(staged, state);
            if (restored && (placed.error != ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 ||
                             read(intent.intent.backup) !=
                                 std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'})))
                ExitProcess(4);
            const bool resolution = std::wstring(argv[1]) == L"--resolution-interrupt";
            const auto recorded = resolution
                ? humming::recordRecoveryResolutionForTest(placed, state, [&](const auto&) {
                    if (step == 0) pause();
                }, humming::RecoveryIntentFault::none, [&] {
                    if (step == 1) pause();
                })
                : humming::recordRecoveryResolution(placed, state);
            if (!recorded.resolutionRecorded || (restored ? !recorded.oldStateVerified : !recorded.success))
                ExitProcess(4);
            if (resolution && step == 2) pause();
            humming::cleanupRecoveryResolutionForTest(recorded, state, [&](unsigned current) {
                if (current == step) pause();
            });
        }
        CloseHandle(event);
        return 3;
    }
    const auto root = std::filesystem::temp_directory_path() /
                      (L"humming-recovery-intent-" + std::to_wstring(GetCurrentProcessId()));
    if (!CreateDirectoryW(root.c_str(), nullptr)) return 2;
    const auto invalid = humming::createRecoveryIntent(root / L"child" / L".." / L"invalid.bin");
    bool ok = !invalid.success && invalid.error == ERROR_BAD_PATHNAME &&
              !std::filesystem::exists(root / L"invalid.bin");
    auto nulPath = (root / L"embedded-null.bin").native();
    nulPath.push_back(L'\0');
    nulPath += L"suffix";
    const auto nulResult = humming::createRecoveryIntent(std::filesystem::path(nulPath));
    ok &= !nulResult.success && nulResult.error == ERROR_BAD_PATHNAME &&
          !std::filesystem::exists(root / L"embedded-null.bin");
    const auto nulStatus = humming::inspectRecoveryPath(std::filesystem::path(nulPath));
    const auto missingStatus = humming::inspectRecoveryPath(root / L"missing.bin");
    const auto presentStatus = humming::inspectRecoveryPath(root);
    ok &= nulStatus.presence == humming::RecoveryPathPresence::unknown &&
          nulStatus.error == ERROR_BAD_PATHNAME &&
          missingStatus.presence == humming::RecoveryPathPresence::missing && missingStatus.error == 0 &&
          presentStatus.presence == humming::RecoveryPathPresence::present && presentStatus.error == 0;
    const auto first = root / L"first.bin";
    const auto created = humming::createRecoveryIntent(first);
    ok &= created.success && !created.intent.hadTarget &&
          !std::filesystem::exists(first) && valid(created.intent);
    const auto original = read(created.intent.intent);
    const auto duplicate = humming::createRecoveryIntent(first);
    ok &= !duplicate.success && duplicate.stage == "create-directory" &&
          read(created.intent.intent) == original && !std::filesystem::exists(first);
    const std::vector<unsigned char> newState{'n', 'e', 'w', 0, 's', 't', 'a', 't', 'e'};
    const auto rejected = humming::createRecoveryCandidate(duplicate, newState);
    ok &= !rejected.success && rejected.stage == "intent-not-ready" &&
          !std::filesystem::exists(created.intent.newState);
    const auto candidate = humming::createRecoveryCandidate(created, newState);
    ok &= candidate.success && candidate.stage == "new-state-ready" &&
          read(candidate.intent.newState) == newState && !std::filesystem::exists(first);
    const auto paths = humming::inspectRecoveryPaths(candidate.intent);
    ok &= paths[0].path == first && paths[0].presence == humming::RecoveryPathPresence::missing &&
          paths[1].path == candidate.intent.newState && paths[1].presence == humming::RecoveryPathPresence::present &&
          paths[2].presence == humming::RecoveryPathPresence::missing &&
          paths[3].path == candidate.intent.intent && paths[3].presence == humming::RecoveryPathPresence::present &&
          paths[4].presence == humming::RecoveryPathPresence::missing &&
          paths[5].presence == humming::RecoveryPathPresence::missing &&
          paths[6].path == candidate.intent.directory &&
          paths[6].presence == humming::RecoveryPathPresence::present;
    const auto collision = humming::createRecoveryCandidate(created, {1, 2, 3});
    ok &= !collision.success && collision.stage == "write-new-state" &&
          collision.error == ERROR_FILE_EXISTS && read(candidate.intent.newState) == newState &&
          read(created.intent.intent) == original;
    const auto mismatch = humming::placeRecoveryCandidate(candidate, {1, 2, 3});
    ok &= !mismatch.success && mismatch.stage == "verify-new-state" &&
          !std::filesystem::exists(first) && read(candidate.intent.newState) == newState;
    { std::ofstream out(first, std::ios::binary); out << "foreign"; }
    const auto occupied = humming::placeRecoveryCandidate(candidate, newState);
    ok &= !occupied.success && occupied.stage == "check-initial-target" &&
          read(first) == std::vector<unsigned char>({'f','o','r','e','i','g','n'}) &&
          read(candidate.intent.newState) == newState;
    ok &= std::filesystem::remove(first);
    const auto placed = humming::placeRecoveryCandidate(candidate, newState);
    ok &= placed.success && placed.stage == "placement-verified" &&
          read(first) == newState && !std::filesystem::exists(candidate.intent.newState) &&
          read(created.intent.intent) == original;
    { std::ofstream out(placed.intent.intent, std::ios::binary | std::ios::trunc); out << "foreign"; }
    const auto changedIntent = humming::recordRecoveryResolution(placed, newState);
    ok &= !changedIntent.success && !changedIntent.resolutionRecorded &&
          changedIntent.recoveryError == ERROR_INVALID_DATA &&
          !std::filesystem::exists(placed.intent.resolution) && read(first) == newState;
    { std::ofstream out(placed.intent.intent, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(original.data()), original.size()); }
    { std::ofstream out(first, std::ios::binary | std::ios::trunc); out << "foreign"; }
    const auto changedTarget = humming::recordRecoveryResolution(placed, newState);
    ok &= !changedTarget.success && !changedTarget.resolutionRecorded &&
          changedTarget.recoveryError == ERROR_INVALID_DATA &&
          !std::filesystem::exists(placed.intent.resolution);
    { std::ofstream out(first, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(newState.data()), newState.size()); }
    { std::ofstream out(placed.intent.newState, std::ios::binary);
      out.write(reinterpret_cast<const char*>(newState.data()), newState.size()); }
    const auto unexpectedCandidate = humming::recordRecoveryResolution(placed, newState);
    ok &= !unexpectedCandidate.success && !unexpectedCandidate.resolutionRecorded &&
          unexpectedCandidate.recoveryError == ERROR_FILE_EXISTS;
    ok &= std::filesystem::remove(placed.intent.newState);
    { std::ofstream out(placed.intent.restore, std::ios::binary); }
    const auto unexpectedRestore = humming::recordRecoveryResolution(placed, newState);
    ok &= !unexpectedRestore.success && !unexpectedRestore.resolutionRecorded &&
          unexpectedRestore.recoveryError == ERROR_FILE_EXISTS;
    ok &= std::filesystem::remove(placed.intent.restore);
    const auto unknown = placed.intent.directory / L"unknown";
    { std::ofstream out(unknown, std::ios::binary); out << "foreign"; }
    const auto rejectedResolution = humming::recordRecoveryResolution(placed, newState);
    ok &= !rejectedResolution.success && !rejectedResolution.resolutionRecorded &&
          rejectedResolution.recoveryError == ERROR_INVALID_DATA &&
          !std::filesystem::exists(placed.intent.resolution) && read(first) == newState;
    ok &= std::filesystem::remove(unknown);
    const auto resolution = humming::recordRecoveryResolution(placed, newState);
    ok &= resolution.success && resolution.resolutionRecorded && validResolution(placed.intent, 1);
    const auto resolutionBytes = read(placed.intent.resolution);
    const auto repeatedResolution = humming::recordRecoveryResolution(placed, newState);
    ok &= !repeatedResolution.success && !repeatedResolution.resolutionRecorded &&
          read(placed.intent.resolution) == resolutionBytes;
    { std::ofstream out(unknown, std::ios::binary); out << "foreign"; }
    const auto rejectedCleanup = humming::cleanupRecoveryResolution(resolution, newState);
    ok &= !rejectedCleanup.success && !rejectedCleanup.cleanupComplete &&
          read(placed.intent.resolution) == resolutionBytes &&
          read(placed.intent.intent) == original && read(first) == newState;
    ok &= std::filesystem::remove(unknown);
    const auto cleaned = humming::cleanupRecoveryResolution(resolution, newState);
    ok &= cleaned.success && cleaned.cleanupComplete && !std::filesystem::exists(placed.intent.directory) &&
          read(first) == newState;
    ok &= std::filesystem::remove(first);

    for (unsigned step = 0; step < 3; ++step)
    {
        const auto target = root / (L"resolution-interrupted-" + std::to_wstring(step) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const bool interruptedResolution = interruptChild(target, step, false, false, true);
        const auto retry = humming::createRecoveryIntent(target);
        const auto& paths = retry.intent;
        ok &= interruptedResolution && !retry.success && retry.stage == "create-directory" &&
              read(target) == newState && read(paths.backup) ==
                  std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'}) &&
              std::filesystem::exists(paths.intent) &&
              std::filesystem::exists(paths.resolution) == (step != 0);
        if (step == 1) ok &= read(paths.resolution).empty();
        if (step == 2) ok &= !read(paths.resolution).empty();
        if (step != 0) ok &= std::filesystem::remove(paths.resolution);
        ok &= std::filesystem::remove(paths.intent) && std::filesystem::remove(paths.backup) &&
              std::filesystem::remove(paths.directory) && std::filesystem::remove(target);
    }

    for (unsigned scenario = 0; scenario < 4; ++scenario)
    {
        const auto target = root / (L"resolution-fault-" + std::to_wstring(scenario) + L".bin");
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto placed = humming::placeRecoveryCandidate(staged, newState);
        const auto originalIntent = read(intent.intent.intent);
        const auto fault = scenario == 1 ? humming::RecoveryIntentFault::partialWrite :
                           scenario == 2 ? humming::RecoveryIntentFault::flush :
                           scenario == 3 ? humming::RecoveryIntentFault::readMismatch :
                                           humming::RecoveryIntentFault::none;
        const auto failed = humming::recordRecoveryResolutionForTest(placed, newState,
            [scenario](const auto& paths) {
                if (scenario == 0) { std::ofstream out(paths.resolution, std::ios::binary); out << "foreign"; }
            }, fault);
        const auto record = read(intent.intent.resolution);
        const auto retry = humming::createRecoveryIntent(target);
        ok &= !failed.success && !failed.resolutionRecorded && failed.stage == "write-resolution" &&
              failed.recoveryFailureStage == "write-resolution" &&
              failed.recoveryError == (scenario == 0 ? ERROR_FILE_EXISTS :
                                       scenario == 3 ? ERROR_INVALID_DATA : ERROR_WRITE_FAULT) &&
              (scenario == 0 ? record == std::vector<unsigned char>({'f','o','r','e','i','g','n'}) :
               scenario == 1 ? record.size() == 7 : record.size() > 7) &&
              read(target) == newState && read(intent.intent.intent) == originalIntent &&
              !retry.success && retry.stage == "create-directory" && read(intent.intent.resolution) == record;
        ok &= std::filesystem::remove(intent.intent.resolution) &&
              std::filesystem::remove(intent.intent.intent) &&
              std::filesystem::remove(intent.intent.directory) && std::filesystem::remove(target);
    }

    const auto interrupted = root / L"interrupted.bin";
    const auto failed = humming::createRecoveryIntentForTest(interrupted, [](const auto& intent) {
        std::ofstream out(intent.intent, std::ios::binary);
        out << "foreign";
    });
    ok &= !failed.success && failed.stage == "write-intent" &&
          failed.error == ERROR_FILE_EXISTS && !std::filesystem::exists(interrupted) &&
          read(failed.intent.intent) == std::vector<unsigned char>({'f','o','r','e','i','g','n'});
    ok &= std::filesystem::remove(failed.intent.intent) && std::filesystem::remove(failed.intent.directory);

    const auto crash = root / L"crash.bin";
    bool interruptedBeforeIntent = false;
    try
    {
        humming::createRecoveryIntentForTest(crash, [](const auto&) {
            throw std::runtime_error("simulated interruption");
        });
    }
    catch (const std::runtime_error&) { interruptedBeforeIntent = true; }
    auto recovery = crash;
    recovery += L".humming-stream.recovery";
    const auto blocked = humming::createRecoveryIntent(crash);
    ok &= interruptedBeforeIntent && std::filesystem::is_directory(recovery) &&
          !std::filesystem::exists(crash) && !blocked.success && blocked.stage == "create-directory";
    ok &= std::filesystem::remove(recovery);

    const auto allocation = root / L"allocation.bin";
    bool allocationFailed = false;
    try
    {
        humming::createRecoveryIntentForTest(allocation, {}, [] { throw std::bad_alloc(); });
    }
    catch (const std::bad_alloc&) { allocationFailed = true; }
    auto allocationDirectory = allocation;
    allocationDirectory += L".humming-stream.recovery";
    const auto allocationIntent = allocationDirectory / L"intent";
    const auto open = CreateFileW(allocationIntent.c_str(), GENERIC_READ, 0, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ok &= allocationFailed && open != INVALID_HANDLE_VALUE && !std::filesystem::exists(allocation);
    if (open != INVALID_HANDLE_VALUE) CloseHandle(open);
    ok &= std::filesystem::remove(allocationIntent) && std::filesystem::remove(allocationDirectory);

    const humming::RecoveryIntentFault faults[] = {
        humming::RecoveryIntentFault::partialWrite,
        humming::RecoveryIntentFault::flush,
        humming::RecoveryIntentFault::readMismatch
    };
    for (unsigned i = 0; i < 3; ++i)
    {
        const auto target = root / (L"fault-" + std::to_wstring(i) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto failure = humming::createRecoveryIntentForTest(target, {}, {}, faults[i]);
        const auto recorded = read(failure.intent.intent);
        const auto retry = humming::createRecoveryIntent(target);
        ok &= !failure.success && failure.stage == "write-intent" &&
              failure.error == (faults[i] == humming::RecoveryIntentFault::readMismatch
                                ? ERROR_INVALID_DATA : ERROR_WRITE_FAULT) &&
              (i == 0 ? recorded.size() == 7 : recorded.size() > 7) &&
              read(target) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'}) &&
              !retry.success && retry.stage == "create-directory" &&
              read(failure.intent.intent) == recorded;
        ok &= std::filesystem::remove(failure.intent.intent) &&
              std::filesystem::remove(failure.intent.directory) && std::filesystem::remove(target);
    }

    for (unsigned stage = 0; stage < 2; ++stage)
    {
        const auto target = root / (L"terminated-" + std::to_wstring(stage) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const bool interrupted = interruptChild(target, stage);
        auto directory = target;
        directory += L".humming-stream.recovery";
        const auto intent = directory / L"intent";
        const auto retry = humming::createRecoveryIntent(target);
        const auto reopened = stage == 1
            ? CreateFileW(intent.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
            : INVALID_HANDLE_VALUE;
        ok &= interrupted && std::filesystem::is_directory(directory) &&
              (stage == 0 ? !std::filesystem::exists(intent)
                          : reopened != INVALID_HANDLE_VALUE) &&
              !retry.success && retry.stage == "create-directory" &&
              read(target) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
        if (reopened != INVALID_HANDLE_VALUE)
        {
            LARGE_INTEGER size{};
            ok &= GetFileSizeEx(reopened, &size) && size.QuadPart == 0;
            CloseHandle(reopened);
        }
        if (std::filesystem::exists(intent)) ok &= std::filesystem::remove(intent);
        ok &= std::filesystem::remove(directory) && std::filesystem::remove(target);
    }
    for (unsigned testCase = 0; testCase < 6; ++testCase)
    {
        const auto stage = testCase % 3;
        const bool restored = testCase >= 3;
        const auto target = root / (L"cleanup-interrupted-" + std::to_wstring(testCase) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const bool interrupted = interruptChild(target, stage, true, restored);
        auto directory = target;
        directory += L".humming-stream.recovery";
        const auto intent = directory / L"intent";
        const auto resolution = directory / L"resolution";
        const auto retry = humming::createRecoveryIntent(target);
        ok &= interrupted && std::filesystem::is_directory(directory) &&
              std::filesystem::exists(intent) == (stage == 0) &&
              std::filesystem::exists(resolution) == (stage < 2) &&
              !retry.success && retry.stage == "create-directory" &&
              read(target) == (restored ? std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'})
                                        : newState);
        if (stage == 2)
        {
            const auto paths = humming::inspectRecoveryPaths(retry.intent);
            ok &= paths[0].presence == humming::RecoveryPathPresence::present &&
                  paths[6].path == directory && paths[6].presence == humming::RecoveryPathPresence::present;
            for (std::size_t index = 1; index < 6; ++index)
                ok &= paths[index].presence == humming::RecoveryPathPresence::missing;
        }
        if (std::filesystem::exists(intent)) ok &= std::filesystem::remove(intent);
        if (std::filesystem::exists(resolution)) ok &= std::filesystem::remove(resolution);
        ok &= std::filesystem::remove(directory) && std::filesystem::remove(target);
    }

    for (unsigned step = 0; step < 3; ++step)
    {
        const auto target = root / (L"initial-interrupted-" + std::to_wstring(step) + L".bin");
        const bool interruptedInitial = interruptChild(target, step, false, false, false, true);
        const auto retry = humming::createRecoveryIntent(target);
        const auto& paths = retry.intent;
        ok &= interruptedInitial && !retry.success && retry.stage == "create-directory" &&
              std::filesystem::is_directory(paths.directory) && std::filesystem::exists(paths.intent) &&
              std::filesystem::exists(target) == (step != 0) &&
              std::filesystem::exists(paths.newState) == (step == 0) &&
              !std::filesystem::exists(paths.backup) && !std::filesystem::exists(paths.resolution) &&
              read(step == 0 ? paths.newState : target) == newState;
        if (step == 0) ok &= std::filesystem::remove(paths.newState);
        else ok &= std::filesystem::remove(target);
        ok &= std::filesystem::remove(paths.intent) && std::filesystem::remove(paths.directory);
    }

    for (unsigned scenario = 0; scenario < 3; ++scenario)
    {
        const auto target = root / (L"initial-placement-failure-" + std::to_wstring(scenario) + L".bin");
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto placed = humming::placeRecoveryCandidateForTest(staged, newState,
            humming::RecoveryPlacementFault::initialMoveFailure, [&](const auto& paths) {
                if (scenario == 1) { std::ofstream out(paths.target, std::ios::binary); out << "foreign"; }
            });
        ok &= !placed.success && placed.error == ERROR_ACCESS_DENIED &&
              placed.failureStage == "place-initial-target" &&
              read(intent.intent.newState) == newState;
        if (scenario == 1)
        {
            ok &= !placed.initialAbsenceVerified && placed.recoveryError == ERROR_FILE_EXISTS &&
                  placed.recoveryFailureStage == "verify-initial-absence";
        }
        else
        {
            ok &= placed.initialAbsenceVerified && placed.recoveryError == ERROR_SUCCESS;
            if (scenario == 2) { std::ofstream out(target, std::ios::binary); out << "foreign"; }
            const auto recorded = humming::recordRecoveryResolution(placed, newState);
            if (scenario == 0)
            {
                ok &= !recorded.success && recorded.resolutionRecorded &&
                      recorded.error == ERROR_ACCESS_DENIED && validResolution(intent.intent, 3);
                const auto cleaned = humming::cleanupRecoveryResolution(recorded, newState);
                ok &= !cleaned.success && cleaned.cleanupComplete && cleaned.error == ERROR_ACCESS_DENIED &&
                      !std::filesystem::exists(target) && !std::filesystem::exists(intent.intent.directory);
            }
            else
                ok &= !recorded.resolutionRecorded && recorded.recoveryError == ERROR_FILE_EXISTS &&
                      !std::filesystem::exists(intent.intent.resolution);
        }
        if (scenario != 0)
        {
            ok &= read(target) == std::vector<unsigned char>({'f','o','r','e','i','g','n'}) &&
                  std::filesystem::remove(target) && std::filesystem::remove(intent.intent.newState) &&
                  std::filesystem::remove(intent.intent.intent) && std::filesystem::remove(intent.intent.directory);
        }
    }

    {
        const auto target = root / L"initial-move-sharing-failure.bin";
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto lock = CreateFileW(intent.intent.newState.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const auto placed = humming::placeRecoveryCandidate(staged, newState);
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        ok &= lock != INVALID_HANDLE_VALUE && !placed.success && placed.initialAbsenceVerified &&
              placed.failureStage == "place-initial-target" && placed.error == ERROR_SHARING_VIOLATION &&
              read(intent.intent.newState) == newState && !std::filesystem::exists(target);
        const auto recorded = humming::recordRecoveryResolution(placed, newState);
        ok &= recorded.resolutionRecorded && validResolution(intent.intent, 3);
        const auto cleaned = humming::cleanupRecoveryResolution(recorded, newState);
        ok &= !cleaned.success && cleaned.cleanupComplete && cleaned.error == ERROR_SHARING_VIOLATION &&
              !std::filesystem::exists(target) && !std::filesystem::exists(intent.intent.directory);
    }
    {
        const auto target = root / L"initial-target-appears-before-cleanup.bin";
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto placed = humming::placeRecoveryCandidateForTest(
            staged, newState, humming::RecoveryPlacementFault::initialMoveFailure);
        const auto recorded = humming::recordRecoveryResolution(placed, newState);
        { std::ofstream out(target, std::ios::binary); out << "foreign"; }
        const auto cleaned = humming::cleanupRecoveryResolution(recorded, newState);
        ok &= placed.initialAbsenceVerified && recorded.resolutionRecorded &&
              !cleaned.cleanupComplete && cleaned.cleanupError == ERROR_FILE_EXISTS &&
              cleaned.cleanupFailureStage == "verify-cleanup" && cleaned.error == ERROR_ACCESS_DENIED &&
              read(target) == std::vector<unsigned char>({'f','o','r','e','i','g','n'}) &&
              read(intent.intent.newState) == newState && validResolution(intent.intent, 3) &&
              std::filesystem::exists(intent.intent.intent);
        ok &= std::filesystem::remove(target) && std::filesystem::remove(intent.intent.newState) &&
              std::filesystem::remove(intent.intent.resolution) && std::filesystem::remove(intent.intent.intent) &&
              std::filesystem::remove(intent.intent.directory);
    }
    {
        const auto target = root / L"replace-sharing-failure.bin";
        const std::vector<unsigned char> oldState{'o','l','d','-','s','t','a','t','e'};
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto lock = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const auto placed = humming::placeRecoveryCandidate(staged, newState);
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        ok &= lock != INVALID_HANDLE_VALUE && !placed.success && placed.oldStateVerified &&
              placed.failureStage == "replace-target" && placed.error == ERROR_SHARING_VIOLATION &&
              read(target) == oldState && read(intent.intent.newState) == newState;
        const auto recorded = humming::recordRecoveryResolution(placed, newState);
        ok &= recorded.resolutionRecorded && validResolution(intent.intent, 2);
        const auto cleaned = humming::cleanupRecoveryResolution(recorded, newState);
        ok &= !cleaned.success && cleaned.cleanupComplete && cleaned.error == ERROR_SHARING_VIOLATION &&
              read(target) == oldState && !std::filesystem::exists(intent.intent.directory);
        ok &= std::filesystem::remove(target);
    }

    for (unsigned scenario = 0; scenario < 4; ++scenario)
    {
        const auto target = root / (L"transaction-" + std::to_wstring(scenario) + L".bin");
        if (scenario == 1) { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto result = humming::writeRecoveryTransactionForTest(target, newState, [&](const auto& paths) {
            if (scenario == 2) { std::ofstream out(paths.newState, std::ios::binary | std::ios::trunc); out << "foreign"; }
            if (scenario == 3) throw std::runtime_error("synthetic transaction interruption");
        });
        if (scenario < 2)
        {
            ok &= result.outcome == humming::RecoveryWriteOutcome::saved && result.detail.cleanupComplete &&
                  result.paths[6].presence == humming::RecoveryPathPresence::missing && read(target) == newState;
            ok &= std::filesystem::remove(target);
        }
        else
        {
            ok &= result.outcome == humming::RecoveryWriteOutcome::recoveryRequired &&
                  result.paths[0].presence == humming::RecoveryPathPresence::missing &&
                  result.paths[6].presence == humming::RecoveryPathPresence::present &&
                  (scenario == 2 ? result.detail.failureStage == "verify-new-state" &&
                                   !result.detail.exceptionOccurred
                                 : result.detail.stage == "exception" && result.detail.exceptionOccurred &&
                                   result.detail.exceptionPhase == humming::RecoveryTransactionPhase::candidate) &&
                  read(result.paths[1].path) == (scenario == 2
                      ? std::vector<unsigned char>({'f','o','r','e','i','g','n'}) : newState);
            const auto retry = humming::createRecoveryIntent(target);
            ok &= !retry.success && retry.stage == "create-directory" &&
                  std::filesystem::remove(result.paths[1].path) &&
                  std::filesystem::remove(result.paths[3].path) &&
                  std::filesystem::remove(result.paths[6].path);
        }
    }
    {
        const auto target = root / L"transaction-sharing-failure.bin";
        const std::vector<unsigned char> oldState{'o','l','d','-','s','t','a','t','e'};
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        HANDLE lock = INVALID_HANDLE_VALUE;
        const auto result = humming::writeRecoveryTransactionForTest(target, newState, [&](const auto&) {
            lock = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        });
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        ok &= lock != INVALID_HANDLE_VALUE && result.outcome == humming::RecoveryWriteOutcome::failed &&
              result.detail.error == ERROR_SHARING_VIOLATION && result.detail.oldStateVerified &&
              result.detail.cleanupComplete && read(target) == oldState &&
              result.paths[6].presence == humming::RecoveryPathPresence::missing;
        ok &= std::filesystem::remove(target);
    }
    {
        const auto target = root / L"transaction-empty-state.bin";
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto result = humming::writeRecoveryTransaction(target, {});
        ok &= result.outcome == humming::RecoveryWriteOutcome::saved && result.detail.cleanupComplete &&
              std::filesystem::is_regular_file(target) && std::filesystem::file_size(target) == 0 &&
              result.paths[6].presence == humming::RecoveryPathPresence::missing;
        ok &= std::filesystem::remove(target);
    }
    {
        const auto target = root / L"transaction-unresolved.bin";
        auto directory = target;
        directory += L".humming-stream.recovery";
        ok &= CreateDirectoryW(directory.c_str(), nullptr) != FALSE;
        const auto result = humming::writeRecoveryTransaction(target, newState);
        ok &= result.outcome == humming::RecoveryWriteOutcome::recoveryRequired &&
              result.paths[6].presence == humming::RecoveryPathPresence::present &&
              result.detail.failureStage == "create-directory" && !std::filesystem::exists(target);
        ok &= std::filesystem::remove(directory);
    }
    {
        const auto target = root / L"transaction-exception-after-failure.bin";
        const std::vector<unsigned char> oldState{'o','l','d','-','s','t','a','t','e'};
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        HANDLE lock = INVALID_HANDLE_VALUE;
        const auto result = humming::writeRecoveryTransactionForTest(target, newState, [&](const auto&) {
            lock = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        }, [](const auto&) { throw std::runtime_error("after placement failure"); });
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        ok &= lock != INVALID_HANDLE_VALUE && result.outcome == humming::RecoveryWriteOutcome::recoveryRequired &&
              result.detail.failureStage == "replace-target" && result.detail.error == ERROR_SHARING_VIOLATION &&
              result.detail.exceptionOccurred &&
              result.detail.exceptionPhase == humming::RecoveryTransactionPhase::placement &&
              result.detail.recoveryError == ERROR_SUCCESS &&
              result.detail.oldStateVerified && read(target) == oldState &&
              read(result.paths[1].path) == newState &&
              result.paths[6].presence == humming::RecoveryPathPresence::present;
        ok &= std::filesystem::remove(result.paths[1].path) &&
              std::filesystem::remove(result.paths[3].path) &&
              std::filesystem::remove(result.paths[6].path) && std::filesystem::remove(target);
    }
    {
        const auto target = root / L"transaction-\u65e5-exception-after-directory.bin";
        const std::vector<unsigned char> oldState{'o','l','d','-','s','t','a','t','e'};
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto result = humming::writeRecoveryTransactionForTest(target, newState, {}, {},
            [](const auto&) { throw std::runtime_error("after directory creation"); });
        ok &= result.outcome == humming::RecoveryWriteOutcome::recoveryRequired &&
              result.detail.stage == "exception" && result.detail.exceptionOccurred &&
              result.detail.exceptionPhase == humming::RecoveryTransactionPhase::intent &&
              result.paths[0].path == target && result.paths[0].presence == humming::RecoveryPathPresence::present &&
              result.paths[6].presence == humming::RecoveryPathPresence::present &&
              result.paths[3].presence == humming::RecoveryPathPresence::missing && read(target) == oldState;
        const auto description = humming::describeRecoveryWriteResult(result);
        ok &= description.find(target.native() + L" (present)") != std::wstring::npos &&
              description.find(result.paths[3].path.native() + L" (missing)") != std::wstring::npos &&
              description.find(result.paths[6].path.native() + L" (present)") != std::wstring::npos &&
              description.find(L"exception during intent") != std::wstring::npos;
        const auto retry = humming::createRecoveryIntent(target);
        ok &= !retry.success && retry.stage == "create-directory" &&
              std::filesystem::remove(result.paths[6].path) && std::filesystem::remove(target);
    }
    for (unsigned testCase = 0; testCase < 6; ++testCase)
    {
        const auto scenario = testCase % 3;
        const bool hadTarget = testCase >= 3;
        const auto target = root / (L"transaction-candidate-fault-" + std::to_wstring(testCase) + L".bin");
        const std::vector<unsigned char> oldState{'o','l','d','-','s','t','a','t','e'};
        if (hadTarget) { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto fault = scenario == 0 ? humming::RecoveryIntentFault::partialWrite :
                           scenario == 1 ? humming::RecoveryIntentFault::flush :
                                           humming::RecoveryIntentFault::readMismatch;
        const auto result = humming::writeRecoveryTransactionForTest(target, newState, {}, {}, {}, fault);
        const auto candidate = read(result.paths[1].path);
        ok &= result.outcome == humming::RecoveryWriteOutcome::recoveryRequired &&
              result.detail.failureStage == "write-new-state" &&
              result.detail.error == (scenario == 2 ? ERROR_INVALID_DATA : ERROR_WRITE_FAULT) &&
              (hadTarget ? read(target) == oldState : !std::filesystem::exists(target)) &&
              (scenario == 0 ? candidate.size() == 7 : candidate == newState) &&
              result.paths[3].presence == humming::RecoveryPathPresence::present &&
              result.paths[6].presence == humming::RecoveryPathPresence::present &&
              result.paths[2].presence == humming::RecoveryPathPresence::missing &&
              result.paths[5].presence == humming::RecoveryPathPresence::missing;
        if (testCase == 0)
        {
            auto diagnostic = result;
            diagnostic.paths[2].presence = humming::RecoveryPathPresence::unknown;
            diagnostic.paths[2].error = ERROR_ACCESS_DENIED;
            diagnostic.detail.recoveryFailureStage = "restore";
            diagnostic.detail.recoveryError = ERROR_ACCESS_DENIED;
            diagnostic.detail.cleanupFailureStage = "cleanup";
            diagnostic.detail.cleanupError = ERROR_SHARING_VIOLATION;
            const auto description = humming::describeRecoveryWriteResult(diagnostic);
            ok &= description.find(L"write or placement failure: write-new-state; Windows error 29") != std::wstring::npos &&
                  description.find(diagnostic.paths[2].path.native() + L" (unknown, Windows error 5)") != std::wstring::npos &&
                  description.find(L"recovery failure: restore; Windows error 5") != std::wstring::npos &&
                  description.find(L"cleanup failure: cleanup; Windows error 32") != std::wstring::npos;
        }
        const auto retry = humming::createRecoveryIntent(target);
        ok &= !retry.success && retry.stage == "create-directory" &&
              std::filesystem::remove(result.paths[1].path) &&
              std::filesystem::remove(result.paths[3].path) &&
              std::filesystem::remove(result.paths[6].path);
        if (hadTarget) ok &= std::filesystem::remove(target);
    }

    const auto existing = root / L"existing.bin";
    { std::ofstream out(existing, std::ios::binary); out << "old-state"; }
    humming::RecoveryIntentResult a, b;
    std::atomic<bool> createdDirectory{false}, release{false};
    std::thread one([&] {
        a = humming::createRecoveryIntentForTest(existing, [&](const auto&) {
            createdDirectory = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!createdDirectory && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    b = humming::createRecoveryIntent(existing);
    release = true;
    one.join();
    const auto& winner = a.success ? a : b;
    const auto& loser = a.success ? b : a;
    ok &= createdDirectory && a.success && !b.success && winner.intent.hadTarget && valid(winner.intent) &&
          !loser.success && loser.stage == "create-directory" &&
          read(existing) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
    const auto existingCandidate = humming::createRecoveryCandidate(winner, newState);
    { std::ofstream out(winner.intent.backup, std::ios::binary); out << "foreign"; }
    const auto backupCollision = humming::placeRecoveryCandidate(existingCandidate, newState);
    ok &= !backupCollision.success && backupCollision.stage == "check-backup" &&
          read(winner.intent.backup) == std::vector<unsigned char>({'f','o','r','e','i','g','n'}) &&
          read(existing) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
    ok &= std::filesystem::remove(winner.intent.backup);
    const auto replacement = humming::placeRecoveryCandidate(existingCandidate, newState);
    ok &= replacement.success && replacement.stage == "placement-verified" &&
          read(existing) == newState &&
          read(winner.intent.backup) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'}) &&
          valid(winner.intent);
    const auto replacementResolution = humming::recordRecoveryResolution(replacement, newState);
    ok &= replacementResolution.success && replacementResolution.resolutionRecorded &&
          validResolution(winner.intent, 1);
    const auto replacementCleanup = humming::cleanupRecoveryResolution(replacementResolution, newState);
    ok &= replacementCleanup.success && replacementCleanup.cleanupComplete &&
          !std::filesystem::exists(winner.intent.directory) && read(existing) == newState;
    ok &= std::filesystem::remove(existing);
    {
        const auto target = root / L"cleanup-blocked.bin";
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto placed = humming::placeRecoveryCandidate(staged, newState);
        const auto recorded = humming::recordRecoveryResolution(placed, newState);
        const auto backup = CreateFileW(intent.intent.backup.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const auto failedCleanup = humming::cleanupRecoveryResolution(recorded, newState);
        ok &= backup != INVALID_HANDLE_VALUE && !failedCleanup.success && !failedCleanup.cleanupComplete &&
              failedCleanup.stage == "cleanup-candidates" &&
              failedCleanup.recoveryError == ERROR_SHARING_VIOLATION &&
              valid(intent.intent) && validResolution(intent.intent, 1) &&
              read(target) == newState;
        humming::RecoveryWriteResult diagnostic;
        diagnostic.detail = failedCleanup;
        diagnostic.paths = humming::inspectRecoveryPaths(intent.intent);
        const auto description = humming::describeRecoveryWriteResult(diagnostic);
        ok &= description.find(L"recovery failure: none\n") != std::wstring::npos &&
              description.find(L"cleanup failure: cleanup-candidates; Windows error 32") != std::wstring::npos;
        if (backup != INVALID_HANDLE_VALUE) CloseHandle(backup);
        ok &= std::filesystem::remove(intent.intent.backup) &&
              std::filesystem::remove(intent.intent.intent) &&
              std::filesystem::remove(intent.intent.resolution) &&
              std::filesystem::remove(intent.intent.directory) && std::filesystem::remove(target);
    }
    for (unsigned scenario = 0; scenario < 3; ++scenario)
    {
        const auto target = root / (L"cleanup-late-failure-" + std::to_wstring(scenario) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto placed = humming::placeRecoveryCandidate(staged, newState);
        const auto recorded = humming::recordRecoveryResolution(placed, newState);
        const auto lockedPath = scenario == 0 ? intent.intent.intent : intent.intent.resolution;
        const auto lock = scenario < 2
            ? CreateFileW(lockedPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
            : INVALID_HANDLE_VALUE;
        const auto unknown = intent.intent.directory / L"late-unknown";
        const auto failed = humming::cleanupRecoveryResolutionForTest(recorded, newState, [&](unsigned step) {
            if (scenario == 2 && step == 2) { std::ofstream out(unknown, std::ios::binary); out << "foreign"; }
        });
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        ok &= !failed.success && !failed.cleanupComplete &&
              failed.stage == (scenario == 0 ? "cleanup-intent" :
                               scenario == 1 ? "cleanup-resolution" : "cleanup-directory") &&
              failed.cleanupFailureStage == failed.stage && failed.cleanupError == failed.recoveryError &&
              failed.recoveryError == (scenario == 2 ? ERROR_DIR_NOT_EMPTY : ERROR_SHARING_VIOLATION) &&
              (scenario == 2 || lock != INVALID_HANDLE_VALUE) &&
              read(target) == newState && std::filesystem::is_directory(intent.intent.directory) &&
              std::filesystem::exists(intent.intent.intent) == (scenario == 0) &&
              std::filesystem::exists(intent.intent.resolution) == (scenario < 2);
        if (scenario == 2) ok &= read(unknown) == std::vector<unsigned char>({'f','o','r','e','i','g','n'});
        const auto retry = humming::createRecoveryIntent(target);
        ok &= !retry.success && retry.stage == "create-directory";
        if (std::filesystem::exists(unknown)) ok &= std::filesystem::remove(unknown);
        if (std::filesystem::exists(intent.intent.intent)) ok &= std::filesystem::remove(intent.intent.intent);
        if (std::filesystem::exists(intent.intent.resolution)) ok &= std::filesystem::remove(intent.intent.resolution);
        ok &= std::filesystem::remove(intent.intent.directory) && std::filesystem::remove(target);
    }
    for (unsigned scenario = 0; scenario < 3; ++scenario)
    {
        const auto target = root / (L"replace-failure-" + std::to_wstring(scenario) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        const auto intentBytes = read(intent.intent.intent);
        if (scenario == 2) { std::ofstream out(intent.intent.restore, std::ios::binary); out << "foreign"; }
        const auto result = humming::placeRecoveryCandidateForTest(staged, newState,
            scenario == 0 ? humming::RecoveryPlacementFault::targetRetained
                          : humming::RecoveryPlacementFault::targetMovedToBackup);
        ok &= !result.success && result.failureStage == "replace-target" && result.error == (scenario == 0
                  ? ERROR_UNABLE_TO_MOVE_REPLACEMENT : ERROR_UNABLE_TO_MOVE_REPLACEMENT_2) &&
              read(intent.intent.intent) == intentBytes &&
              read(intent.intent.newState) == newState;
        if (scenario != 0)
            ok &= read(intent.intent.backup) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
        if (scenario < 2)
        {
            ok &= result.oldStateVerified && result.stage == "replace-failed-old-verified" &&
                  read(target) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
            const auto resolved = humming::recordRecoveryResolution(result, newState);
            ok &= !resolved.success && resolved.resolutionRecorded && validResolution(intent.intent, 2) &&
                  resolved.error == result.error && resolved.failureStage == "replace-target";
            if (scenario == 1)
            {
                const auto lock = CreateFileW(intent.intent.intent.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                const auto failedCleanup = humming::cleanupRecoveryResolution(resolved, newState);
                if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
                ok &= lock != INVALID_HANDLE_VALUE && !failedCleanup.cleanupComplete &&
                      failedCleanup.failureStage == "replace-target" &&
                      failedCleanup.error == result.error &&
                      failedCleanup.cleanupFailureStage == "cleanup-intent" &&
                      failedCleanup.cleanupError == ERROR_SHARING_VIOLATION;
                ok &= std::filesystem::remove(intent.intent.intent) &&
                      std::filesystem::remove(intent.intent.resolution) &&
                      std::filesystem::remove(intent.intent.directory);
            }
            else
            {
                const auto cleanup = humming::cleanupRecoveryResolution(resolved, newState);
                ok &= !cleanup.success && cleanup.cleanupComplete && cleanup.error == result.error &&
                      cleanup.failureStage == "replace-target" &&
                      !std::filesystem::exists(intent.intent.directory);
            }
        }
        else
            ok &= !result.oldStateVerified && result.stage == "write-restore-candidate" &&
                  result.recoveryFailureStage == "write-restore-candidate" &&
                  result.recoveryError == ERROR_FILE_EXISTS && !std::filesystem::exists(target) &&
                  read(intent.intent.restore) == std::vector<unsigned char>({'f','o','r','e','i','g','n'});
        if (std::filesystem::exists(intent.intent.restore)) ok &= std::filesystem::remove(intent.intent.restore);
        if (std::filesystem::exists(intent.intent.backup)) ok &= std::filesystem::remove(intent.intent.backup);
        if (std::filesystem::exists(target)) ok &= std::filesystem::remove(target);
        if (scenario == 2)
            ok &= std::filesystem::remove(intent.intent.newState) &&
                  std::filesystem::remove(intent.intent.intent) && std::filesystem::remove(intent.intent.directory);
    }
    for (unsigned scenario = 0; scenario < 3; ++scenario)
    {
        const auto target = root / (L"unsafe-restore-" + std::to_wstring(scenario) + L".bin");
        { std::ofstream out(target, std::ios::binary); out << "old-state"; }
        const auto intent = humming::createRecoveryIntent(target);
        const auto staged = humming::createRecoveryCandidate(intent, newState);
        HANDLE lock = INVALID_HANDLE_VALUE;
        const auto result = humming::placeRecoveryCandidateForTest(staged, newState,
            scenario == 2 ? humming::RecoveryPlacementFault::targetRetained
                          : humming::RecoveryPlacementFault::targetMovedToBackup,
            [&](const auto& paths) {
                if (scenario == 0) { std::ofstream out(paths.target, std::ios::binary); out << "foreign"; }
                if (scenario == 1) { std::ofstream out(paths.backup, std::ios::binary | std::ios::trunc); out << "foreign"; }
                if (scenario == 2)
                    lock = CreateFileW(paths.target.c_str(), GENERIC_READ, 0, nullptr,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            });
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        ok &= !result.success && !result.oldStateVerified &&
              result.recoveryError == (scenario == 2 ? ERROR_SHARING_VIOLATION : ERROR_INVALID_DATA) &&
              result.stage == (scenario == 1 ? "verify-backup-for-restore" : "inspect-target-after-replace") &&
              !std::filesystem::exists(intent.intent.restore) && read(intent.intent.newState) == newState;
        if (scenario == 0)
            ok &= read(target) == std::vector<unsigned char>({'f','o','r','e','i','g','n'}) &&
                  read(intent.intent.backup) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
        if (scenario == 1)
            ok &= !std::filesystem::exists(target) &&
                  read(intent.intent.backup) == std::vector<unsigned char>({'f','o','r','e','i','g','n'});
        if (scenario == 2)
            ok &= lock != INVALID_HANDLE_VALUE &&
                  read(target) == std::vector<unsigned char>({'o','l','d','-','s','t','a','t','e'});
        if (std::filesystem::exists(intent.intent.backup)) ok &= std::filesystem::remove(intent.intent.backup);
        if (std::filesystem::exists(target)) ok &= std::filesystem::remove(target);
        ok &= std::filesystem::remove(intent.intent.newState) &&
              std::filesystem::remove(intent.intent.intent) && std::filesystem::remove(intent.intent.directory);
    }
    ok &= std::filesystem::remove(root);
    if (!ok) std::cerr << "recovery intent creation failed\n";
    return ok ? 0 : 1;
}
