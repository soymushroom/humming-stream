#include "plugin_state_coordinator.h"
#include "score_types.h"
#include <chrono>

namespace humming
{
PluginStateCoordinator::PluginStateCoordinator(juce::AudioProcessor& plugin, PluginRender& render, juce::File file)
    : plugin_(plugin), render_(render), file_(std::move(file))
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
    if (!request->error.empty()) throw ScoreError(request->error, "plugin state save failed");
}

void PluginStateCoordinator::saveAndClose(std::function<void(bool)> completion)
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
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        if (request_)
        {
            request_->error = "PluginStateUnavailable";
            request_->done = true;
            request_.reset();
            changed_.notify_all();
        }
        onClose_ = {};
    }
    render_.resume();
}

void PluginStateCoordinator::finish(const std::shared_ptr<Request>& request, const std::string& error)
{
    std::function<void(bool)> completion;
    {
        std::lock_guard lock(mutex_);
        request->error = error;
        request->done = true;
        request_.reset();
        if (closing_ && onClose_)
        {
            if (request->cancelled)
                request_ = std::make_shared<Request>();
            else
                completion = std::move(onClose_);
        }
        changed_.notify_all();
    }
    render_.resume();
    if (completion) completion(error.empty());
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
    if (render_.failed()) { finish(request, "PluginStateUnavailable"); return; }
    if (cancelled) { finish(request, "PluginStateTimeout"); return; }
    render_.requestSuspend();
    if (!render_.suspended()) return;
    bool saved = false;
    try { saved = savePluginState(plugin_, file_, render_); }
    catch (...) { saved = false; }
    finish(request, saved ? "" : "PluginStateError");
}
}
