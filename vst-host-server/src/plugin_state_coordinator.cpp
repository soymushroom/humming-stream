#include "plugin_state_coordinator.h"
#include "score_types.h"
#include <chrono>

namespace humming
{
PluginStateCoordinator::PluginStateCoordinator(juce::AudioProcessor& plugin, PluginRender& render,
                                               juce::File file, StateWriter writer)
    : plugin_(plugin), render_(render), file_(std::move(file)), writeState_(std::move(writer))
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    startTimer(10);
}
PluginStateCoordinator::~PluginStateCoordinator() { shutdown(); }

bool PluginStateCoordinator::busy() const
{
    std::lock_guard lock(mutex_);
    return static_cast<bool>(request_);
}

void PluginStateCoordinator::save()
{
    if (juce::MessageManager::getInstance()->isThisTheMessageThread())
        throw ScoreError("PluginStateError", "save cannot wait on the message thread");
    std::unique_lock lock(mutex_);
    if (closing_) throw ScoreError("PluginStateUnavailable", "plugin host is closing");
    if (request_) throw ScoreError("PluginStateBusy", "another state save is in progress");
    auto request = std::make_shared<Request>();
    request_ = request;
    if (!changed_.wait_for(lock, std::chrono::seconds(15), [&] { return request->done; }))
    {
        request->cancelled = true;
        throw ScoreError("PluginStateTimeout", "state save timed out; its outcome may be unknown");
    }
    if (!request->error.empty()) throw ScoreError(request->error, request->message);
}

void PluginStateCoordinator::saveAndClose(std::function<void(const std::string&, const std::string&)> completion)
{
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    std::lock_guard lock(mutex_);
    if (closing_) return;
    closing_ = true;
    onClose_ = std::move(completion);
    if (!request_) request_ = std::make_shared<Request>();
}

void PluginStateCoordinator::shutdown()
{
    stopTimer();
    const bool wasWriting = writer_.joinable();
    if (wasWriting) writer_.join();
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        if (request_)
        {
            request_->error = wasWriting
                ? (writeResult_.success ? "" : (writeResult_.code.empty() ? "PluginStateError" : writeResult_.code))
                : "PluginStateUnavailable";
            request_->message = wasWriting && !writeResult_.message.empty()
                ? writeResult_.message : "plugin state save failed";
            request_->done = true;
            request_.reset();
            changed_.notify_all();
        }
        onClose_ = {};
    }
    render_.resume();
}

void PluginStateCoordinator::finish(const std::shared_ptr<Request>& request, const std::string& error,
                                    const std::string& message)
{
    std::function<void(const std::string&, const std::string&)> completion;
    {
        std::lock_guard lock(mutex_);
        request->error = error;
        request->message = message;
        request->done = true;
        request_.reset();
        if (closing_ && onClose_)
        {
            if (request->cancelled && error != "PluginStateRecoveryRequired")
                request_ = std::make_shared<Request>();
            else
            {
                completion = std::move(onClose_);
                if (!error.empty()) closing_ = false;
            }
        }
        changed_.notify_all();
    }
    render_.resume();
    if (completion) completion(error, message);
}

void PluginStateCoordinator::timerCallback()
{
    std::shared_ptr<Request> request;
    bool cancelled = false;
    {
        std::lock_guard lock(mutex_);
        request = request_;
        if (request) cancelled = request->cancelled;
    }
    if (!request) return;
    if (writer_.joinable())
    {
        if (!writeDone_.load(std::memory_order_acquire)) return;
        writer_.join();
        finish(request, writeResult_.success ? "" : (writeResult_.code.empty() ? "PluginStateError" : writeResult_.code),
               writeResult_.message.empty() ? "plugin state save failed" : writeResult_.message);
        return;
    }
    if (render_.failed()) { finish(request, "PluginStateUnavailable"); return; }
    if (cancelled) { finish(request, "PluginStateTimeout"); return; }
    render_.requestSuspend();
    if (!render_.suspended()) return;
    juce::MemoryBlock state;
    try
    {
        if (!capturePluginState(plugin_, render_, state))
        {
            finish(request, "PluginStateError");
            return;
        }
        render_.resume();
        writeDone_.store(false, std::memory_order_relaxed);
        writeResult_ = PluginStateWriteResult(false);
        writer_ = std::thread([this, state = std::move(state)] {
            try { writeResult_ = writeState_(state, file_); }
            catch (...) {}
            writeDone_.store(true, std::memory_order_release);
        });
    }
    catch (...) { finish(request, "PluginStateError"); }
}
}
