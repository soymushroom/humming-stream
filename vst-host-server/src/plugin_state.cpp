#include "plugin_state.h"
#define NOMINMAX
#include <windows.h>
#include <climits>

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
    return "Preserve and inspect recovery path " + pluginStateRecoveryPath(file).getFullPathName() +
           " for " + file.getFullPathName() + ": " + status;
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
    juce::TemporaryFile temporary(file, juce::TemporaryFile::useHiddenFile);
    {
        juce::FileOutputStream stream(temporary.getFile());
        if (!stream.openedOk() || (state.getSize() && !stream.write(state.getData(), state.getSize())))
            return false;
        stream.flush();
        if (stream.getStatus().failed()) return false;
    }
    if (temporary.getFile().getSize() != static_cast<juce::int64>(state.getSize())) return false;
    return temporary.overwriteTargetFileWithTemporary();
}

bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render)
{
    juce::MemoryBlock state;
    return capturePluginState(plugin, render, state) && writePluginState(state, file);
}
}
