#define NOMINMAX
#include <windows.h>
#include "plugin_state.h"
#include "plugin_state_lock.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main()
{
    const auto cwd = std::filesystem::current_path() /
        (L"vst-state-validation-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    const auto path = cwd / L"hummingbird_state.bin";
    { std::ofstream out(path, std::ios::binary); out << "old-state"; }
    const juce::File file(juce::String(path.c_str()));
    bool ok = false;
    {
        humming::PluginStateLock lock(file);
        juce::XmlElement xml("VST3PluginState");
        juce::MemoryBlock malformed;
        juce::AudioProcessor::copyXmlToBinary(xml, malformed);
        const auto rejected = humming::writeVst3HostState(malformed, file);
        std::ifstream in(path, std::ios::binary);
        const std::string preserved{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        in.close();
        ok = !rejected && rejected.code == "PluginStateError" && preserved == "old-state";

        const int value = 17;
        const juce::MemoryBlock component(&value, sizeof(value));
        xml.createNewChildElement("IComponent")->addTextElement(component.toBase64Encoding());
        juce::MemoryBlock valid;
        juce::AudioProcessor::copyXmlToBinary(xml, valid);
        const auto written = humming::writeVst3HostState(valid, file);
        ok &= static_cast<bool>(written) && humming::validVst3HostStateFile(file);
    }
    std::filesystem::remove(path);
    std::filesystem::remove(cwd / L"hummingbird_state.bin.humming-stream.lock");
    std::filesystem::remove(cwd);
    if (!ok) std::cerr << "invalid VST3 candidate was not rejected with old state preserved\n";
    return ok ? 0 : 1;
}
