#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <thread>
#include <vector>

namespace {
constexpr int rate = 48000;
constexpr int block = 512;
struct Event { std::int64_t sample; juce::MidiMessage message; };
struct Observation { std::int64_t sample; double rms; float peak; };
void pumpMessages()
{
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
}
}

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "usage: measure <vst3> <state> <csv>\n";
        return 2;
    }
    if (juce::File(argv[3]).exists()) {
        std::cerr << "trace already exists\n";
        return 7;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    juce::AudioPluginFormatManager formats;
    formats.addFormat(new juce::VST3PluginFormat());
    juce::OwnedArray<juce::PluginDescription> types;
    formats.getFormat(0)->findAllTypesForFile(types, argv[1]);
    if (types.size() != 1) { std::cerr << "VST discovery failed\n"; return 3; }
    struct Creation {
        std::unique_ptr<juce::AudioPluginInstance> plugin;
        juce::String error;
        bool done = false;
    };
    auto created = std::make_shared<Creation>();
    formats.createPluginInstanceAsync(*types[0], rate, block,
        [created](std::unique_ptr<juce::AudioPluginInstance> p, const juce::String& error) {
            created->plugin = std::move(p); created->error = error; created->done = true;
        });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!created->done && std::chrono::steady_clock::now() < deadline)
        pumpMessages();
    if (!created->done || !created->plugin) {
        std::cerr << "plugin create failed: " << created->error << '\n'; return 4;
    }
    auto plugin = std::move(created->plugin);
    const bool synthetic = juce::String(argv[2]) == "-" &&
        juce::File(argv[1]).getFileName() == "Humming Synthetic.vst3";
    juce::MemoryBlock state;
    const juce::File stateFile(argv[2]);
    if (!synthetic && (!stateFile.existsAsFile() || stateFile.getSize() <= 0 ||
                       stateFile.getSize() > std::numeric_limits<int>::max() ||
                       !stateFile.loadFileAsData(state) || state.getSize() == 0 ||
                       state.getSize() > std::numeric_limits<int>::max())) {
        std::cerr << "state read failed\n"; return 5;
    }
    plugin->setRateAndBufferSizeDetails(rate, block);
    if (!synthetic) plugin->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    plugin->prepareToPlay(rate, block);

    const auto at = [](double seconds) { return static_cast<std::int64_t>(seconds * rate); };
    const int channel = synthetic ? 5 : 1;
    const int note = synthetic ? 40 : 64;
    std::vector<Event> events{
        {at(60.0), juce::MidiMessage::controllerEvent(channel, 54, 127)},
        {at(60.2), juce::MidiMessage::noteOn(channel, 40, static_cast<juce::uint8>(100))},
        {at(60.3), juce::MidiMessage::noteOff(channel, 40)},
        {at(61.0), juce::MidiMessage::noteOn(channel, note, static_cast<juce::uint8>(100))},
        {at(62.0), juce::MidiMessage::noteOff(channel, note)},
        {at(66.0), juce::MidiMessage::controllerEvent(channel, 120, 0)},
        {at(68.0), juce::MidiMessage::controllerEvent(channel, 54, 0)},
        {at(68.2), juce::MidiMessage::noteOn(channel, 40, static_cast<juce::uint8>(100))},
        {at(68.3), juce::MidiMessage::noteOff(channel, 40)},
        {at(69.0), juce::MidiMessage::noteOn(channel, note, static_cast<juce::uint8>(100))},
        {at(70.0), juce::MidiMessage::noteOff(channel, note)},
        {at(74.0), juce::MidiMessage::controllerEvent(channel, 120, 0)}
    };
    std::vector<Observation> observations;
    observations.reserve(1600);
    std::atomic<bool> done{false}, failed{false};
    std::thread render([&] {
        try {
            juce::AudioBuffer<float> audio(std::max(2, std::max(plugin->getTotalNumInputChannels(),
                                                                 plugin->getTotalNumOutputChannels())), block);
            juce::MidiBuffer midi;
            midi.ensureSize(4096);
            std::size_t nextEvent = 0;
            std::int64_t position = synthetic ? at(59.0) : 0;
            auto next = std::chrono::steady_clock::now();
            const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(double(block) / rate));
            while (position < at(76.0)) {
                audio.clear(); midi.clear();
                while (nextEvent < events.size() && events[nextEvent].sample < position + block) {
                    if (events[nextEvent].sample >= position)
                        midi.addEvent(events[nextEvent].message, static_cast<int>(events[nextEvent].sample - position));
                    ++nextEvent;
                }
                plugin->processBlock(audio, midi);
                if (position >= at(59.0)) {
                    double sum = 0;
                    float peak = 0;
                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < block; ++i) {
                            const float value = audio.getSample(c, i);
                            sum += double(value) * value;
                            peak = std::max(peak, std::abs(value));
                        }
                    observations.push_back({position, std::sqrt(sum / (2 * block)), peak});
                }
                position += block;
                next += period;
                const auto now = std::chrono::steady_clock::now();
                if (next < now) next = now + period;
                std::this_thread::sleep_until(next);
            }
        } catch (...) { failed = true; }
        done = true;
    });
    while (!done) pumpMessages();
    render.join();
    plugin->releaseResources();
    if (failed || observations.empty()) { std::cerr << "render failed\n"; return 6; }
    std::ostringstream out;
    out << "sample,rms,peak\n";
    for (const auto& row : observations) out << row.sample << ',' << row.rms << ',' << row.peak << '\n';
    const auto text = out.str();
    const auto file = CreateFileW(juce::String(argv[3]).toWideCharPointer(), GENERIC_WRITE, 0,
                                  nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { std::cerr << "cannot create new trace\n"; return 7; }
    DWORD written = 0;
    const bool saved = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr)
                       && written == text.size();
    const bool closed = CloseHandle(file);
    if (!saved || !closed) { std::cerr << "trace write failed\n"; return 8; }
    std::cout << "captured " << observations.size() << " blocks at 48000 Hz\n";
    return 0;
}
