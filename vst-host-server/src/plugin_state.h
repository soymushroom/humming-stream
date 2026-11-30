#pragma once
#include "plugin_render.h"

namespace humming
{
bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file);
bool capturePluginState(juce::AudioProcessor& plugin, const PluginRender& render,
                        juce::MemoryBlock& state);
bool writePluginState(const juce::MemoryBlock& state, const juce::File& file);
bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render);
}
