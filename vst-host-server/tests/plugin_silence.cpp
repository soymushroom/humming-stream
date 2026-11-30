#include "plugin_silence.h"

#include <limits>

using namespace humming;

bool testPluginSilence()
{
    PluginSilence silence;
    juce::AudioBuffer<float> audio(3, 512);
    audio.clear();
    for (int i = 0; i < 93; ++i) silence.observe(audio, 3, false);
    if (silence.silent()) return false;
    silence.observe(audio, 3, false);
    if (!silence.silent()) return false;
    audio.setSample(2, 511, 0.01f);
    silence.observe(audio, 3, false);
    if (silence.silent()) return false;
    audio.clear();
    for (int i = 0; i < 93; ++i) silence.observe(audio, 3, false);
    if (silence.silent()) return false;
    silence.observe(audio, 3, false);
    if (!silence.silent()) return false;
    audio.setSample(1, 0, std::numeric_limits<float>::quiet_NaN());
    silence.observe(audio, 3, false);
    if (silence.silent()) return false;
    audio.clear();
    for (int i = 0; i < 94; ++i) silence.observe(audio, 3, false);
    audio.setSample(0, 0, std::numeric_limits<float>::infinity());
    silence.observe(audio, 3, false);
    if (silence.silent()) return false;
    audio.clear();
    for (int i = 0; i < 94; ++i) silence.observe(audio, 3, false);
    silence.observe(audio, 3, true);
    if (silence.silent()) return false;
    for (int i = 0; i < 94; ++i) silence.observe(audio, 3, false);
    silence.invalidate();
    if (silence.silent()) return false;
    for (int i = 0; i < 94; ++i) silence.observe(audio, 0, false);
    if (silence.silent()) return false;
    for (int i = 0; i < 94; ++i) silence.observe(audio, 4, false);
    if (silence.silent()) return false;
    juce::AudioBuffer<float> shortBlock(2, 511);
    shortBlock.clear();
    for (int i = 0; i < 94; ++i) silence.observe(shortBlock, 2, false);
    return !silence.silent();
}
