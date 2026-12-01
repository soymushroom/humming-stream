#pragma once

#include "plugin_state.h"
#include "plugin_state_service.h"
#include "close_result.h"
#include <condition_variable>
#include <functional>
#include <mutex>

namespace humming
{
class FailureCloseOwner;
// Access and publication are confined to the JUCE message thread.
class CloseReceipt
{
public:
    CloseReceipt() = default;
    CloseReceipt(const CloseReceipt&) = delete;
    CloseReceipt& operator=(const CloseReceipt&) = delete;
    bool ready() const noexcept { return ready_; }
    const CloseResult& result() const noexcept { return sharedResult_ ? *sharedResult_ : result_; }

private:
    friend class PluginStateCoordinator;
    CloseResult result_;
    std::shared_ptr<const CloseResult> sharedResult_;
    bool claimed_ = false;
    bool ready_ = false;
};

enum class CloseMode { saveAndClose, finishPendingOnly };
enum class CloseSubmit { accepted, busy };
enum class CaptureStatus { available, busy, recoveryRequired, unavailable };

#ifdef HUMMING_STATE_TESTING
void setRecoveryFinishHookForTest(std::function<void()> hook);
void setWriterFinishHookForTest(std::function<void()> hook);
void setFinishCommitHookForTest(std::function<void()> hook);
void setResultExceptionHookForTest(std::function<void()> hook);
#endif
// Construct and destroy on the JUCE message thread. Adapter calls never access
// the processor; a timer acquires the render fence without blocking that loop.
class PluginStateCoordinator final : public PluginStateService, private juce::Timer
{
public:
    using StateWriter = std::function<PluginStateWriteResult(const juce::MemoryBlock&, const juce::File&)>;
    PluginStateCoordinator(juce::AudioProcessor& plugin, PluginRender& render, juce::File file,
                           StateWriter writer = writePluginState,
                           PlaybackRuntime* playback = nullptr, CaptureGate* captureGate = nullptr);
    ~PluginStateCoordinator() override;
    void save() override;
    bool busy() const;
    CaptureStatus status() const;
    void saveAndClose(std::function<void(const std::string&, const std::string&)> completion);
    bool finishPendingAndClose(std::function<void(const std::string&, const std::string&)> completion,
                               bool terminal = false);
    CloseSubmit submitClose(CloseMode mode, const std::shared_ptr<CloseReceipt>& receipt,
                            bool sealWrites = false);
    bool suppressCloseRetry(const std::shared_ptr<CloseReceipt>& receipt);
    bool releaseCloseSeal(const std::shared_ptr<CloseReceipt>& receipt);
    bool commitSealedClose(const std::shared_ptr<CloseReceipt>& receipt, const FailureCloseOwner& owner,
                           std::uint64_t operation, std::uint64_t effect, bool warningActive);
    // The owner must not destroy this coordinator until a deferred capture has returned.
    void shutdown();

private:
    struct Request
    {
        bool done = false;
        bool cancelled = false;
        CloseResult result;
        std::optional<CaptureGate::Reservation> reservation;
    };
    std::shared_ptr<Request> makeRequest(CaptureGate::ReserveFailure* failure = nullptr);
    const char* reservationError(CaptureGate::ReserveFailure failure) const noexcept;
    void timerCallback() override;
    void finish(const std::shared_ptr<Request>& request, const std::string& error,
                const std::string& message = "plugin state save failed", bool fromWriter = false);
    juce::AudioProcessor& plugin_;
    PluginRender& render_;
    juce::File file_;
    StateWriter writeState_;
    PlaybackRuntime* playback_ = nullptr;
    CaptureGate* captureGate_ = nullptr;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::shared_ptr<Request> request_;
    std::function<void(const std::string&, const std::string&)> onClose_;
    std::shared_ptr<CloseReceipt> closeReceipt_;
    std::shared_ptr<CloseReceipt> sealedReceipt_;
    bool closeSealCommitted_ = false;
    std::string unreportedCode_, unreportedMessage_;
    bool recoveryRequired_ = false;
    std::string recoveryMessage_;
    std::shared_ptr<const CloseResult> shutdownRecovery_;
    bool closing_ = false;
    bool terminal_ = false;
    bool closeWithoutNewSave_ = false;
    bool captureFailurePending_ = false;
    bool captureInProgress_ = false, shutdownDeferred_ = false;
    std::thread writer_;
    std::atomic<bool> writeDone_{false};
    bool writeResultPending_ = false;
    PluginStateWriteResult writeResult_{false};
    std::string shutdownUnavailable_ = "PluginStateUnavailable";
    std::string shutdownWriteError_ = "PluginStateError";
    std::string shutdownMessage_ = "plugin state save failed";
};
}
