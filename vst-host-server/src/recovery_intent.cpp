#include "recovery_intent.h"

#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <vector>

namespace humming
{
static_assert(std::is_nothrow_move_assignable_v<RecoveryIntentResult>);
static_assert(std::is_nothrow_move_constructible_v<RecoveryWriteResult>);
namespace
{
class FileHandle
{
public:
    explicit FileHandle(HANDLE value) : value_(value) {}
    ~FileHandle() { if (value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    HANDLE get() const { return value_; }
    bool close(unsigned long& error)
    {
        const auto value = value_;
        value_ = INVALID_HANDLE_VALUE;
        if (CloseHandle(value)) return true;
        error = GetLastError();
        return false;
    }
private:
    HANDLE value_;
};

class FindHandle
{
public:
    explicit FindHandle(HANDLE value) : value_(value) {}
    ~FindHandle() { if (value_ != INVALID_HANDLE_VALUE) FindClose(value_); }
    FindHandle(const FindHandle&) = delete;
    FindHandle& operator=(const FindHandle&) = delete;
    HANDLE get() const { return value_; }
    bool close(unsigned long& error)
    {
        const auto value = value_;
        value_ = INVALID_HANDLE_VALUE;
        if (FindClose(value)) return true;
        error = GetLastError();
        return false;
    }
private:
    HANDLE value_;
};

bool appendPath(std::vector<unsigned char>& bytes, const std::filesystem::path& path)
{
    static_assert(sizeof(wchar_t) == 2);
    const auto& text = path.native();
    if (text.size() > std::numeric_limits<std::uint32_t>::max()) return false;
    const auto length = static_cast<std::uint32_t>(text.size());
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<unsigned char>(length >> shift));
    for (const wchar_t character : text)
    {
        const auto value = static_cast<std::uint16_t>(character);
        bytes.push_back(static_cast<unsigned char>(value));
        bytes.push_back(static_cast<unsigned char>(value >> 8));
    }
    return true;
}

bool encodeIntent(const RecoveryIntent& intent, std::vector<unsigned char>& bytes)
{
    bytes = {'H', 'S', 'I', '1'};
    bytes.insert(bytes.end(), intent.id.begin(), intent.id.end());
    bytes.push_back(intent.hadTarget ? 1 : 0);
    return appendPath(bytes, intent.target) && appendPath(bytes, intent.newState) &&
           appendPath(bytes, intent.hadTarget ? intent.backup : std::filesystem::path{}) &&
           appendPath(bytes, intent.restore) && appendPath(bytes, intent.resolution);
}

bool encodeResolution(const RecoveryIntent& intent, unsigned char outcome, std::vector<unsigned char>& bytes)
{
    bytes = {'H', 'S', 'R', '1'};
    bytes.insert(bytes.end(), intent.id.begin(), intent.id.end());
    bytes.push_back(outcome);
    return appendPath(bytes, intent.target);
}

bool writeAndVerify(const std::filesystem::path& path, const std::vector<unsigned char>& bytes,
                    unsigned long& error
#ifdef HUMMING_RECOVERY_TESTING
                    , const std::function<void()>& afterIntentOpen, RecoveryIntentFault fault
#endif
                    )
{
    FileHandle owned(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    const auto handle = owned.get();
    if (handle == INVALID_HANDLE_VALUE) { error = GetLastError(); return false; }
#ifdef HUMMING_RECOVERY_TESTING
    if (afterIntentOpen) afterIntentOpen();
#endif
    bool ok = true;
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, MAXDWORD));
#ifdef HUMMING_RECOVERY_TESTING
        if (fault == RecoveryIntentFault::partialWrite)
        {
            if (offset) { error = ERROR_WRITE_FAULT; ok = false; break; }
            count = std::min<DWORD>(count, 7);
        }
#endif
        DWORD written = 0;
        if (!WriteFile(handle, bytes.data() + offset, count, &written, nullptr))
        { error = GetLastError(); ok = false; break; }
        if (!written) { error = ERROR_WRITE_FAULT; ok = false; break; }
        offset += written;
    }
#ifdef HUMMING_RECOVERY_TESTING
    if (ok && fault == RecoveryIntentFault::flush) { error = ERROR_WRITE_FAULT; ok = false; }
#endif
    if (ok && !FlushFileBuffers(handle)) { error = GetLastError(); ok = false; }
    LARGE_INTEGER zero{}, size{};
    if (ok && !GetFileSizeEx(handle, &size)) { error = GetLastError(); ok = false; }
    if (ok && size.QuadPart != static_cast<LONGLONG>(bytes.size()))
    { error = ERROR_INVALID_DATA; ok = false; }
    if (ok && !SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN)) { error = GetLastError(); ok = false; }
    std::vector<unsigned char> copy(bytes.size());
    offset = 0;
    while (ok && offset < copy.size())
    {
        const auto count = static_cast<DWORD>(std::min<std::size_t>(copy.size() - offset, MAXDWORD));
        DWORD read = 0;
        if (!ReadFile(handle, copy.data() + offset, count, &read, nullptr))
        { error = GetLastError(); ok = false; break; }
        if (!read) { error = ERROR_HANDLE_EOF; ok = false; break; }
        offset += read;
    }
#ifdef HUMMING_RECOVERY_TESTING
    if (ok && fault == RecoveryIntentFault::readMismatch && !copy.empty()) copy[0] ^= 1;
#endif
    if (ok && copy != bytes) { error = ERROR_INVALID_DATA; ok = false; }
    unsigned long closeError = 0;
    if (!owned.close(closeError) && ok) { error = closeError; ok = false; }
    return ok;
}

bool readFile(const std::filesystem::path& path, std::vector<unsigned char>& bytes, unsigned long& error)
{
    FileHandle owned(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    const auto handle = owned.get();
    if (handle == INVALID_HANDLE_VALUE) { error = GetLastError(); return false; }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) { error = GetLastError(); return false; }
    if (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
    { error = ERROR_INVALID_DATA; return false; }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle, &size)) { error = GetLastError(); return false; }
    if (size.QuadPart < 0 || size.QuadPart > INT_MAX) { error = ERROR_FILE_TOO_LARGE; return false; }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, MAXDWORD));
        DWORD read = 0;
        if (!ReadFile(handle, bytes.data() + offset, count, &read, nullptr))
        { error = GetLastError(); return false; }
        if (!read) { error = ERROR_HANDLE_EOF; return false; }
        offset += read;
    }
    return owned.close(error);
}

bool absent(const std::filesystem::path& path, unsigned long& error)
{
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
    { error = ERROR_FILE_EXISTS; return false; }
    error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
    { error = ERROR_SUCCESS; return true; }
    return false;
}

bool verifyOptional(const std::filesystem::path& path, const std::vector<unsigned char>& expected,
                    unsigned long& error)
{
    std::vector<unsigned char> actual;
    if (!readFile(path, actual, error))
    {
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        { error = ERROR_SUCCESS; return true; }
        return false;
    }
    if (actual != expected) { error = ERROR_INVALID_DATA; return false; }
    return true;
}

bool knownChildren(const RecoveryIntent& intent, unsigned long& error, bool allowResolution = false)
{
    WIN32_FIND_DATAW entry{};
    FindHandle owned(FindFirstFileW((intent.directory / L"*").c_str(), &entry));
    const auto search = owned.get();
    if (search == INVALID_HANDLE_VALUE) { error = GetLastError(); return false; }
    bool ok = true;
    do
    {
        const std::wstring name(entry.cFileName);
        if (name != L"." && name != L".." && name != L"intent" && name != L"new-state" &&
            name != L"restore" && !(intent.hadTarget && name == L"backup") &&
            !(allowResolution && name == L"resolution"))
        { error = ERROR_INVALID_DATA; ok = false; break; }
    } while (FindNextFileW(search, &entry));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES) { error = GetLastError(); ok = false; }
    unsigned long closeError = 0;
    if (!owned.close(closeError) && ok) { error = closeError; ok = false; }
    return ok;
}

void recoverOldState(RecoveryIntentResult& result, const std::vector<unsigned char>& old)
{
    const auto& intent = result.intent;
    std::vector<unsigned char> current;
    result.stage = "inspect-target-after-replace";
    if (readFile(intent.target, current, result.recoveryError))
    {
        if (current != old) { result.recoveryError = ERROR_INVALID_DATA; return; }
        result.oldStateVerified = true;
        result.stage = "replace-failed-old-verified";
        result.recoveryError = ERROR_SUCCESS;
        return;
    }
    if (result.recoveryError != ERROR_FILE_NOT_FOUND &&
        result.recoveryError != ERROR_PATH_NOT_FOUND) return;
    result.stage = "verify-backup-for-restore";
    if (!readFile(intent.backup, current, result.recoveryError)) return;
    if (current != old) { result.recoveryError = ERROR_INVALID_DATA; return; }
    result.stage = "write-restore-candidate";
    if (!writeAndVerify(intent.restore, current, result.recoveryError
#ifdef HUMMING_RECOVERY_TESTING
                        , {}, RecoveryIntentFault::none
#endif
                        )) return;
    result.stage = "place-restore-candidate";
    if (!MoveFileExW(intent.restore.c_str(), intent.target.c_str(), 0))
    { result.recoveryError = GetLastError(); return; }
    result.stage = "verify-restored-target";
    current.clear();
    if (!readFile(intent.target, current, result.recoveryError)) return;
    if (current != old) { result.recoveryError = ERROR_INVALID_DATA; return; }
    result.stage = "verify-retained-backup";
    current.clear();
    if (!readFile(intent.backup, current, result.recoveryError)) return;
    if (current != old) { result.recoveryError = ERROR_INVALID_DATA; return; }
    result.oldStateVerified = true;
    result.recoveryError = ERROR_SUCCESS;
    result.stage = "replace-failed-old-verified";
}
}

namespace
{
RecoveryIntentResult createIntent(const std::filesystem::path& target
#ifdef HUMMING_RECOVERY_TESTING
                                  , const std::function<void(const RecoveryIntent&)>& afterDirectory,
                                  const std::function<void()>& afterIntentOpen, RecoveryIntentFault fault
#endif
                                  )
{
    RecoveryIntentResult result;
    result.stage = "inspect-target";
    if (target.native().find(L'\0') != std::wstring::npos ||
        !target.is_absolute() || target != target.lexically_normal())
    { result.error = ERROR_BAD_PATHNAME; return result; }
    auto& intent = result.intent;
    intent.target = target;
    intent.directory = intent.target;
    intent.directory += L".humming-stream.recovery";
    intent.intent = intent.directory / L"intent";
    intent.newState = intent.directory / L"new-state";
    intent.backup = intent.directory / L"backup";
    intent.restore = intent.directory / L"restore";
    intent.resolution = intent.directory / L"resolution";
    const auto attributes = GetFileAttributesW(intent.target.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        result.error = GetLastError();
        if (result.error != ERROR_FILE_NOT_FOUND && result.error != ERROR_PATH_NOT_FOUND) return result;
        result.error = 0;
    }
    else
    {
        if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        { result.error = ERROR_INVALID_DATA; return result; }
        intent.hadTarget = true;
    }
    result.stage = "generate-id";
    if (BCryptGenRandom(nullptr, intent.id.data(), static_cast<ULONG>(intent.id.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
    { result.error = ERROR_GEN_FAILURE; return result; }
    std::vector<unsigned char> bytes;
    if (!encodeIntent(intent, bytes))
    { result.error = ERROR_FILENAME_EXCED_RANGE; return result; }
    result.stage = "create-directory";
    if (!CreateDirectoryW(intent.directory.c_str(), nullptr)) { result.error = GetLastError(); return result; }
#ifdef HUMMING_RECOVERY_TESTING
    if (afterDirectory) afterDirectory(intent);
#endif
    result.stage = "write-intent";
    if (!writeAndVerify(intent.intent, bytes, result.error
#ifdef HUMMING_RECOVERY_TESTING
                        , afterIntentOpen, fault
#endif
                        )) return result;
    result.stage = "intent-ready";
    result.success = true;
    return result;
}
}

namespace
{
void refreshRecoveryPath(RecoveryPathStatus& result) noexcept
{
    result.presence = RecoveryPathPresence::unknown;
    result.error = ERROR_SUCCESS;
    if (result.path.native().find(L'\0') != std::wstring::npos || !result.path.is_absolute())
    { result.error = ERROR_BAD_PATHNAME; return; }
    if (GetFileAttributesW(result.path.c_str()) != INVALID_FILE_ATTRIBUTES)
    { result.presence = RecoveryPathPresence::present; return; }
    result.error = GetLastError();
    if (result.error == ERROR_FILE_NOT_FOUND || result.error == ERROR_PATH_NOT_FOUND)
    {
        result.presence = RecoveryPathPresence::missing;
        result.error = ERROR_SUCCESS;
    }
}
}

RecoveryPathStatus inspectRecoveryPath(const std::filesystem::path& path)
{
    RecoveryPathStatus result;
    result.path = path;
    refreshRecoveryPath(result);
    return result;
}

std::array<RecoveryPathStatus, 7> inspectRecoveryPaths(const RecoveryIntent& intent)
{
    return {inspectRecoveryPath(intent.target), inspectRecoveryPath(intent.newState),
            inspectRecoveryPath(intent.backup), inspectRecoveryPath(intent.intent),
            inspectRecoveryPath(intent.restore), inspectRecoveryPath(intent.resolution),
            inspectRecoveryPath(intent.directory)};
}

std::wstring describeRecoveryWriteResult(const RecoveryWriteResult& result)
{
    static constexpr const wchar_t* labels[] = {
        L"target", L"new state", L"backup", L"intent", L"restore", L"resolution", L"recovery directory"
    };
    std::wstring message = L"Preserve all recovery files and inspect them before retrying.";
    for (std::size_t i = 0; i < result.paths.size(); ++i)
    {
        const auto& path = result.paths[i];
        message += L"\n";
        message += labels[i];
        message += L": ";
        message += path.path.native();
        message += L" (";
        switch (path.presence)
        {
            case RecoveryPathPresence::present: message += L"present"; break;
            case RecoveryPathPresence::missing: message += L"missing"; break;
            case RecoveryPathPresence::unknown:
                message += L"unknown, Windows error ";
                message += std::to_wstring(path.error);
                break;
        }
        message += L")";
    }
    const auto appendFailure = [&](const wchar_t* name, const std::string& stage, unsigned long error) {
        message += L"\n";
        message += name;
        message += L": ";
        if (stage.empty()) message += L"none";
        else
        {
            message.append(stage.begin(), stage.end());
            message += L"; Windows error ";
            message += std::to_wstring(error);
        }
    };
    appendFailure(L"write or placement failure", result.detail.failureStage, result.detail.error);
    appendFailure(L"recovery failure", result.detail.recoveryFailureStage, result.detail.recoveryError);
    appendFailure(L"cleanup failure", result.detail.cleanupFailureStage, result.detail.cleanupError);
    if (result.detail.exceptionOccurred)
    {
        message += L"\nexception during ";
        switch (result.detail.exceptionPhase)
        {
            case RecoveryTransactionPhase::none: message += L"unknown phase"; break;
            case RecoveryTransactionPhase::intent: message += L"intent"; break;
            case RecoveryTransactionPhase::candidate: message += L"candidate"; break;
            case RecoveryTransactionPhase::placement: message += L"placement"; break;
            case RecoveryTransactionPhase::resolution: message += L"resolution"; break;
            case RecoveryTransactionPhase::cleanup: message += L"cleanup"; break;
        }
    }
    return message;
}

RecoveryIntentResult createRecoveryIntent(const std::filesystem::path& target)
{
    auto result = createIntent(target
#ifdef HUMMING_RECOVERY_TESTING
                        , {}, {}, RecoveryIntentFault::none
#endif
                        );
    if (!result.success) result.failureStage = result.stage;
    return result;
}

namespace
{
RecoveryIntentResult createCandidate(const RecoveryIntentResult& ready,
                                     const std::vector<unsigned char>& bytes
#ifdef HUMMING_RECOVERY_TESTING
                                     , RecoveryIntentFault fault
#endif
                                     )
{
    auto result = ready;
    if (!ready.success || ready.stage != "intent-ready")
    {
        result.success = false;
        result.stage = "intent-not-ready";
        result.error = ERROR_INVALID_STATE;
        return result;
    }
    result.success = false;
    result.stage = "write-new-state";
    if (!writeAndVerify(ready.intent.newState, bytes, result.error
#ifdef HUMMING_RECOVERY_TESTING
                        , {}, fault
#endif
                        )) return result;
    result.stage = "new-state-ready";
    result.success = true;
    return result;
}
}

RecoveryIntentResult createRecoveryCandidate(const RecoveryIntentResult& ready,
                                             const std::vector<unsigned char>& bytes)
{
    auto result = createCandidate(ready, bytes
#ifdef HUMMING_RECOVERY_TESTING
                                  , RecoveryIntentFault::none
#endif
                                  );
    if (!result.success && result.failureStage.empty()) result.failureStage = result.stage;
    return result;
}

namespace
{
RecoveryIntentResult placeCandidate(const RecoveryIntentResult& ready,
                                   const std::vector<unsigned char>& bytes
#ifdef HUMMING_RECOVERY_TESTING
                                   , RecoveryPlacementFault fault,
                                   const std::function<void(const RecoveryIntent&)>& afterFailure,
                                   const std::function<void()>& afterInitialPlacement
#endif
                                   )
{
    auto result = ready;
    result.success = false;
    if (!ready.success || ready.stage != "new-state-ready")
    { result.stage = "candidate-not-ready"; result.error = ERROR_INVALID_STATE; return result; }
    std::vector<unsigned char> candidate, old;
    result.stage = "verify-new-state";
    if (!readFile(ready.intent.newState, candidate, result.error)) return result;
    if (candidate != bytes) { result.error = ERROR_INVALID_DATA; return result; }
    if (ready.intent.hadTarget)
    {
        result.stage = "read-old-state";
        if (!readFile(ready.intent.target, old, result.error)) return result;
        result.oldState = old;
        result.stage = "check-backup";
        if (!absent(ready.intent.backup, result.error)) return result;
        result.stage = "replace-target";
        bool replaced = false;
#ifdef HUMMING_RECOVERY_TESTING
        if (fault == RecoveryPlacementFault::targetRetained)
            result.error = ERROR_UNABLE_TO_MOVE_REPLACEMENT;
        else if (fault == RecoveryPlacementFault::targetMovedToBackup)
        {
            if (MoveFileExW(ready.intent.target.c_str(), ready.intent.backup.c_str(), 0))
                result.error = ERROR_UNABLE_TO_MOVE_REPLACEMENT_2;
            else result.error = GetLastError();
        }
        else
#endif
        {
            replaced = ReplaceFileW(ready.intent.target.c_str(), ready.intent.newState.c_str(),
                                    ready.intent.backup.c_str(), 0, nullptr, nullptr) != FALSE;
            if (!replaced) result.error = GetLastError();
        }
        if (!replaced)
        {
            result.failureStage = result.stage;
#ifdef HUMMING_RECOVERY_TESTING
            if (afterFailure) afterFailure(ready.intent);
#endif
            recoverOldState(result, old);
            if (result.recoveryError) result.recoveryFailureStage = result.stage;
            return result;
        }
    }
    else
    {
        result.stage = "check-initial-target";
        if (!absent(ready.intent.target, result.error)) return result;
        result.stage = "place-initial-target";
        bool moved = false;
#ifdef HUMMING_RECOVERY_TESTING
        if (fault == RecoveryPlacementFault::initialMoveFailure) result.error = ERROR_ACCESS_DENIED;
        else
#endif
        {
            moved = MoveFileExW(ready.intent.newState.c_str(), ready.intent.target.c_str(), 0) != FALSE;
            if (!moved) result.error = GetLastError();
        }
        if (!moved)
        {
            result.failureStage = result.stage;
#ifdef HUMMING_RECOVERY_TESTING
            if (afterFailure) afterFailure(ready.intent);
#endif
            result.stage = "verify-initial-absence";
            if (!absent(ready.intent.target, result.recoveryError))
            {
                result.recoveryFailureStage = result.stage;
                return result;
            }
            result.initialAbsenceVerified = true;
            result.stage = "initial-failed-absence-verified";
            return result;
        }
#ifdef HUMMING_RECOVERY_TESTING
        if (afterInitialPlacement) afterInitialPlacement();
#endif
    }
    result.stage = "verify-target";
    std::vector<unsigned char> actual;
    if (!readFile(ready.intent.target, actual, result.error)) return result;
    if (actual != bytes) { result.error = ERROR_INVALID_DATA; return result; }
    if (ready.intent.hadTarget)
    {
        result.stage = "verify-backup";
        actual.clear();
        if (!readFile(ready.intent.backup, actual, result.error)) return result;
        if (actual != old) { result.error = ERROR_INVALID_DATA; return result; }
    }
    result.error = ERROR_SUCCESS;
    result.stage = "placement-verified";
    result.success = true;
    return result;
}
}

RecoveryIntentResult placeRecoveryCandidate(const RecoveryIntentResult& ready,
                                            const std::vector<unsigned char>& bytes)
{
    auto result = placeCandidate(ready, bytes
#ifdef HUMMING_RECOVERY_TESTING
                          , RecoveryPlacementFault::none, {}, {}
#endif
                          );
    if (!result.success && result.failureStage.empty()) result.failureStage = result.stage;
    return result;
}

namespace
{
RecoveryIntentResult recordResolution(const RecoveryIntentResult& placed,
                                      const std::vector<unsigned char>& bytes
#ifdef HUMMING_RECOVERY_TESTING
                                      , const std::function<void(const RecoveryIntent&)>& afterValidation,
                                      RecoveryIntentFault fault, const std::function<void()>& afterResolutionOpen
#endif
                                      )
{
    auto result = placed;
    const bool saved = placed.success && placed.stage == "placement-verified";
    const bool restored = !placed.success && placed.oldStateVerified &&
                          placed.stage == "replace-failed-old-verified";
    const bool initialAbsent = !placed.success && placed.initialAbsenceVerified &&
                               placed.stage == "initial-failed-absence-verified";
    result.success = false;
    result.stage = "verify-resolution";
    result.resolutionRecorded = false;
    if (!saved && !restored && !initialAbsent) { result.recoveryError = ERROR_INVALID_STATE; return result; }
    std::vector<unsigned char> expectedIntent, actual;
    if (!encodeIntent(placed.intent, expectedIntent))
    { result.recoveryError = ERROR_FILENAME_EXCED_RANGE; return result; }
    if (!readFile(placed.intent.intent, actual, result.recoveryError)) return result;
    if (actual != expectedIntent) { result.recoveryError = ERROR_INVALID_DATA; return result; }
    actual.clear();
    if (initialAbsent)
    {
        if (!absent(placed.intent.target, result.recoveryError)) return result;
    }
    else
    {
        if (!readFile(placed.intent.target, actual, result.recoveryError)) return result;
        if (actual != (saved ? bytes : placed.oldState))
        { result.recoveryError = ERROR_INVALID_DATA; return result; }
    }
    if (saved && placed.intent.hadTarget)
    {
        actual.clear();
        if (!readFile(placed.intent.backup, actual, result.recoveryError)) return result;
        if (actual != placed.oldState) { result.recoveryError = ERROR_INVALID_DATA; return result; }
    }
    if (!knownChildren(placed.intent, result.recoveryError) ||
        !(saved ? absent(placed.intent.newState, result.recoveryError)
                : verifyOptional(placed.intent.newState, bytes, result.recoveryError)) ||
        !absent(placed.intent.restore, result.recoveryError) ||
        (placed.intent.hadTarget && !verifyOptional(placed.intent.backup, placed.oldState, result.recoveryError)))
        return result;
    std::vector<unsigned char> record;
    if (!encodeResolution(placed.intent, saved ? 1 : restored ? 2 : 3, record))
    { result.recoveryError = ERROR_FILENAME_EXCED_RANGE; return result; }
#ifdef HUMMING_RECOVERY_TESTING
    if (afterValidation) afterValidation(placed.intent);
#endif
    result.stage = "write-resolution";
    if (!writeAndVerify(placed.intent.resolution, record, result.recoveryError
#ifdef HUMMING_RECOVERY_TESTING
                        , afterResolutionOpen, fault
#endif
                        )) return result;
    result.stage = "resolution-recorded";
    result.recoveryError = ERROR_SUCCESS;
    result.resolutionRecorded = true;
    result.success = saved;
    return result;
}
}

RecoveryIntentResult recordRecoveryResolution(const RecoveryIntentResult& placed,
                                              const std::vector<unsigned char>& bytes)
{
    auto result = recordResolution(placed, bytes
#ifdef HUMMING_RECOVERY_TESTING
                            , {}, RecoveryIntentFault::none, {}
#endif
                            );
    if (!result.resolutionRecorded) result.recoveryFailureStage = result.stage;
    return result;
}

namespace
{
RecoveryIntentResult cleanupResolution(const RecoveryIntentResult& recorded,
                                       const std::vector<unsigned char>& bytes
#ifdef HUMMING_RECOVERY_TESTING
                                       , const std::function<void(unsigned)>& afterStep
#endif
                                       )
{
    auto result = recorded;
    const bool saved = recorded.success;
    result.success = false;
    result.cleanupComplete = false;
    result.stage = "verify-cleanup";
    if (!recorded.resolutionRecorded || recorded.stage != "resolution-recorded" ||
        (!saved && !recorded.oldStateVerified && !recorded.initialAbsenceVerified))
    { result.recoveryError = ERROR_INVALID_STATE; return result; }
    std::vector<unsigned char> expected, actual;
    if (!encodeIntent(recorded.intent, expected))
    { result.recoveryError = ERROR_FILENAME_EXCED_RANGE; return result; }
    if (!readFile(recorded.intent.intent, actual, result.recoveryError)) return result;
    if (actual != expected) { result.recoveryError = ERROR_INVALID_DATA; return result; }
    if (!encodeResolution(recorded.intent, saved ? 1 : recorded.oldStateVerified ? 2 : 3, expected))
    { result.recoveryError = ERROR_FILENAME_EXCED_RANGE; return result; }
    actual.clear();
    if (!readFile(recorded.intent.resolution, actual, result.recoveryError)) return result;
    if (actual != expected) { result.recoveryError = ERROR_INVALID_DATA; return result; }
    actual.clear();
    if (recorded.initialAbsenceVerified)
    {
        if (!absent(recorded.intent.target, result.recoveryError)) return result;
    }
    else
    {
        if (!readFile(recorded.intent.target, actual, result.recoveryError)) return result;
        if (actual != (saved ? bytes : recorded.oldState))
        { result.recoveryError = ERROR_INVALID_DATA; return result; }
    }
    if (!knownChildren(recorded.intent, result.recoveryError, true) ||
        !(saved ? absent(recorded.intent.newState, result.recoveryError)
                : verifyOptional(recorded.intent.newState, bytes, result.recoveryError)) ||
        !absent(recorded.intent.restore, result.recoveryError))
        return result;
    if (recorded.intent.hadTarget)
    {
        if (saved)
        {
            actual.clear();
            if (!readFile(recorded.intent.backup, actual, result.recoveryError)) return result;
            if (actual != recorded.oldState) { result.recoveryError = ERROR_INVALID_DATA; return result; }
        }
        else if (!verifyOptional(recorded.intent.backup, recorded.oldState, result.recoveryError)) return result;
    }
    const auto removeOptional = [&](const std::filesystem::path& path) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            result.recoveryError = GetLastError();
            return result.recoveryError == ERROR_FILE_NOT_FOUND || result.recoveryError == ERROR_PATH_NOT_FOUND;
        }
        if (DeleteFileW(path.c_str())) return true;
        result.recoveryError = GetLastError();
        return false;
    };
    result.stage = "cleanup-candidates";
    if (!removeOptional(recorded.intent.newState) ||
        (recorded.intent.hadTarget && !removeOptional(recorded.intent.backup))) return result;
#ifdef HUMMING_RECOVERY_TESTING
    if (afterStep) afterStep(0);
#endif
    result.stage = "cleanup-intent";
    if (!DeleteFileW(recorded.intent.intent.c_str())) { result.recoveryError = GetLastError(); return result; }
#ifdef HUMMING_RECOVERY_TESTING
    if (afterStep) afterStep(1);
#endif
    result.stage = "cleanup-resolution";
    if (!DeleteFileW(recorded.intent.resolution.c_str())) { result.recoveryError = GetLastError(); return result; }
#ifdef HUMMING_RECOVERY_TESTING
    if (afterStep) afterStep(2);
#endif
    result.stage = "cleanup-directory";
    if (!RemoveDirectoryW(recorded.intent.directory.c_str())) { result.recoveryError = GetLastError(); return result; }
    result.stage = "cleanup-complete";
    result.recoveryError = ERROR_SUCCESS;
    result.cleanupComplete = true;
    result.success = saved;
    return result;
}
}

RecoveryIntentResult cleanupRecoveryResolution(const RecoveryIntentResult& recorded,
                                               const std::vector<unsigned char>& bytes)
{
    auto result = cleanupResolution(recorded, bytes
#ifdef HUMMING_RECOVERY_TESTING
                             , {}
#endif
                             );
    if (!result.cleanupComplete)
    {
        result.cleanupFailureStage = result.stage;
        result.cleanupError = result.recoveryError;
    }
    return result;
}

namespace
{
RecoveryWriteResult writeTransaction(const std::filesystem::path& target,
                                     const std::vector<unsigned char>& bytes
#ifdef HUMMING_RECOVERY_TESTING
                                     , const std::function<void(const RecoveryIntent&)>& afterCandidate,
                                     const std::function<void(const RecoveryIntentResult&)>& afterPlacement,
                                     const std::function<void(const RecoveryIntent&)>& afterDirectory,
                                     RecoveryIntentFault candidateFault
#endif
                                     )
{
    RecoveryWriteResult result;
    RecoveryIntent paths;
    paths.target = target;
    paths.directory = target;
    paths.directory += L".humming-stream.recovery";
    paths.intent = paths.directory / L"intent";
    paths.newState = paths.directory / L"new-state";
    paths.backup = paths.directory / L"backup";
    paths.restore = paths.directory / L"restore";
    paths.resolution = paths.directory / L"resolution";
    result.paths = inspectRecoveryPaths(paths);
    auto phase = RecoveryTransactionPhase::intent;
    try
    {
#ifdef HUMMING_RECOVERY_TESTING
        result.detail = afterDirectory ? createRecoveryIntentForTest(target, afterDirectory)
                                       : createRecoveryIntent(target);
#else
        result.detail = createRecoveryIntent(target);
#endif
        if (!result.detail.success)
        {
            const auto directory = inspectRecoveryPath(paths.directory);
            if (directory.presence == RecoveryPathPresence::missing)
                result.outcome = RecoveryWriteOutcome::failed;
        }
        else
        {
            phase = RecoveryTransactionPhase::candidate;
#ifdef HUMMING_RECOVERY_TESTING
            result.detail = createCandidate(result.detail, bytes, candidateFault);
            if (!result.detail.success && result.detail.failureStage.empty())
                result.detail.failureStage = result.detail.stage;
#else
            result.detail = createRecoveryCandidate(result.detail, bytes);
#endif
            if (result.detail.success)
            {
#ifdef HUMMING_RECOVERY_TESTING
                if (afterCandidate) afterCandidate(result.detail.intent);
#endif
                phase = RecoveryTransactionPhase::placement;
                result.detail = placeRecoveryCandidate(result.detail, bytes);
#ifdef HUMMING_RECOVERY_TESTING
                if (afterPlacement) afterPlacement(result.detail);
#endif
                if (result.detail.success || result.detail.oldStateVerified || result.detail.initialAbsenceVerified)
                {
                    phase = RecoveryTransactionPhase::resolution;
                    result.detail = recordRecoveryResolution(result.detail, bytes);
                    if (result.detail.resolutionRecorded)
                    {
                        phase = RecoveryTransactionPhase::cleanup;
                        result.detail = cleanupRecoveryResolution(result.detail, bytes);
                    }
                    if (result.detail.cleanupComplete)
                        result.outcome = result.detail.success ? RecoveryWriteOutcome::saved
                                                               : RecoveryWriteOutcome::failed;
                }
            }
        }
    }
    catch (...)
    {
        result.outcome = RecoveryWriteOutcome::recoveryRequired;
        result.detail.success = false;
        result.detail.exceptionOccurred = true;
        result.detail.exceptionPhase = phase;
        result.detail.stage = "exception";
    }
    for (auto& path : result.paths) refreshRecoveryPath(path);
    return result;
}
}

RecoveryWriteResult writeRecoveryTransaction(const std::filesystem::path& target,
                                             const std::vector<unsigned char>& bytes)
{
    return writeTransaction(target, bytes
#ifdef HUMMING_RECOVERY_TESTING
                            , {}, {}, {}, RecoveryIntentFault::none
#endif
                            );
}

#ifdef HUMMING_RECOVERY_TESTING
RecoveryWriteResult writeRecoveryTransactionForTest(
    const std::filesystem::path& target, const std::vector<unsigned char>& bytes,
    const std::function<void(const RecoveryIntent&)>& afterCandidate,
    const std::function<void(const RecoveryIntentResult&)>& afterPlacement,
    const std::function<void(const RecoveryIntent&)>& afterDirectory,
    RecoveryIntentFault candidateFault)
{
    return writeTransaction(target, bytes, afterCandidate, afterPlacement, afterDirectory, candidateFault);
}

RecoveryIntentResult recordRecoveryResolutionForTest(const RecoveryIntentResult& placed,
                                                     const std::vector<unsigned char>& bytes,
                                                     const std::function<void(const RecoveryIntent&)>& afterValidation,
                                                     RecoveryIntentFault fault,
                                                     const std::function<void()>& afterResolutionOpen)
{
    auto result = recordResolution(placed, bytes, afterValidation, fault, afterResolutionOpen);
    if (!result.resolutionRecorded) result.recoveryFailureStage = result.stage;
    return result;
}

RecoveryIntentResult cleanupRecoveryResolutionForTest(const RecoveryIntentResult& recorded,
                                                      const std::vector<unsigned char>& bytes,
                                                      const std::function<void(unsigned)>& afterStep)
{
    auto result = cleanupResolution(recorded, bytes, afterStep);
    if (!result.cleanupComplete)
    {
        result.cleanupFailureStage = result.stage;
        result.cleanupError = result.recoveryError;
    }
    return result;
}

RecoveryIntentResult placeRecoveryCandidateForTest(const RecoveryIntentResult& ready,
                                                   const std::vector<unsigned char>& bytes,
                                                   RecoveryPlacementFault fault,
                                                   const std::function<void(const RecoveryIntent&)>& afterFailure,
                                                   const std::function<void()>& afterInitialPlacement)
{
    auto result = placeCandidate(ready, bytes, fault, afterFailure, afterInitialPlacement);
    if (!result.success && result.failureStage.empty()) result.failureStage = result.stage;
    return result;
}

RecoveryIntentResult createRecoveryIntentForTest(
    const std::filesystem::path& target, const std::function<void(const RecoveryIntent&)>& afterDirectory,
    const std::function<void()>& afterIntentOpen, RecoveryIntentFault fault)
{
    auto result = createIntent(target, afterDirectory, afterIntentOpen, fault);
    if (!result.success) result.failureStage = result.stage;
    return result;
}
#endif
}
