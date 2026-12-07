#include "server_composition.h"

namespace humming
{
ServerComposition::ServerComposition(const std::string& databasePath,
                                     std::optional<PlaybackRuntimeOptions> playback,
                                     StorageOptions storage, PluginStateService* pluginState,
                                     CaptureGate* captureGate)
    : capabilities_(playback ? HummingbirdMidi(playback->profile).capabilities()
                             : documentedHummingbirdCapabilities()),
      stream_(databasePath, capabilities_, std::move(storage))
{
    if (playback) runtime_ = std::make_unique<PlaybackRuntime>(stream_, std::move(*playback), pluginState, captureGate);
    else fallback_ = std::make_unique<ScoreCommands>(stream_, capabilities_, unavailable_, pluginState, false);
}
ScoreCommands& ServerComposition::commands() noexcept
{
    return runtime_ ? runtime_->commands() : *fallback_;
}
}
