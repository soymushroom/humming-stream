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
bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render)
{
    if (!render.suspended()) return false;
    juce::MemoryBlock state;
    plugin.getStateInformation(state);
    return file.replaceWithData(state.getData(), state.getSize());
}
}
