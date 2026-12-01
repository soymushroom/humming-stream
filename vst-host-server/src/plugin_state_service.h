#pragma once

namespace humming
{
class PluginStateService
{
public:
    virtual ~PluginStateService() = default;
    // Called on an adapter thread, never the JUCE message or render thread.
    // Failures are reported as ScoreError.
    virtual void save() = 0;
};
}
