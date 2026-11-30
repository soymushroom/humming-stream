#include "plugin_state.h"
#include <climits>

namespace humming
{
bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file)
{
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

bool writePluginState(const juce::MemoryBlock& state, const juce::File& file)
{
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
