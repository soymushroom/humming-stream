#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

namespace humming
{
// Invoked on the render thread; implementations must never block or retain audio.
class RenderObserver
{
public:
    virtual ~RenderObserver() = default;
    virtual void rendered(const juce::AudioBuffer<float>& audio) noexcept = 0;
};
}
