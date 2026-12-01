#include "plugin_state_coordinator.h"
#include "close_quit_commit.h"
#include "score_types.h"
#include <chrono>
#include <stdexcept>
#include <type_traits>

namespace humming
{
#ifdef HUMMING_STATE_TESTING
static std::function<void()> recoveryFinishHook;
static std::function<void()> writerFinishHook, finishCommitHook;
static std::function<void()> resultExceptionHook;
void setRecoveryFinishHookForTest(std::function<void()> hook) { recoveryFinishHook = std::move(hook); }
void setWriterFinishHookForTest(std::function<void()> hook) { writerFinishHook = std::move(hook); }
void setFinishCommitHookForTest(std::function<void()> hook) { finishCommitHook = std::move(hook); }
void setResultExceptionHookForTest(std::function<void()> hook) { resultExceptionHook = std::move(hook); }
#endif
static_assert(std::is_nothrow_move_assignable_v<PluginStateWriteResult>);
static_assert(std::is_nothrow_move_assignable_v<CloseResult>);
PluginStateCoordinator::PluginStateCoordinator(juce::AudioProcessor& plugin, PluginRender& render,
                                               juce::File file, StateWriter writer,
                                               PlaybackRuntime* playback, CaptureGate* captureGate)
    : plugin_(plugin), render_(render), file_(std::move(file)), writeState_(std::move(writer)),
      playback_(playback), captureGate_(captureGate)
{
    if ((playback_ == nullptr) != (captureGate_ == nullptr) ||
        (playback_ && (playback_->captureGate() != captureGate_ || !render_.usesPlayback(playback_))))
        throw std::invalid_argument("capture gate, playback and renderer must match");
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    startTimer(10);
}
PluginStateCoordinator::~PluginStateCoordinator()
{
    jassert(!captureInProgress_);
    shutdown();
}

std::shared_ptr<PluginStateCoordinator::Request> PluginStateCoordinator::makeRequest(CaptureGate::ReserveFailure* failure)
{
    auto request = std::make_shared<Request>();
    if (captureGate_)
    {
        auto reservation = captureGate_->tryReserve(failure);
        if (!reservation) return {};
        request->reservation.emplace(std::move(*reservation));
    }
    return request;
}

const char* PluginStateCoordinator::reservationError(CaptureGate::ReserveFailure failure) const noexcept
{
    if (failure != CaptureGate::ReserveFailure::stopBarrier) return "PluginStateBusy";
    switch (playback_->stopSaveRejection())
    {
        case SaveReadiness::unavailable: return "PluginStateUnavailable";
        case SaveReadiness::notStopped: return "PluginStateNotStopped";
        default: return "PluginStateNotSilent";
    }
}

bool PluginStateCoordinator::busy() const
{
    std::lock_guard lock(mutex_);
    return static_cast<bool>(request_);
}

CaptureStatus PluginStateCoordinator::status() const
{
    std::lock_guard lock(mutex_);
    if (recoveryRequired_) return CaptureStatus::recoveryRequired;
    if (request_) return CaptureStatus::busy;
    if (closing_ || terminal_ || sealedReceipt_) return CaptureStatus::unavailable;
    return CaptureStatus::available;
}

void PluginStateCoordinator::save()
{
    if (juce::MessageManager::getInstance()->isThisTheMessageThread())
        throw ScoreError("PluginStateError", "save cannot wait on the message thread");
    std::unique_lock lock(mutex_);
    if (recoveryRequired_) throw ScoreError("PluginStateRecoveryRequired",
                                            shutdownRecovery_ ? shutdownRecovery_->message : recoveryMessage_);
    if (closing_ || sealedReceipt_) throw ScoreError("PluginStateUnavailable", "plugin host is closing");
    if (terminal_) throw ScoreError("PluginStateUnavailable", "plugin host is closing");
    if (request_) throw ScoreError("PluginStateBusy", "another state save is in progress");
    CaptureGate::ReserveFailure failure{};
    auto request = makeRequest(&failure);
    if (!request) throw ScoreError(reservationError(failure), "plugin state capture or stop is in progress");
    request_ = request;
    if (!changed_.wait_for(lock, std::chrono::seconds(15), [&] { return request->done; }))
    {
        request->cancelled = true;
        throw ScoreError("PluginStateTimeout", "state save timed out; its outcome may be unknown");
    }
    if (!request->result.code.empty())
    {
#ifdef HUMMING_STATE_TESTING
        if (resultExceptionHook) resultExceptionHook();
#endif
        throw ScoreError(request->result.code, request->result.message);
    }
}

void PluginStateCoordinator::saveAndClose(std::function<void(const std::string&, const std::string&)> completion)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::string code, message;
    {
        std::lock_guard lock(mutex_);
        if (closing_ || terminal_ || sealedReceipt_) return;
        if (recoveryRequired_ && !request_)
        {
            code = "PluginStateRecoveryRequired";
            message = shutdownRecovery_ ? shutdownRecovery_->message : recoveryMessage_;
            unreportedCode_.clear();
            unreportedMessage_.clear();
        }
        else
        {
            CaptureGate::ReserveFailure failure{};
            auto next = request_ ? request_ : makeRequest(&failure);
            if (next)
            {
                closing_ = true;
                closeWithoutNewSave_ = recoveryRequired_;
                onClose_ = std::move(completion);
                request_ = std::move(next);
                return;
            }
            code = reservationError(failure);
            message = "plugin state capture or stop is in progress";
        }
    }
    completion(code, message);
}

bool PluginStateCoordinator::finishPendingAndClose(
    std::function<void(const std::string&, const std::string&)> completion, bool terminal)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::string code, message;
    {
        std::lock_guard lock(mutex_);
        if (sealedReceipt_) return false;
        if (closeReceipt_)
        {
            if (onClose_) return false;
            terminal_ |= terminal;
            closeWithoutNewSave_ = true;
            onClose_ = std::move(completion);
            return true;
        }
        terminal_ |= terminal;
        closing_ = true;
        closeWithoutNewSave_ = true;
        if (request_)
        {
            onClose_ = std::move(completion);
            return true;
        }
        closing_ = false;
        code = recoveryRequired_ ? "PluginStateRecoveryRequired" : std::move(unreportedCode_);
        message = recoveryRequired_ ? (shutdownRecovery_ ? shutdownRecovery_->message : recoveryMessage_)
                                    : std::move(unreportedMessage_);
        unreportedCode_.clear();
        unreportedMessage_.clear();
    }
    completion(code, message);
    return true;
}

CloseSubmit PluginStateCoordinator::submitClose(CloseMode mode, const std::shared_ptr<CloseReceipt>& receipt,
                                               bool sealWrites)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::lock_guard lock(mutex_);
    if (!receipt || receipt->claimed_ || closing_ || sealedReceipt_) return CloseSubmit::busy;

    bool immediate = terminal_ || (recoveryRequired_ && !request_) ||
                           (mode == CloseMode::finishPendingOnly && !request_);
    auto next = request_;
    CaptureGate::ReserveFailure failure{};
    const bool gateBusy = !immediate && !next && !(next = makeRequest(&failure));
    immediate |= gateBusy;
    if (immediate)
    {
        CloseResult result;
        if (recoveryRequired_) result = {"PluginStateRecoveryRequired",
                                        shutdownRecovery_ ? shutdownRecovery_->message : recoveryMessage_};
        else if (terminal_) result = {"PluginStateUnavailable", "plugin host is closing"};
        else if (gateBusy) result = {reservationError(failure), "plugin state capture or stop is in progress"};
        else result = {unreportedCode_, unreportedMessage_};
#ifdef HUMMING_STATE_TESTING
        if (finishCommitHook) finishCommitHook();
#endif
        receipt->result_ = std::move(result);
        receipt->claimed_ = true;
        receipt->ready_ = true;
        if (sealWrites) sealedReceipt_ = receipt;
        if (!terminal_) { unreportedCode_.clear(); unreportedMessage_.clear(); }
        return CloseSubmit::accepted;
    }

#ifdef HUMMING_STATE_TESTING
    if (finishCommitHook) finishCommitHook();
#endif
    receipt->claimed_ = true;
    if (sealWrites) sealedReceipt_ = receipt;
    closeReceipt_ = receipt;
    request_ = std::move(next);
    closing_ = true;
    closeWithoutNewSave_ = mode == CloseMode::finishPendingOnly || recoveryRequired_;
    return CloseSubmit::accepted;
}

bool PluginStateCoordinator::suppressCloseRetry(const std::shared_ptr<CloseReceipt>& receipt)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::lock_guard lock(mutex_);
    if (!receipt || !closing_ || receipt != closeReceipt_) return false;
    closeWithoutNewSave_ = true;
    return true;
}

bool PluginStateCoordinator::releaseCloseSeal(const std::shared_ptr<CloseReceipt>& receipt)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::lock_guard lock(mutex_);
    if (!receipt || receipt != sealedReceipt_ || closeSealCommitted_ || !receipt->ready_) return false;
    sealedReceipt_.reset();
    return true;
}

bool PluginStateCoordinator::commitSealedClose(const std::shared_ptr<CloseReceipt>& receipt,
                                               const FailureCloseOwner& owner, std::uint64_t operation,
                                               std::uint64_t effect, bool warningActive)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::lock_guard lock(mutex_);
    if (!receipt || receipt != sealedReceipt_ || closeSealCommitted_ || !receipt->ready_ ||
        !receipt->result().code.empty() || request_ || recoveryRequired_ ||
        !owner.appliedResultIs(&receipt->result()))
        return false;
    if (!commitCloseQuit(owner, render_.failureQuitGate(), operation, effect, warningActive)) return false;
    closeSealCommitted_ = true;
    return true;
}

void PluginStateCoordinator::shutdown()
{
    stopTimer();
    if (captureInProgress_) { shutdownDeferred_ = true; return; }
    const bool wasWriting = writer_.joinable();
    if (wasWriting) writer_.join();
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        if (request_)
        {
            request_->reservation.reset();
            const bool resultKnown = wasWriting || writeResultPending_;
            if (!resultKnown && captureFailurePending_) request_->result.code.swap(shutdownWriteError_);
            else if (!resultKnown) request_->result.code.swap(shutdownUnavailable_);
            else if (writeResult_.success) request_->result.code.clear();
            else if (writeResult_.code.empty()) request_->result.code.swap(shutdownWriteError_);
            else request_->result.code.swap(writeResult_.code);
            if (recoveryRequired_) request_->result.message.swap(recoveryMessage_);
            else if (resultKnown && !writeResult_.message.empty()) request_->result.message.swap(writeResult_.message);
            else request_->result.message.swap(shutdownMessage_);
            const auto result = std::shared_ptr<const CloseResult>(request_, &request_->result);
            if (request_->result.code == "PluginStateRecoveryRequired")
            {
                recoveryRequired_ = true;
                shutdownRecovery_ = result;
            }
            if (closeReceipt_)
            {
                if (closeWithoutNewSave_ && request_->result.code.empty() && !unreportedCode_.empty())
                {
                    closeReceipt_->result_.code.swap(unreportedCode_);
                    closeReceipt_->result_.message.swap(unreportedMessage_);
                }
                else closeReceipt_->sharedResult_ = result;
                closeReceipt_->ready_ = true;
                closeReceipt_.reset();
            }
            request_->done = true;
            request_.reset();
            changed_.notify_all();
        }
        onClose_ = {};
    }
    render_.resume();
}

void PluginStateCoordinator::finish(const std::shared_ptr<Request>& request, const std::string& error,
                                    const std::string& message, bool fromWriter)
{
    render_.resume();
    request->reservation.reset();
    std::function<void(const std::string&, const std::string&)> completion;
    std::string closeError = error, closeMessage = message;
    std::string requestError = error, requestMessage = message;
    {
        std::lock_guard lock(mutex_);
        const bool hasClose = closing_ && (onClose_ || closeReceipt_);
        bool retryClose = hasClose && request->cancelled &&
                          !closeWithoutNewSave_ && error != "PluginStateRecoveryRequired";
        std::shared_ptr<Request> nextRequest;
        if (retryClose)
        {
            CaptureGate::ReserveFailure failure{};
            nextRequest = makeRequest(&failure);
            if (!nextRequest)
            {
                retryClose = false;
                closeError = reservationError(failure);
                closeMessage = "plugin state capture or stop is in progress";
            }
        }
        const bool completeClose = hasClose && !retryClose;
        if (completeClose && !recoveryRequired_ && closeWithoutNewSave_ &&
            !unreportedCode_.empty() && closeError.empty())
        {
            closeError = unreportedCode_;
            closeMessage = unreportedMessage_;
        }
        const bool noCloseCallback = !hasClose;
        const bool retainError = noCloseCallback && !error.empty() && error != "PluginStateUnavailable" &&
                                 error != "PluginStateTimeout" && error != "PluginStateRecoveryRequired";
        std::string nextUnreportedCode, nextUnreportedMessage;
        if (retainError) { nextUnreportedCode = error; nextUnreportedMessage = message; }
        CloseResult receiptResult;
        if (completeClose && closeReceipt_) receiptResult = {closeError, closeMessage};
#ifdef HUMMING_STATE_TESTING
        if (finishCommitHook) finishCommitHook();
#endif
        request->result.code.swap(requestError);
        request->result.message.swap(requestMessage);
        request->done = true;
        request_ = std::move(nextRequest);
        if (completeClose)
        {
            if (closeReceipt_)
            {
                closeReceipt_->result_ = std::move(receiptResult);
                closeReceipt_->ready_ = true;
                closeReceipt_.reset();
            }
            completion = std::move(onClose_);
            unreportedCode_.clear();
            unreportedMessage_.clear();
            closing_ = false;
        }
        else if (retainError)
        {
            unreportedCode_.swap(nextUnreportedCode);
            unreportedMessage_.swap(nextUnreportedMessage);
        }
        else if (noCloseCallback && error.empty())
        {
            unreportedCode_.clear();
            unreportedMessage_.clear();
        }
        if (fromWriter) writeResultPending_ = false;
        captureFailurePending_ = false;
        changed_.notify_all();
    }
    if (completion) completion(closeError, closeMessage);
}

void PluginStateCoordinator::timerCallback()
{
    if (captureInProgress_) return;
    std::shared_ptr<Request> request;
    bool cancelled = false;
    bool recoveryRequired = false;
    bool resultPending = false;
    {
        std::lock_guard lock(mutex_);
        request = request_;
        if (request) cancelled = request->cancelled;
        recoveryRequired = recoveryRequired_;
        resultPending = writeResultPending_;
    }
    if (!request) return;
    if (writer_.joinable())
    {
        if (!writeDone_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard lock(mutex_);
            writeResultPending_ = true;
            resultPending = true;
            if (!writeResult_.success && writeResult_.code == "PluginStateRecoveryRequired")
            {
                recoveryRequired_ = true;
                recoveryMessage_.swap(writeResult_.message);
                recoveryRequired = true;
            }
        }
        writer_.join();
    }
    if (resultPending)
    {
        try {
#ifdef HUMMING_STATE_TESTING
            if (writerFinishHook) writerFinishHook();
            if (recoveryRequired && recoveryFinishHook) recoveryFinishHook();
#endif
            const auto code = writeResult_.success ? "" :
                (writeResult_.code.empty() ? "PluginStateError" : writeResult_.code);
            const auto& message = recoveryRequired ? recoveryMessage_ : writeResult_.message;
            finish(request, code, message.empty() ? "plugin state save failed" : message, true);
        }
        catch (...) {}
        return;
    }
    const auto finishSafely = [&](const char* code) {
        try { finish(request, code); }
        catch (...) {}
    };
    if (captureFailurePending_) { finishSafely("PluginStateError"); return; }
    if (render_.failed()) { finishSafely("PluginStateUnavailable"); return; }
    if (cancelled) { finishSafely("PluginStateTimeout"); return; }
    if (request->reservation)
    {
        if (request->reservation->cancelled())
        { finishSafely(reservationError(CaptureGate::ReserveFailure::stopBarrier)); return; }
        if (!request->reservation->quiescent()) return;
        const auto readiness = playback_->saveReadiness(false);
        if (readiness == SaveReadiness::unavailable) { finishSafely("PluginStateUnavailable"); return; }
        if (readiness == SaveReadiness::notStopped) { finishSafely("PluginStateNotStopped"); return; }
        if (readiness != SaveReadiness::ready || !render_.observedSilent())
        {
            finishSafely("PluginStateNotSilent");
            return;
        }
    }
    render_.requestSuspend();
    if (!render_.suspended()) return;
    if (request->reservation)
    {
        if (request->reservation->cancelled())
        { finishSafely(reservationError(CaptureGate::ReserveFailure::stopBarrier)); return; }
        const auto readiness = playback_->saveReadiness();
        if (readiness == SaveReadiness::unavailable) { finishSafely("PluginStateUnavailable"); return; }
        if (readiness == SaveReadiness::notStopped) { finishSafely("PluginStateNotStopped"); return; }
        if (readiness != SaveReadiness::ready || !render_.observedSilent())
        {
            finishSafely("PluginStateNotSilent");
            return;
        }
        if (!request->reservation->tryBeginCapture())
        { finishSafely(reservationError(CaptureGate::ReserveFailure::stopBarrier)); return; }
        if (render_.failed()) { finishSafely("PluginStateUnavailable"); return; }
        if (!render_.observedSilent()) { finishSafely("PluginStateNotSilent"); return; }
    }
    juce::MemoryBlock state;
    bool captured = false;
    captureInProgress_ = true;
    try { captured = capturePluginState(plugin_, render_, state); }
    catch (...) {}
    captureInProgress_ = false;
    if (shutdownDeferred_)
    {
        shutdownDeferred_ = false;
        shutdown();
        return;
    }
    if (captured && request->reservation && !render_.observedSilent())
    {
        finishSafely("PluginStateNotSilent");
        return;
    }
    try
    {
        if (!captured)
        {
            captureFailurePending_ = true;
        }
        else
        {
            render_.resume();
            request->reservation.reset();
            writeDone_.store(false, std::memory_order_relaxed);
            writeResult_ = PluginStateWriteResult(false);
            PluginStateWriteResult unknownOutcome{
                false, "PluginStateRecoveryRequired",
                "state writer failed with an unknown outcome; preserve and inspect target " +
                file_.getFullPathName().toStdString() + " and recovery path " +
                pluginStateRecoveryPath(file_).getFullPathName().toStdString() +
                " before restarting"};
            writer_ = std::thread([this, state = std::move(state), unknown = std::move(unknownOutcome)]() mutable {
                try { writeResult_ = writeState_(state, file_); }
                catch (...) { writeResult_ = std::move(unknown); }
                writeDone_.store(true, std::memory_order_release);
            });
        }
    }
    catch (...) { captureFailurePending_ = true; }
    if (captureFailurePending_) finishSafely("PluginStateError");
}
}
