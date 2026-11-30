#pragma once
#include "plugin_render.h"

namespace humming
{
juce::File pluginStateRecoveryPath(const juce::File& file);
bool pluginStateRecoveryClear(const juce::File& file, unsigned long& error);
bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file);
bool capturePluginState(juce::AudioProcessor& plugin, const PluginRender& render,
                        juce::MemoryBlock& state);
bool writePluginState(const juce::MemoryBlock& state, const juce::File& file);
bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render);
}
