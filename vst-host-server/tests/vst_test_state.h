#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

inline bool makeTestVstState(const wchar_t* path, const std::filesystem::path& output)
{
    juce::AudioPluginFormatManager formats;
    formats.addFormat(new juce::VST3PluginFormat());
    juce::OwnedArray<juce::PluginDescription> types;
    formats.getFormat(0)->findAllTypesForFile(types, juce::String(path));
    if (types.size() != 1) return false;
    struct Creation
    {
        std::unique_ptr<juce::AudioPluginInstance> plugin;
        std::atomic<bool> created{false};
    };
    const auto creation = std::make_shared<Creation>();
    formats.createPluginInstanceAsync(*types[0], 48000, 512,
        [creation](std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String&) {
            creation->plugin = std::move(instance);
            creation->created = true;
        });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!creation->created && std::chrono::steady_clock::now() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    if (!creation->created || !creation->plugin) return false;
    juce::MemoryBlock state;
    creation->plugin->getStateInformation(state);
    std::ofstream out(output, std::ios::binary);
    out.write(static_cast<const char*>(state.getData()), static_cast<std::streamsize>(state.getSize()));
    return state.getSize() > 0 && static_cast<bool>(out);
}
