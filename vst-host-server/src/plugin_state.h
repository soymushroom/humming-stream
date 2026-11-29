#pragma once
#include "plugin_render.h"

namespace humming
{
bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file);
bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render);
}
