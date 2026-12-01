#pragma once

#include "playback_runtime.h"
#include "unavailable_playback.h"

namespace humming
{
// The host supplies verified options and an audio callback, or omits them to
// retain the ordinary score-only server. No profile is loaded implicitly.
class ServerComposition
{
public:
    explicit ServerComposition(const std::string& databasePath,
                               std::optional<PlaybackRuntimeOptions> playback = std::nullopt,
                               StorageOptions storage = {},
                               PluginStateService* pluginState = nullptr,
                               CaptureGate* captureGate = nullptr);
    ScoreCommands& commands() noexcept;
    PlaybackRuntime* playback() noexcept { return runtime_.get(); }

private:
    NotationCapabilities capabilities_;
    ScoreStream stream_;
    UnavailablePlayback unavailable_;
    std::unique_ptr<PlaybackRuntime> runtime_;
    std::unique_ptr<ScoreCommands> fallback_;
};
}
