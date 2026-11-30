#include "plugin_silence.h"

#include <limits>

using namespace humming;

bool testPluginSilence()
{
    PluginSilence silence;
    juce::AudioBuffer<float> audio(3, 512);
    audio.clear();
    const auto observe = [&](const juce::AudioBuffer<float>& block, int channels, bool midi) {
        silence.observe(block, channels, midi, silence.beginBlock());
    };
    for (int i = 0; i < 93; ++i) observe(audio, 3, false);
    if (silence.silent()) return false;
    observe(audio, 3, false);
    if (!silence.silent()) return false;
    audio.setSample(2, 511, 0.01f);
    observe(audio, 3, false);
    if (silence.silent()) return false;
    audio.clear();
    for (int i = 0; i < 93; ++i) observe(audio, 3, false);
    if (silence.silent()) return false;
    observe(audio, 3, false);
    if (!silence.silent()) return false;
    audio.setSample(1, 0, std::numeric_limits<float>::quiet_NaN());
    observe(audio, 3, false);
    if (silence.silent()) return false;
    audio.clear();
    for (int i = 0; i < 94; ++i) observe(audio, 3, false);
    audio.setSample(0, 0, std::numeric_limits<float>::infinity());
    observe(audio, 3, false);
    if (silence.silent()) return false;
    audio.clear();
    for (int i = 0; i < 94; ++i) observe(audio, 3, false);
    observe(audio, 3, true);
    if (silence.silent()) return false;
    for (int i = 0; i < 94; ++i) observe(audio, 3, false);
    silence.invalidate();
    if (silence.silent()) return false;
    const auto stale = silence.beginBlock();
    silence.invalidate();
    silence.observe(audio, 3, false, stale);
    for (int i = 0; i < 93; ++i) observe(audio, 3, false);
    if (silence.silent()) return false;
    observe(audio, 3, false);
    if (!silence.silent()) return false;
    for (int i = 0; i < 94; ++i) observe(audio, 0, false);
    if (silence.silent()) return false;
    for (int i = 0; i < 94; ++i) observe(audio, 4, false);
    if (silence.silent()) return false;
    juce::AudioBuffer<float> shortBlock(2, 511);
    shortBlock.clear();
    for (int i = 0; i < 94; ++i) observe(shortBlock, 2, false);
    return !silence.silent();
}
