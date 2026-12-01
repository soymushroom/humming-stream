#pragma once

#include <array>
#include <filesystem>
#include <string>
#include <vector>
#ifdef HUMMING_RECOVERY_TESTING
#include <functional>
#endif

namespace humming
{
struct RecoveryIntent
{
    std::array<unsigned char, 16> id{};
    bool hadTarget = false;
    std::filesystem::path target, directory, intent, newState, backup, restore, resolution;
};

RecoveryIntent recoveryPathsForTarget(const std::filesystem::path& target);
enum class RecoveryTransactionPhase { none, intent, candidate, placement, resolution, cleanup };
struct RecoveryIntentResult
{
    bool success = false;
    unsigned long error = 0;
    unsigned long recoveryError = 0;
    bool oldStateVerified = false;
    bool initialAbsenceVerified = false;
    bool exceptionOccurred = false;
    RecoveryTransactionPhase exceptionPhase = RecoveryTransactionPhase::none;
    bool resolutionRecorded = false;
    bool cleanupComplete = false;
    std::string stage;
    std::string failureStage;
    std::string recoveryFailureStage;
    std::string cleanupFailureStage;
    unsigned long cleanupError = 0;
    RecoveryIntent intent;
    std::vector<unsigned char> oldState;
};

enum class RecoveryPathPresence { present, missing, unknown };
struct RecoveryPathStatus
{
    std::filesystem::path path;
    RecoveryPathPresence presence = RecoveryPathPresence::unknown;
    unsigned long error = 0;
};
RecoveryPathStatus inspectRecoveryPath(const std::filesystem::path& path);
std::array<RecoveryPathStatus, 7> inspectRecoveryPaths(const RecoveryIntent& intent);
std::wstring describeRecoveryPaths(const std::array<RecoveryPathStatus, 7>& paths);

enum class RecoveryWriteOutcome { saved, failed, recoveryRequired };
struct RecoveryWriteResult
{
    RecoveryWriteOutcome outcome = RecoveryWriteOutcome::recoveryRequired;
    RecoveryIntentResult detail;
    std::array<RecoveryPathStatus, 7> paths;
};

std::wstring describeRecoveryWriteResult(const RecoveryWriteResult& result);

// The caller must hold the target's cooperative interprocess lock throughout.
RecoveryWriteResult writeRecoveryTransaction(const std::filesystem::path& target,
                                             const std::vector<unsigned char>& bytes);
RecoveryIntentResult createRecoveryIntent(const std::filesystem::path& target);
RecoveryIntentResult createRecoveryCandidate(const RecoveryIntentResult& ready,
                                             const std::vector<unsigned char>& bytes);
RecoveryIntentResult placeRecoveryCandidate(const RecoveryIntentResult& ready,
                                            const std::vector<unsigned char>& bytes);
RecoveryIntentResult recordRecoveryResolution(const RecoveryIntentResult& placed,
                                              const std::vector<unsigned char>& bytes);
RecoveryIntentResult cleanupRecoveryResolution(const RecoveryIntentResult& recorded,
                                               const std::vector<unsigned char>& bytes);
#ifdef HUMMING_RECOVERY_TESTING
enum class RecoveryIntentFault { none, partialWrite, flush, readMismatch };
enum class RecoveryPlacementFault { none, targetRetained, targetMovedToBackup, initialMoveFailure };
RecoveryWriteResult writeRecoveryTransactionForTest(
    const std::filesystem::path& target, const std::vector<unsigned char>& bytes,
    const std::function<void(const RecoveryIntent&)>& afterCandidate,
    const std::function<void(const RecoveryIntentResult&)>& afterPlacement = {},
    const std::function<void(const RecoveryIntent&)>& afterDirectory = {},
    RecoveryIntentFault candidateFault = RecoveryIntentFault::none);
RecoveryIntentResult createRecoveryIntentForTest(
    const std::filesystem::path& target, const std::function<void(const RecoveryIntent&)>& afterDirectory,
    const std::function<void()>& afterIntentOpen = {},
    RecoveryIntentFault fault = RecoveryIntentFault::none);
RecoveryIntentResult placeRecoveryCandidateForTest(const RecoveryIntentResult& ready,
                                                   const std::vector<unsigned char>& bytes,
                                                   RecoveryPlacementFault fault,
                                                   const std::function<void(const RecoveryIntent&)>& afterFailure = {},
                                                   const std::function<void()>& afterInitialPlacement = {});
RecoveryIntentResult cleanupRecoveryResolutionForTest(const RecoveryIntentResult& recorded,
                                                      const std::vector<unsigned char>& bytes,
                                                      const std::function<void(unsigned)>& afterStep);
RecoveryIntentResult recordRecoveryResolutionForTest(const RecoveryIntentResult& placed,
                                                     const std::vector<unsigned char>& bytes,
                                                     const std::function<void(const RecoveryIntent&)>& afterValidation,
                                                     RecoveryIntentFault fault = RecoveryIntentFault::none,
                                                     const std::function<void()>& afterResolutionOpen = {});
#endif
}
