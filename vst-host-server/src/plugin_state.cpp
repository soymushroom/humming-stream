#include "plugin_state.h"
#include "recovery_intent.h"
#define NOMINMAX
#include <windows.h>
#include <climits>
#include <cstring>

namespace humming
{
juce::File pluginStateRecoveryPath(const juce::File& file)
{
    return file.getSiblingFile(file.getFileName() + ".humming-stream.recovery");
}

bool pluginStateRecoveryClear(const juce::File& file, unsigned long& error)
{
    const auto path = pluginStateRecoveryPath(file);
    if (GetFileAttributesW(path.getFullPathName().toWideCharPointer()) != INVALID_FILE_ATTRIBUTES)
    {
        error = ERROR_SUCCESS;
        return false;
    }
    error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

juce::String pluginStateRecoveryMessage(const juce::File& file, unsigned long error)
{
    const auto status = error == ERROR_SUCCESS ? juce::String("exists")
        : "could not be inspected (Windows error " + juce::String(static_cast<juce::int64>(error)) + ")";
    const auto paths = recoveryPathsForTarget(std::filesystem::path(file.getFullPathName().toWideCharPointer()));
    return "Recovery path " + pluginStateRecoveryPath(file).getFullPathName() + ": " + status + "\n" +
           juce::String(describeRecoveryPaths(inspectRecoveryPaths(paths)).c_str());
}

namespace
{
bool validJuceStateEncoding(const juce::XmlElement& element)
{
    const auto text = element.getAllSubText();
    const auto dot = text.indexOfChar('.');
    if (dot <= 0) return false;
    const auto lengthText = text.substring(0, dot);
    if (!lengthText.containsOnly("0123456789") || lengthText.length() > 10) return false;
    const auto length = lengthText.getLargeIntValue();
    if (length < 0 || length > INT_MAX) return false;
    const auto encoded = text.substring(dot + 1);
    if (!encoded.containsOnly(".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+") ||
        static_cast<juce::int64>(encoded.length()) != (length * 8 + 5) / 6) return false;
    juce::MemoryBlock decoded;
    return decoded.fromBase64Encoding(text) && decoded.getSize() == static_cast<size_t>(length);
}
bool validVst3HostState(const juce::MemoryBlock& state)
{
    if (state.getSize() < 10 || state.getSize() > INT_MAX) return false;
    const auto* bytes = static_cast<const unsigned char*>(state.getData());
    if (juce::ByteOrder::littleEndianInt(bytes) != 0x21324356 ||
        juce::ByteOrder::littleEndianInt(bytes + 4) != state.getSize() - 9 ||
        bytes[state.getSize() - 1] != 0) return false;
    const auto xml = juce::AudioProcessor::getXmlFromBinary(bytes, static_cast<int>(state.getSize()));
    if (!xml || !xml->hasTagName("VST3PluginState")) return false;
    const auto* component = xml->getChildByName("IComponent");
    if (!component || !validJuceStateEncoding(*component)) return false;
    const auto* controller = xml->getChildByName("IEditController");
    return !controller || validJuceStateEncoding(*controller);
}
}

bool validVst3HostStateFile(const juce::File& file)
{
    const auto attributes = GetFileAttributesW(file.getFullPathName().toWideCharPointer());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        const auto error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 || file.getSize() > INT_MAX) return false;
    juce::MemoryBlock state;
    return file.loadFileAsData(state) && validVst3HostState(state);
}

bool restorePluginState(juce::AudioProcessor& plugin, const juce::File& file)
{
    unsigned long recoveryError = 0;
    if (!pluginStateRecoveryClear(file, recoveryError)) return false;
    if (!file.exists()) return true;
    juce::MemoryBlock state;
    if (!file.existsAsFile() || file.getSize() > INT_MAX || !file.loadFileAsData(state) ||
        state.getSize() > INT_MAX) return false;
    plugin.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    return true;
}
bool capturePluginState(juce::AudioProcessor& plugin, const PluginRender& render,
                        juce::MemoryBlock& state)
{
    if (!render.suspended()) return false;
    plugin.getStateInformation(state);
    return state.getSize() <= INT_MAX;
}

PluginStateWriteResult writePluginState(const juce::MemoryBlock& state, const juce::File& file)
{
    unsigned long recoveryError = 0;
    if (!pluginStateRecoveryClear(file, recoveryError))
        return {false, "PluginStateRecoveryRequired", pluginStateRecoveryMessage(file, recoveryError).toStdString()};
    if (state.getSize() > INT_MAX) return false;
    std::vector<unsigned char> bytes(state.getSize());
    if (!bytes.empty()) std::memcpy(bytes.data(), state.getData(), bytes.size());
    const auto result = writeRecoveryTransaction(
        std::filesystem::path(file.getFullPathName().toWideCharPointer()), bytes);
    if (result.outcome == RecoveryWriteOutcome::saved) return true;
    if (result.outcome == RecoveryWriteOutcome::failed) return false;
    return {false, "PluginStateRecoveryRequired",
            juce::String(describeRecoveryWriteResult(result).c_str()).toStdString()};
}

PluginStateWriteResult writeVst3HostState(const juce::MemoryBlock& state, const juce::File& file)
{
    unsigned long recoveryError = 0;
    if (!pluginStateRecoveryClear(file, recoveryError))
        return {false, "PluginStateRecoveryRequired", pluginStateRecoveryMessage(file, recoveryError).toStdString()};
    if (!validVst3HostState(state))
        return {false, "PluginStateError", "The plugin returned an invalid VST3 state."};
    return writePluginState(state, file);
}

bool savePluginState(juce::AudioProcessor& plugin, const juce::File& file,
                     const PluginRender& render)
{
    juce::MemoryBlock state;
    return capturePluginState(plugin, render, state) && writePluginState(state, file);
}
}
