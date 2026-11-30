#pragma once

#include "plugin_state.h"
#include "plugin_state_service.h"
#include <condition_variable>
#include <functional>
#include <mutex>

namespace humming
{
// Construct and destroy on the JUCE message thread. Adapter calls never access
// the processor; a timer acquires the render fence without blocking that loop.
class PluginStateCoordinator final : public PluginStateService, private juce::Timer
{
public:
    using StateWriter = std::function<PluginStateWriteResult(const juce::MemoryBlock&, const juce::File&)>;
    PluginStateCoordinator(juce::AudioProcessor& plugin, PluginRender& render, juce::File file,
                           StateWriter writer = writePluginState);
    ~PluginStateCoordinator() override;
    void save() override;
    bool busy() const;
    void saveAndClose(std::function<void(const std::string&, const std::string&)> completion);
    void shutdown();

private:
    struct Request
    {
        bool done = false;
        bool cancelled = false;
        std::string error;
        std::string message;
    };
    void timerCallback() override;
    void finish(const std::shared_ptr<Request>& request, const std::string& error,
                const std::string& message = "plugin state save failed");
    juce::AudioProcessor& plugin_;
    PluginRender& render_;
    juce::File file_;
    StateWriter writeState_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::shared_ptr<Request> request_;
    std::function<void(const std::string&, const std::string&)> onClose_;
    bool closing_ = false;
    std::thread writer_;
    std::atomic<bool> writeDone_{false};
    PluginStateWriteResult writeResult_{false};
};
}
