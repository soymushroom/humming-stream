#include "plugin_state.h"
#include "recovery_intent.h"
#define NOMINMAX
#include <windows.h>
#include <climits>
#include <cstring>

namespace humming
{
juce::File pluginStateRecoveryPath(const juce::File& file)
{
    return file.getSiblingFile(file.getFileName() + ".humming-stream.recovery");
}

bool pluginStateRecoveryClear(const juce::File& file, unsigned long& error)
{
    const auto path = pluginStateRecoveryPath(file);
    if (GetFileAttributesW(path.getFullPathName().toWideCharPointer()) != INVALID_FILE_ATTRIBUTES)
    {
        error = ERROR_SUCCESS;
        return false;
    }
    error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

juce::String pluginStateRecoveryMessage(const juce::File& file, unsigned long error)
{
    const auto status = error == ERROR_SUCCESS ? juce::String("exists")
        : "could not be inspected (Windows error " + juce::String(static_cast<juce::int64>(error)) + ")";
    const auto paths = recoveryPathsForTarget(std::filesystem::path(file.getFullPathName().toWideCharPointer()));
    return "Recovery path " + pluginStateRecoveryPath(file).getFullPathName() + ": " + status + "\n" +
           juce::String(describeRecoveryPaths(inspectRecoveryPaths(paths)).c_str());
}

bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file)
{
    unsigned long recoveryError = 0;
    if (!pluginStateRecoveryClear(file, recoveryError)) return false;
    if (!file.exists()) return true;
    juce::MemoryBlock state;
    if (!file.existsAsFile() || file.getSize() > INT_MAX || !file.loadFileAsData(state) ||
        state.getSize() > INT_MAX) return false;
    plugin.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    return true;
}
bool capturePluginState(juce::AudioProcessor& plugin, const PluginRender& render,
                        juce::MemoryBlock& state)
{
    if (!render.suspended()) return false;
    plugin.getStateInformation(state);
    return state.getSize() <= INT_MAX;
}

PluginStateWriteResult writePluginState(const juce::MemoryBlock& state, const juce::File& file)
{
    unsigned long recoveryError = 0;
    if (!pluginStateRecoveryClear(file, recoveryError))
        return {false, "PluginStateRecoveryRequired", pluginStateRecoveryMessage(file, recoveryError).toStdString()};
    if (state.getSize() > INT_MAX) return false;
    std::vector<unsigned char> bytes(state.getSize());
    if (!bytes.empty()) std::memcpy(bytes.data(), state.getData(), bytes.size());
    const auto result = writeRecoveryTransaction(
        std::filesystem::path(file.getFullPathName().toWideCharPointer()), bytes);
    if (result.outcome == RecoveryWriteOutcome::saved) return true;
    if (result.outcome == RecoveryWriteOutcome::failed) return false;
    return {false, "PluginStateRecoveryRequired",
            juce::String(describeRecoveryWriteResult(result).c_str()).toStdString()};
}

bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render)
{
    juce::MemoryBlock state;
    return capturePluginState(plugin, render, state) && writePluginState(state, file);
}
}
