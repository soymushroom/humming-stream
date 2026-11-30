#pragma once

#include <juce_core/juce_core.h>

namespace humming
{
class PluginStateLock
{
public:
    explicit PluginStateLock(const juce::File& stateFile);
    ~PluginStateLock();
    PluginStateLock(const PluginStateLock&) = delete;
    PluginStateLock& operator=(const PluginStateLock&) = delete;

private:
    void* handle_ = nullptr;
};
}
