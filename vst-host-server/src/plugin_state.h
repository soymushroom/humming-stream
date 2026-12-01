#pragma once
#include "plugin_render.h"
#include <string>
#include <utility>

namespace humming
{
struct PluginStateWriteResult
{
    PluginStateWriteResult(bool ok) : success(ok) {}
    PluginStateWriteResult(bool ok, std::string errorCode, std::string errorMessage)
        : success(ok), code(std::move(errorCode)), message(std::move(errorMessage)) {}
    explicit operator bool() const { return success; }
    bool success;
    std::string code;
    std::string message;
};
juce::File pluginStateRecoveryPath(const juce::File& file);
bool pluginStateRecoveryClear(const juce::File& file, unsigned long& error);
juce::String pluginStateRecoveryMessage(const juce::File& file, unsigned long error);
bool validVst3HostStateFile(const juce::File& file);
bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file);
bool capturePluginState(juce::AudioProcessor& plugin, const PluginRender& render,
                        juce::MemoryBlock& state);
// The caller must hold the cooperative lock for the state file.
PluginStateWriteResult writePluginState(const juce::MemoryBlock& state, const juce::File& file);
PluginStateWriteResult writeVst3HostState(const juce::MemoryBlock& state, const juce::File& file);
bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render);
}
