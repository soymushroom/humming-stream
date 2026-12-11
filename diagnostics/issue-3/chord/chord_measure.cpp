#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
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
bool writeNew(const juce::String& path, const void* data, std::size_t size)
{
    if (size > std::numeric_limits<DWORD>::max()) return false;
    const auto file = CreateFileW(path.toWideCharPointer(), GENERIC_WRITE, 0,
                                  nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool saved = WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr)
                       && written == size;
    return CloseHandle(file) && saved;
}
}

int main(int argc, char** argv)
{
    if (argc != 4 && !(argc == 6 && juce::String(argv[4]) == "--sequence") &&
        !(argc == 5 && (juce::String(argv[4]) == "--pitch96" ||
                                     juce::String(argv[4]) == "--user-chord" ||
                                     juce::String(argv[4]) == "--user-chord2" ||
                                     juce::String(argv[4]) == "--single-selection-gap" ||
                                     juce::String(argv[4]) == "--quarter-chords" ||
                                     juce::String(argv[4]) == "--pitch-low"))) {
        std::cerr << "usage: chord_measure <vst3> <state> <csv> [--pitch96|--pitch-low|--user-chord|--user-chord2|--single-selection-gap|--quarter-chords|--sequence <json>]\n";
        return 2;
    }
    const bool quarterChords = argc == 5 && juce::String(argv[4]) == "--quarter-chords";
    const bool sequence = argc == 6;
    const bool selectionGap = argc == 5 && juce::String(argv[4]) == "--single-selection-gap";
    const bool lowPitch = argc == 5 && juce::String(argv[4]) == "--pitch-low";
    const bool pitchProbe = lowPitch || (argc == 5 && juce::String(argv[4]) == "--pitch96");
    const bool userChord = argc == 5 && (juce::String(argv[4]) == "--user-chord" ||
                                         juce::String(argv[4]) == "--user-chord2");
    const bool userChord2 = argc == 5 && juce::String(argv[4]) == "--user-chord2";
    const juce::String csvPath(argv[3]);
    const juce::String pcmPath = csvPath + ".f32";
    if (juce::File(csvPath).exists() || juce::File(pcmPath).exists()) {
        std::cerr << "trace or PCM already exists\n";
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
    juce::MemoryBlock state;
    const juce::File stateFile(argv[2]);
    if (!stateFile.existsAsFile() || stateFile.getSize() <= 0 ||
        stateFile.getSize() > std::numeric_limits<int>::max() ||
        !stateFile.loadFileAsData(state) || state.getSize() == 0 ||
        state.getSize() > std::numeric_limits<int>::max()) {
        std::cerr << "state read failed\n"; return 5;
    }
    plugin->setRateAndBufferSizeDetails(rate, block);
    plugin->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    plugin->prepareToPlay(rate, block);

    const auto at = [](double seconds) { return static_cast<std::int64_t>(seconds * rate); };
    std::int64_t sequenceFrames = 0;
    std::vector<Event> events{
            {at(60.0), juce::MidiMessage::controllerEvent(1, 54, 127)},
            {at(60.0), juce::MidiMessage::controllerEvent(1, 24, 0)},
            {at(60.8), juce::MidiMessage::noteOn(1, 0, static_cast<juce::uint8>(100))},
            {at(60.8), juce::MidiMessage::noteOn(1, 4, static_cast<juce::uint8>(100))},
            {at(60.8), juce::MidiMessage::noteOn(1, 7, static_cast<juce::uint8>(100))},
            {at(60.9), juce::MidiMessage::noteOff(1, 0)},
            {at(60.9), juce::MidiMessage::noteOff(1, 4)},
            {at(60.9), juce::MidiMessage::noteOff(1, 7)},
            {at(60.9), juce::MidiMessage::noteOn(1, 113, static_cast<juce::uint8>(100))},
            {at(61.0), juce::MidiMessage::noteOff(1, 113)},
            {at(61.0), juce::MidiMessage::noteOn(1, 48, static_cast<juce::uint8>(100))},
            {at(62.0), juce::MidiMessage::noteOff(1, 48)},
            {at(66.8), juce::MidiMessage::noteOn(1, 7, static_cast<juce::uint8>(100))},
            {at(66.8), juce::MidiMessage::noteOn(1, 11, static_cast<juce::uint8>(100))},
            {at(66.8), juce::MidiMessage::noteOn(1, 14, static_cast<juce::uint8>(100))},
            {at(66.9), juce::MidiMessage::noteOff(1, 7)},
            {at(66.9), juce::MidiMessage::noteOff(1, 11)},
            {at(66.9), juce::MidiMessage::noteOff(1, 14)},
            {at(66.9), juce::MidiMessage::noteOn(1, 113, static_cast<juce::uint8>(100))},
            {at(67.0), juce::MidiMessage::noteOff(1, 113)},
            {at(67.0), juce::MidiMessage::noteOn(1, 48, static_cast<juce::uint8>(100))},
            {at(68.0), juce::MidiMessage::noteOff(1, 48)},
            {at(72.8), juce::MidiMessage::noteOn(1, 32, static_cast<juce::uint8>(100))},
            {at(72.9), juce::MidiMessage::noteOff(1, 32)},
            {at(72.9), juce::MidiMessage::noteOn(1, 113, static_cast<juce::uint8>(100))},
            {at(73.0), juce::MidiMessage::noteOff(1, 113)},
            {at(73.0), juce::MidiMessage::noteOn(1, 48, static_cast<juce::uint8>(100))},
            {at(74.0), juce::MidiMessage::noteOff(1, 48)},
            {at(78.8), juce::MidiMessage::noteOn(1, 25, static_cast<juce::uint8>(100))},
            {at(78.9), juce::MidiMessage::noteOff(1, 25)},
            {at(78.9), juce::MidiMessage::noteOn(1, 113, static_cast<juce::uint8>(100))},
            {at(79.0), juce::MidiMessage::noteOff(1, 113)},
            {at(79.0), juce::MidiMessage::noteOn(1, 48, static_cast<juce::uint8>(100))},
            {at(80.0), juce::MidiMessage::noteOff(1, 48)},
            {at(83.0), juce::MidiMessage::controllerEvent(1, 120, 0)}
    };
    if (pitchProbe) {
        events = {
            {at(60.0), juce::MidiMessage::controllerEvent(1, 54, 127)},
            {at(60.0), juce::MidiMessage::controllerEvent(1, 24, 0)}
        };
        const int highNotes[]{96, 95, 96, 97, 96};
        const int lowNotes[]{64, 67, 64, 67, 64};
        const auto* notes = lowPitch ? lowNotes : highNotes;
        for (int i = 0; i < 5; ++i) {
            const double onset = 61.0 + i * 5.0;
            events.push_back({at(onset - 0.6), juce::MidiMessage::controllerEvent(1, 120, 0)});
            events.push_back({at(onset - 0.2), juce::MidiMessage::noteOn(1, 40, static_cast<juce::uint8>(100))});
            events.push_back({at(onset - 0.1), juce::MidiMessage::noteOff(1, 40)});
            events.push_back({at(onset), juce::MidiMessage::noteOn(1, notes[i], static_cast<juce::uint8>(100))});
            events.push_back({at(onset + 1.0), juce::MidiMessage::noteOff(1, notes[i])});
        }
        events.push_back({at(83.5), juce::MidiMessage::controllerEvent(1, 120, 0)});
    }
    if (userChord) {
        events = {
            {at(60.0), juce::MidiMessage::controllerEvent(1, 54, 127)},
            {at(60.0), juce::MidiMessage::controllerEvent(1, 24, 0)}
        };
        const int notes[]{userChord2 ? 25 : 32, userChord2 ? 25 : 32,
                          userChord2 ? 32 : 25, userChord2 ? 32 : 25};
        for (int i = 0; i < 4; ++i) {
            const double onset = 61.0 + i * 5.0;
            events.push_back({at(onset - 0.6), juce::MidiMessage::controllerEvent(1, 120, 0)});
            events.push_back({at(onset - 0.2), juce::MidiMessage::noteOn(1, notes[i], static_cast<juce::uint8>(100))});
            events.push_back({at(onset - 0.1), juce::MidiMessage::noteOff(1, notes[i])});
            if (i % 2 == 1) {
                events.push_back({at(onset - 0.1), juce::MidiMessage::noteOn(1, 113, static_cast<juce::uint8>(100))});
                events.push_back({at(onset), juce::MidiMessage::noteOff(1, 113)});
            }
            events.push_back({at(onset), juce::MidiMessage::noteOn(1, 48, static_cast<juce::uint8>(100))});
            events.push_back({at(onset + 1.0), juce::MidiMessage::noteOff(1, 48)});
        }
        events.push_back({at(83.5), juce::MidiMessage::controllerEvent(1, 120, 0)});
    }
    if (selectionGap) {
        events = {
            {at(60.0), juce::MidiMessage::controllerEvent(1, 54, 127)},
            {at(60.0), juce::MidiMessage::controllerEvent(1, 24, 0)}
        };
        const int notes[]{64, 67, 72, 76, 81, 86};
        for (int i = 0; i < 12; ++i) {
            const double onset = 61.0 + i * 2.0;
            const double gap = i % 2 == 0 ? 0.1 : 0.05;
            events.push_back({at(onset - 0.6), juce::MidiMessage::controllerEvent(1, 120, 0)});
            events.push_back({at(onset - 0.4), juce::MidiMessage::noteOn(1, 28, static_cast<juce::uint8>(100))});
            events.push_back({at(onset - 0.3), juce::MidiMessage::noteOff(1, 28)});
            events.push_back({at(onset - gap), juce::MidiMessage::noteOn(1, 40, static_cast<juce::uint8>(100))});
            events.push_back({at(onset), juce::MidiMessage::noteOff(1, 40)});
            events.push_back({at(onset), juce::MidiMessage::noteOn(1, notes[i / 2], static_cast<juce::uint8>(100))});
            events.push_back({at(onset + 1.0), juce::MidiMessage::noteOff(1, notes[i / 2])});
        }
        events.push_back({at(85.0), juce::MidiMessage::controllerEvent(1, 120, 0)});
    }
    if (quarterChords) {
        events = {
            {at(59.0), juce::MidiMessage::controllerEvent(1, 54, 127)},
            {at(59.0), juce::MidiMessage::controllerEvent(1, 24, 0)}
        };
        const int chords[][3]{{0, 4, 7}, {7, 11, 14}};
        for (int i = 0; i < 2; ++i) {
            const double onset = 61.0 + i * 0.5;
            for (const int note : chords[i])
                events.push_back({at(onset - 0.02), juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100))});
            for (const int note : chords[i])
                events.push_back({at(onset - 0.01), juce::MidiMessage::noteOff(1, note)});
            events.push_back({at(onset - 0.01), juce::MidiMessage::noteOn(1, 113, static_cast<juce::uint8>(100))});
            events.push_back({at(onset), juce::MidiMessage::noteOff(1, 113)});
            events.push_back({at(onset), juce::MidiMessage::noteOn(1, 48, static_cast<juce::uint8>(100))});
            events.push_back({at(onset + 0.5), juce::MidiMessage::noteOff(1, 48)});
        }
        std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
            return a.sample < b.sample;
        });
    }
    if (sequence) {
        const auto json = juce::JSON::parse(juce::File(argv[5]));
        const auto* midi = json["midi"].getArray();
        const auto frames = json["frames"];
        if (static_cast<int>(json["sampleRate"]) != rate || !midi ||
            (!frames.isInt() && !frames.isInt64()) || static_cast<juce::int64>(frames) <= 0 ||
            static_cast<juce::int64>(frames) > rate * 14400LL) {
            std::cerr << "invalid sequence header\n"; return 9;
        }
        sequenceFrames = static_cast<juce::int64>(frames);
        events = {
            {at(59.0), juce::MidiMessage::controllerEvent(1, 54, 127)},
            {at(59.0), juce::MidiMessage::controllerEvent(1, 24, 0)}
        };
        std::int64_t previous = -1;
        for (const auto& item : *midi) {
            const auto frame = item["frame"];
            const auto key = item["key"];
            const auto kind = item["kind"].toString();
            if ((!frame.isInt() && !frame.isInt64()) || (!key.isInt() && !key.isInt64()) ||
                static_cast<juce::int64>(frame) < previous || static_cast<juce::int64>(frame) > sequenceFrames ||
                static_cast<juce::int64>(key) < 0 || static_cast<juce::int64>(key) > 127 ||
                (kind != "on" && kind != "off")) {
                std::cerr << "invalid sequence event\n"; return 9;
            }
            previous = static_cast<juce::int64>(frame);
            const auto note = static_cast<int>(key);
            events.push_back({at(60.0) + previous, kind == "on"
                ? juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100))
                : juce::MidiMessage::noteOff(1, note)});
        }
    }
    std::vector<Observation> observations;
    observations.reserve(2400);
    std::vector<float> pcm;
    pcm.reserve((selectionGap ? 27 : 25) * rate * 2);
    std::atomic<bool> done{false}, failed{false};
    HANDLE pcmFile = INVALID_HANDLE_VALUE;
    std::mutex pcmMutex;
    std::condition_variable pcmReady;
    std::deque<std::vector<float>> pcmQueue;
    bool renderFinished = false;
    std::thread writer;
    if (sequence) {
        pcmFile = CreateFileW(pcmPath.toWideCharPointer(), GENERIC_WRITE, 0,
                              nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (pcmFile == INVALID_HANDLE_VALUE) {
            std::cerr << "cannot create PCM\n"; return 8;
        }
        writer = std::thread([&] {
            try {
                for (;;) {
                    std::vector<float> chunk;
                    {
                        std::unique_lock lock(pcmMutex);
                        pcmReady.wait(lock, [&] { return renderFinished || !pcmQueue.empty(); });
                        if (pcmQueue.empty()) break;
                        chunk = std::move(pcmQueue.front());
                        pcmQueue.pop_front();
                    }
                    const auto bytes = static_cast<DWORD>(chunk.size() * sizeof(float));
                    DWORD written = 0;
                    if (!WriteFile(pcmFile, chunk.data(), bytes, &written, nullptr) || written != bytes) {
                        failed = true;
                        break;
                    }
                }
            } catch (...) { failed = true; }
        });
    }
    std::thread render([&] {
        try {
            juce::AudioBuffer<float> audio(std::max(2, std::max(plugin->getTotalNumInputChannels(),
                                                                 plugin->getTotalNumOutputChannels())), block);
            juce::MidiBuffer midi;
            midi.ensureSize(4096);
            std::size_t nextEvent = 0;
            std::int64_t position = 0;
            auto next = std::chrono::steady_clock::now();
            const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(double(block) / rate));
            const auto end = sequence ? at(60.0) + sequenceFrames :
                at(quarterChords ? 62.5 : selectionGap ? 86.0 : 84.0);
            std::vector<float> chunk;
            if (sequence) chunk.reserve(131072);
            while (position < end && !failed) {
                audio.clear(); midi.clear();
                while (nextEvent < events.size() && events[nextEvent].sample < position + block) {
                    if (events[nextEvent].sample >= position)
                        midi.addEvent(events[nextEvent].message, static_cast<int>(events[nextEvent].sample - position));
                    ++nextEvent;
                }
                plugin->processBlock(audio, midi);
                if ((quarterChords || sequence) ? position + block > at(60.0) : position >= at(59.0)) {
                    double sum = 0;
                    float peak = 0;
                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < block; ++i) {
                            const float value = audio.getSample(c, i);
                            sum += double(value) * value;
                            peak = std::max(peak, std::abs(value));
                        }
                    for (int i = 0; i < block; ++i) {
                        if ((quarterChords || sequence) &&
                            (position + i < at(60.0) || position + i >= end)) continue;
                        for (int c = 0; c < 2; ++c)
                            (sequence ? chunk : pcm).push_back(audio.getSample(c, i));
                    }
                    if (sequence && chunk.size() >= 131072) {
                        {
                            std::lock_guard lock(pcmMutex);
                            if (pcmQueue.size() >= 64) throw std::runtime_error("PCM writer fell behind");
                            pcmQueue.push_back(std::move(chunk));
                        }
                        pcmReady.notify_one();
                        chunk = {};
                        chunk.reserve(131072);
                    }
                    observations.push_back({position, std::sqrt(sum / (2 * block)), peak});
                }
                position += block;
                next += period;
                const auto now = std::chrono::steady_clock::now();
                if (next < now) next = now + period;
                std::this_thread::sleep_until(next);
            }
            if (sequence && !chunk.empty()) {
                std::lock_guard lock(pcmMutex);
                pcmQueue.push_back(std::move(chunk));
            }
        } catch (...) { failed = true; }
        if (sequence) {
            {
                std::lock_guard lock(pcmMutex);
                renderFinished = true;
            }
            pcmReady.notify_one();
        }
        done = true;
    });
    while (!done) pumpMessages();
    render.join();
    if (sequence) {
        writer.join();
        if (!CloseHandle(pcmFile)) failed = true;
    }
    plugin->releaseResources();
    if (failed || observations.empty()) { std::cerr << "render failed\n"; return 6; }
    std::ostringstream out;
    out << "sample,rms,peak\n";
    for (const auto& row : observations) out << row.sample << ',' << row.rms << ',' << row.peak << '\n';
    const auto text = out.str();
    if (!writeNew(csvPath, text.data(), text.size()) ||
        (!sequence && !writeNew(pcmPath, pcm.data(), pcm.size() * sizeof(float)))) {
        std::cerr << "cannot create trace or PCM\n"; return 8;
    }
    std::cout << "captured " << observations.size() << " blocks at 48000 Hz\n";
    return 0;
}
