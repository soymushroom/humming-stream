#include "plugin_state.h"
#include "plugin_state_coordinator.h"
#include "failure_close_owner.h"
#define HUMMING_CLOSE_WARNING_TESTING 1
#include "close_warning.h"
#include "plugin_state_lock.h"
#include "score_types.h"
#include "pcm_stream.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <new>
#include <thread>
#define NOMINMAX
#include <windows.h>

bool testPluginSilence();

namespace
{
class FakePlugin final : public juce::AudioProcessor
{
public:
    FakePlugin() : AudioProcessor(BusesProperties().withOutput("out", juce::AudioChannelSet::stereo(), true))
    {
        addParameter(parameter = new juce::AudioParameterFloat("test", "test", 0.0f, 1.0f, 0.0f));
    }
    const juce::String getName() const override { return "synthetic"; }
    void prepareToPlay(double rate, int size) override { validSetup = rate == 48000 && size == 512; }
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        if (throwNext.exchange(false)) throw std::runtime_error("synthetic process failure");
        if (trackPartial && buffer.getNumSamples() < 512 && shortCalls == 0)
        {
            firstPartialSize = buffer.getNumSamples();
            ++shortCalls;
            if (throwShort) throw std::runtime_error("synthetic partial-block failure");
        }
        else if (trackPartial && shortCalls == 1 && remainderCalls == 0 &&
                 buffer.getNumSamples() == 512 - firstPartialSize)
        {
            ++remainderCalls;
            if (throwRemainder) throw std::runtime_error("synthetic remainder failure");
        }
        bool release = false;
        for (const auto metadata : midi)
        {
            const auto message = metadata.getMessage();
            if (recordMidi && message.isNoteOnOrOff())
            {
                if (recordedCount == recorded.size()) recordingOverflow = true;
                else recorded[recordedCount++] = {
                    sampleCount + metadata.samplePosition, message.isNoteOn(), message.getNoteNumber()};
            }
            if (message.isNoteOn() && message.getNoteNumber() == 40)
            {
                noteOn = true;
                ++noteOnCount;
                noteOnSample = sampleCount + metadata.samplePosition;
                if (observedRender) refusedAtNoteOn = observedRender->refusedBlocks();
                while (holdNoteOn) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (throwNoteOn) throw std::runtime_error("synthetic note-on failure");
                noteOnReturned = true;
            }
            if (message.isNoteOn() && message.getNoteNumber() == 41)
            {
                laterNoteOnSample = sampleCount + metadata.samplePosition;
                laterNoteOn = true;
            }
            if (message.isNoteOff() && message.getNoteNumber() == 40)
            {
                release = true;
                ++noteOffCount;
                noteOffSample = sampleCount + metadata.samplePosition;
                if (observedRender) refusedAtNoteOff = observedRender->refusedBlocks();
                noteOffBlockSize = buffer.getNumSamples();
                noteOffOffset = metadata.samplePosition;
            }
        }
        if (release)
        {
            noteOffEntered = true;
            while (holdNoteOff) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (throwNoteOff) throw std::runtime_error("synthetic note-off failure");
            noteOffReturned = true;
        }
        if (stateRunning) stateOverlap = true;
        onRenderThread = std::this_thread::get_id() != owner;
        if (buffer.getNumSamples() != 512) validSetup = false;
        active = true;
        while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        {
            if (trackVoice)
                for (const auto metadata : midi)
                    if (metadata.samplePosition == sample && metadata.getMessage().getNoteNumber() == 40)
                    {
                        if (metadata.getMessage().isNoteOn()) voiceActive = true;
                        if (metadata.getMessage().isNoteOff()) voiceActive = false;
                    }
            for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
                buffer.setSample(channel, sample, silentOutput || (trackVoice && !voiceActive) ? 0.0f : 0.25f);
        }
        sampleCount += buffer.getNumSamples();
        active = false;
    }
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock& state) override
    {
        ++stateCalls;
        if (throwState) throw std::runtime_error("synthetic capture failure");
        stateRunning = true;
        stateEntered = true;
        raced = active.load();
        if (raced) stateOverlap = true;
        while (holdState)
        {
            if (pumpState) juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (notifyDuringState) updateHostDisplay();
        if (!emptyState) state.append(&value, sizeof(value));
        stateRunning = false;
    }
    void setStateInformation(const void* data, int size) override
    {
        if (size == sizeof(value)) std::memcpy(&value, data, sizeof(value));
        else if (size == 0) restoredEmpty = true;
    }
    std::thread::id owner = std::this_thread::get_id();
    std::atomic<bool> hold{false}, active{false}, onRenderThread{false}, validSetup{false}, raced{false};
    std::atomic<bool> throwNext{false};
    std::atomic<bool> throwShort{false}, throwRemainder{false};
    std::atomic<int> shortCalls{0}, remainderCalls{0};
    bool trackPartial = false;
    struct ObservedMidi { std::int64_t sample; bool on; int key; };
    bool recordMidi = false, recordingOverflow = false;
    std::array<ObservedMidi, 64> recorded{};
    std::size_t recordedCount = 0;
    int firstPartialSize = 0;
    std::atomic<int> noteOnCount{0}, noteOffCount{0}, noteOffBlockSize{0}, noteOffOffset{-1};
    std::atomic<std::int64_t> sampleCount{0}, noteOnSample{-1}, noteOffSample{-1}, laterNoteOnSample{-1};
    humming::PluginRender* observedRender = nullptr;
    std::atomic<std::uint64_t> refusedAtNoteOn{0}, refusedAtNoteOff{0};
    bool trackVoice = false, voiceActive = false;
    std::atomic<bool> noteOn{false}, noteOnReturned{false}, laterNoteOn{false};
    std::atomic<bool> noteOffEntered{false}, noteOffReturned{false};
    std::atomic<bool> holdNoteOn{false}, holdNoteOff{false}, throwNoteOn{false}, throwNoteOff{false};
    std::atomic<bool> silentOutput{false};
    std::atomic<bool> holdState{false}, stateRunning{false}, stateEntered{false}, stateOverlap{false};
    std::atomic<bool> pumpState{false};
    std::atomic<bool> throwState{false};
    std::atomic<bool> notifyDuringState{false};
    std::atomic<int> stateCalls{0};
    juce::AudioParameterFloat* parameter = nullptr;
    int value = 17;
    bool emptyState = false, restoredEmpty = false;
};

class CountingObserver final : public humming::RenderObserver
{
public:
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override
    {
        bool silent = true;
        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
            for (int sample = 0; sample < audio.getNumSamples(); ++sample)
                if (audio.getSample(channel, sample) != 0.0f) silent = false;
        if (silent) ++silentBlocks;
    }
    std::atomic<std::uint64_t> silentBlocks{0};
};

class VoiceOutputObserver final : public humming::RenderObserver
{
public:
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override
    {
        bool audible = false;
        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
            for (int sample = 0; sample < audio.getNumSamples(); ++sample)
                audible |= audio.getSample(channel, sample) != 0.0f;
        if (audible) ++audibleBlocks;
        else ++silentBlocks;
    }
    std::atomic<std::uint64_t> audibleBlocks{0}, silentBlocks{0};
};

class FixedBlockObserver final : public humming::RenderObserver
{
public:
    explicit FixedBlockObserver(const FakePlugin& source) : plugin(source) {}
    void rendered(const juce::AudioBuffer<float>& audio) noexcept override
    {
        if (audio.getNumSamples() != 512) invalid = true;
        if (plugin.remainderCalls && !boundaryObserved)
        {
            for (int channel = 0; channel < audio.getNumChannels(); ++channel)
                for (int sample = 0; sample < audio.getNumSamples(); ++sample)
                    if (audio.getSample(channel, sample) != 0.25f) invalid = true;
            boundaryObserved = true;
        }
        ++blocks;
    }
    const FakePlugin& plugin;
    std::atomic<bool> invalid{false}, boundaryObserved{false};
    std::atomic<int> blocks{0};
};

bool waitFor(const std::function<bool()>& condition, int milliseconds = 2000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (!condition() && std::chrono::steady_clock::now() < until)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    return condition();
}

bool testWaitingDeletionAudio()
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto first = stream.applyScoreBatch({AppendMeasures{{{"1/16", {
        {"0/1", "2/1", "singleNote", "E1", "normal"}}}}}}, 0).inserted[0].id;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    FakePlugin plugin;
    plugin.trackVoice = true;
    plugin.prepareToPlay(48000, 512);
    VoiceOutputObserver observer;
    PluginRender render(plugin, &runtime, &observer);
    plugin.observedRender = &render;
    render.start();
    auto& commands = runtime.commands();
    bool ok = commands.executeJson(R"({"type":"startPlayback","position":{"measureId":")" + first +
                                   R"(","beatOffset":"0/1"}})")["error"].isVoid();
    ok &= waitFor([&] { return plugin.noteOn.load(); }, 6000);
    ok &= waitFor([&] { return commands.executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "WaitingForData"; }, 6000);
    const auto audibleBefore = observer.audibleBlocks.load();
    const auto edited = commands.executeJson(R"({"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"deleteMeasureRange","firstMeasureId":")" + first +
        R"(","measureCount":1},{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[]}]}]})");
    ok &= static_cast<int>(edited["revision"]) == 2;
    ok &= waitFor([&] { return observer.audibleBlocks.load() > audibleBefore; }, 6000);
    ok &= waitFor([&] { return plugin.noteOffReturned.load(); }, 6000);
    const auto silentBefore = observer.silentBlocks.load();
    ok &= waitFor([&] { return observer.silentBlocks.load() > silentBefore; }, 6000);
    ok &= !render.failed() && runtime.lastError().empty() && plugin.noteOnCount == 1 &&
          plugin.noteOffCount == 1 && plugin.noteOffSample - plugin.noteOnSample >= 48000 &&
          (plugin.refusedAtNoteOn != plugin.refusedAtNoteOff ||
           plugin.noteOffSample - plugin.noteOnSample == 48000);
    render.stop();
    plugin.releaseResources();
    if (!ok) std::cerr << "waiting deletion PCM/voice continuity failed: edit="
                       << juce::JSON::toString(edited) << " audible=" << audibleBefore << "->"
                       << observer.audibleBlocks << " silent=" << silentBefore << "->" << observer.silentBlocks
                       << " note-on=" << plugin.noteOnSample << " note-off=" << plugin.noteOffSample
                       << " on-count=" << plugin.noteOnCount << " off-count=" << plugin.noteOffCount
                       << " render-failed=" << render.failed() << " runtime-error=" << runtime.lastError() << '\n';
    return ok;
}

bool testPartialPlaybackBlock(int failure, bool endsWhileHeld = false, bool pollStatus = false)
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}},
        {"1/4", {}}}}}, 0);
    if (!endsWhileHeld)
        stream.applyScoreBatch({AppendMeasures{{{"1/4", {}}, {"1/4", {}}}}}, 1);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    plugin.throwShort = failure == 1;
    plugin.throwRemainder = failure == 2;
    plugin.trackPartial = true;
    plugin.trackVoice = true;
    FixedBlockObserver observer(plugin);
    PluginRender render(plugin, &runtime, &observer);
    plugin.observedRender = &render;
    render.start();
    const auto start = runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                          measures.inserted[0].id + R"(","beatOffset":"0/1"}})");
    bool ok = start["error"].isVoid() && waitFor([&] { return plugin.noteOn.load(); }, 6000);
    std::atomic<bool> polling{pollStatus};
    std::thread reader;
    if (pollStatus)
        reader = std::thread([&] {
            while (polling.load())
            {
                runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
    ok &= waitFor([&] { return plugin.shortCalls.load() > 0; }, 6000);
    if (failure)
    {
        ok &= waitFor([&] { return render.failed(); }) && !runtime.shutdownReady();
        ok &= plugin.remainderCalls == (failure == 2 ? 1 : 0) && !observer.boundaryObserved;
    }
    else
    {
        ok &= waitFor([&] { return observer.boundaryObserved.load(); });
        ok &= waitFor([&] { return plugin.noteOffReturned.load(); }, 6000);
        ok &= !render.failed() && !observer.invalid && observer.blocks > 0 &&
              plugin.noteOnCount == 1 && plugin.noteOffCount == 1 &&
              plugin.noteOffSample - plugin.noteOnSample == 72000;
    }
    polling = false;
    if (reader.joinable()) reader.join();
    render.stop();
    plugin.releaseResources();
    if (!ok) std::cerr << "partial block: short=" << plugin.shortCalls
                       << " remainder=" << plugin.remainderCalls << " failed=" << render.failed()
                       << " invalid PCM=" << observer.invalid
                       << " note-on=" << plugin.noteOnSample << " note-off=" << plugin.noteOffSample
                       << " on-count=" << plugin.noteOnCount << " off-count=" << plugin.noteOffCount
                       << " refused=" << plugin.refusedAtNoteOn << "->" << plugin.refusedAtNoteOff << '\n';
    return ok;
}

bool testContinuousWorkerOwnership()
{
    using namespace humming;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    plugin.trackVoice = true;
    plugin.trackPartial = true;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    std::atomic<bool> published{false}, releaseWorker{false};
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        while (!plugin.noteOnReturned.load() && !releaseWorker.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    options.afterContinuationPublish = [&] {
        published = true;
        while (!releaseWorker.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    PlaybackRuntime runtime(stream, std::move(options));
    const auto stopped = runtime.commands().executeJson(R"({"type":"stopPlayback"})");
    const auto added = runtime.commands().executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"3/1","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"1/2","kind":"singleNote","notation":"F1","articulation":"normal"}]}]}]})");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    FixedBlockObserver observer(plugin);
    PluginRender render(plugin, &runtime, &observer);
    plugin.observedRender = &render;
    render.start();
    bool ok = stopped["error"].isVoid() && !first.empty() && runtime.commands().executeJson(
        R"({"type":"startPlayback","position":{"measureId":")" + first +
        R"(","beatOffset":"0/1"}})")["error"].isVoid();
    ok &= waitFor([&] { return published.load(); }, 6000);
    const auto refusedAtPublication = render.refusedBlocks();
    const bool endedWhileWorkerParked = waitFor([&] { return plugin.noteOffReturned.load(); }, 2200);
    const auto refusedWhileParked = render.refusedBlocks() - refusedAtPublication;
    releaseWorker = true;
    ok &= endedWhileWorkerParked && refusedWhileParked == 0 &&
          observer.boundaryObserved && !observer.invalid &&
          plugin.noteOnCount == 1 && plugin.noteOffCount == 1 &&
          plugin.laterNoteOnSample - plugin.noteOnSample == 24000 &&
          plugin.noteOffSample - plugin.noteOnSample == 72000;
    render.stop();
    plugin.releaseResources();
    if (!ok) std::cerr << "worker ownership: publication=" << published
                       << " ended while parked=" << endedWhileWorkerParked
                       << " refused while parked=" << refusedWhileParked
                       << " duration=" << plugin.noteOffSample - plugin.noteOnSample << '\n';
    return ok;
}

bool testFractionalContinuousPluginTiming()
{
    using namespace humming;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    plugin.trackVoice = plugin.trackPartial = plugin.recordMidi = true;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 64});
    auto& commands = runtime.commands();
    const auto stopped = commands.executeJson(R"({"type":"stopPlayback"})");
    const auto added = commands.executeJson(
        R"({"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"1/4","notes":[{"beatOffset":"0/1","duration":"19/4","kind":"singleNote","notation":"E1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"1/2","duration":"1/2","kind":"singleNote","notation":"F1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]},{"timeSignature":"1/4","notes":[{"beatOffset":"1/2","duration":"1/2","kind":"singleNote","notation":"G1","articulation":"normal"}]},{"timeSignature":"1/4","notes":[]}]}]})");
    const auto first = added["inserted"][0]["id"].toString().toStdString();
    const auto third = added["inserted"][2]["id"].toString().toStdString();
    const auto tempo = commands.executeJson(
        R"({"type":"updateTempoMap","expectedRevision":1,"defaultBpm":140,"upsertPoints":[{"position":{"measureId":")" +
        third + R"(","beatOffset":"1/2"},"bpm":105}],"deletePoints":[]})");
    if (!stopped["error"].isVoid() || static_cast<int>(added["revision"]) != 1 ||
        static_cast<int>(tempo["revision"]) != 2)
    {
        std::cerr << "fractional plugin fixture: " << juce::JSON::toString(added)
                  << ' ' << juce::JSON::toString(tempo) << '\n';
        return false;
    }
    FixedBlockObserver observer(plugin);
    PluginRender render(plugin, &runtime, &observer);
    plugin.observedRender = &render;
    render.start();
    const auto started = commands.executeJson(
        R"({"type":"startPlayback","position":{"measureId":")" + first + R"(","beatOffset":"0/1"}})");
    bool ok = started["error"].isVoid() &&
        waitFor([&] {
            return plugin.noteOnReturned.load() && plugin.sampleCount > plugin.noteOnSample + 120000;
        }, 6000);
    render.stop();
    plugin.releaseResources();

    // At 48 kHz: one beat is 144000/7 samples at 140 BPM, then 192000/7
    // at 105 BPM from beat 5/2. Integrate from beat zero and round only once:
    // F1 on = 360000/7 -> 51429, off = 456000/7 -> 65143;
    // G1 on = 744000/7 -> 106286; held E1 off at beat 19/4 is
    // 792000/7 -> 113143; G1 off at beat 5 is 840000/7 = 120000.
    // A single-note selection is exactly 48 samples before its trigger.
    const std::array<FakePlugin::ObservedMidi, 12> expected{{
        {-48, true, 17}, {0, false, 17}, {0, true, 40},
        {51381, true, 17}, {51429, false, 17}, {51429, true, 41}, {65143, false, 41},
        {106238, true, 17}, {106286, false, 17}, {106286, true, 43},
        {113143, false, 40}, {120000, false, 43}}};
    ok &= !render.failed() && !plugin.recordingOverflow &&
          plugin.recordedCount == expected.size() && plugin.noteOnCount == 1 && plugin.noteOffCount == 1 &&
          plugin.noteOffSample - plugin.noteOnSample == 113143 &&
          plugin.refusedAtNoteOn == plugin.refusedAtNoteOff &&
          observer.boundaryObserved && !observer.invalid;
    for (std::size_t i = 0; i < expected.size() && i < plugin.recordedCount; ++i)
        ok &= plugin.recorded[i].sample - plugin.noteOnSample == expected[i].sample &&
              plugin.recorded[i].on == expected[i].on && plugin.recorded[i].key == expected[i].key;
    if (!ok)
    {
        std::cerr << "fractional plugin timing: duration=" << plugin.noteOffSample - plugin.noteOnSample
                  << " refused=" << plugin.refusedAtNoteOn << "->" << plugin.refusedAtNoteOff << '\n';
        for (const auto& event : std::span(plugin.recorded).first(plugin.recordedCount))
            std::cerr << event.sample - plugin.noteOnSample << (event.on ? " on " : " off ") << event.key << '\n';
    }
    return ok;
}

bool testShutdownDuringFailedRender()
{
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-failure-shutdown-state.bin");
    if (file.exists() || !file.replaceWithText("old")) return false;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    humming::PluginRender render(plugin);
    std::atomic<bool> entered{false}, release{false}, done{false}, shutdownReturned{false};
    std::atomic<bool> waited{false};
    std::string error;
    humming::PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock& data, const juce::File& destination) {
            entered = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return humming::writePluginState(data, destination);
        });
    render.start();
    std::thread save([&] {
        try { state.save(); }
        catch (const humming::ScoreError& e) { error = e.code; }
        done = true;
    });
    bool ok = waitFor([&] { return entered.load(); });
    plugin.throwNext = true;
    ok &= waitFor([&] { return render.failed(); }) && !done && state.busy();
    std::thread unblock([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        waited = !shutdownReturned && !done;
        release = true;
    });
    state.shutdown();
    shutdownReturned = true;
    unblock.join();
    save.join();
    juce::MemoryBlock saved;
    ok &= waited && error.empty() && file.loadFileAsData(saved) &&
          saved.getSize() == sizeof(plugin.value) &&
          std::memcmp(saved.getData(), &plugin.value, sizeof(plugin.value)) == 0;
    render.stop();
    plugin.releaseResources();
    return file.deleteFile() && ok;
}

bool testFailureCloseReportsPendingWrite()
{
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-failure-close-state.bin");
    if (file.exists() || !file.replaceWithText("old")) return false;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    humming::PluginRender render(plugin);
    std::atomic<bool> entered{false}, release{false}, done{false};
    std::atomic<int> writes{0};
    std::string saveError, closeError, closeMessage;
    bool closed = false;
    humming::PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
            ++writes;
            entered = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return {false, "PluginStateRecoveryRequired", "preserve candidates"};
        });
    render.start();
    std::thread save([&] {
        try { state.save(); }
        catch (const humming::ScoreError& e) { saveError = e.code; }
        done = true;
    });
    bool ok = waitFor([&] { return entered.load(); });
    plugin.throwNext = true;
    ok &= waitFor([&] { return render.failed(); });
    state.finishPendingAndClose([&](const std::string& code, const std::string& message) {
        closeError = code;
        closeMessage = message;
        closed = true;
    });
    ok &= !closed && !done;
    release = true;
    ok &= waitFor([&] { return closed && done.load(); }, 16000);
    save.join();
    ok &= closeError == "PluginStateRecoveryRequired" && closeMessage == "preserve candidates" &&
          saveError == closeError && writes == 1 && file.loadFileAsString() == "old";
    closed = false;
    state.finishPendingAndClose([&](const std::string& code, const std::string&) {
        closeError = code;
        closed = true;
    });
    ok &= closed && closeError == "PluginStateRecoveryRequired" && writes == 1;
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    return file.deleteFile() && ok;
}

bool testCancelCloseKeepsPendingWrite()
{
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-cancel-close-state.bin");
    if (file.exists() || !file.replaceWithText("old")) return false;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    humming::PluginRender render(plugin);
    std::atomic<bool> entered{false}, release{false};
    std::atomic<int> writes{0};
    bool closed = false;
    humming::PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock& data, const juce::File& destination) {
            ++writes;
            entered = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return humming::writePluginState(data, destination);
        });
    render.start();
    state.saveAndClose([&](const std::string&, const std::string&) { closed = true; });
    bool ok = waitFor([&] { return entered.load(); });
    plugin.throwNext = true;
    ok &= waitFor([&] { return render.failed(); });
    bool accepted = false, completed = false;
    state.finishPendingAndClose([&](const std::string&, const std::string&) {
        completed = true;
        if (accepted) closed = true;
    });
    release = true;
    ok &= waitFor([&] { return completed && !state.busy(); }) && !closed && writes == 1;
    juce::MemoryBlock saved;
    ok &= file.loadFileAsData(saved) && saved.getSize() == sizeof(plugin.value) &&
          std::memcmp(saved.getData(), &plugin.value, sizeof(plugin.value)) == 0;
    state.finishPendingAndClose([&](const std::string& code, const std::string&) {
        closed = code.empty();
    });
    ok &= closed && writes == 1;
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    return file.deleteFile() && ok;
}

bool testFailureBeforeCloseIsReported()
{
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-completed-failure-state.bin");
    if (file.exists() || !file.replaceWithText("old")) return false;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    humming::PluginRender render(plugin);
    std::atomic<bool> entered{false}, release{false}, done{false};
    std::string saveError, closeError, closeMessage;
    bool closed = false;
    humming::PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
            entered = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return {false, "PluginStateRecoveryRequired", "preserve candidates"};
        });
    render.start();
    std::thread save([&] {
        try { state.save(); }
        catch (const humming::ScoreError& e) { saveError = e.code; }
        done = true;
    });
    bool ok = waitFor([&] { return entered.load(); });
    plugin.throwNext = true;
    ok &= waitFor([&] { return render.failed(); });
    release = true;
    ok &= waitFor([&] { return done.load() && !state.busy(); }, 16000);
    save.join();
    state.finishPendingAndClose([&](const std::string& code, const std::string& message) {
        closeError = code;
        closeMessage = message;
        closed = true;
    });
    ok &= closed && saveError == "PluginStateRecoveryRequired" &&
          closeError == saveError && closeMessage == "preserve candidates" &&
          file.loadFileAsString() == "old";
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    return file.deleteFile() && ok;
}

bool testRecoveryBeforeNormalCloseIsReported(int failure)
{
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(
        failure == 2 ? "synthetic-allocation-writer-state.bin" :
        failure == 1 ? "synthetic-throwing-writer-state.bin" : "synthetic-completed-recovery-state.bin");
    const auto marker = humming::pluginStateRecoveryPath(file);
    if (marker.exists()) return false;
    if (file.exists() || !file.replaceWithText("old")) return false;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    humming::PluginRender render(plugin);
    std::atomic<bool> done{false};
    std::atomic<int> writes{0};
    std::string saveError, closeError, closeMessage;
    bool closed = false;
    humming::PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
            ++writes;
            if (failure)
            {
                if (!marker.createDirectory().wasOk()) throw std::runtime_error("marker creation failed");
                if (failure == 2) throw std::bad_alloc();
                throw std::runtime_error("writer outcome unknown");
            }
            return {false, "PluginStateRecoveryRequired", "preserve candidates"};
        });
    render.start();
    std::thread save([&] {
        try { state.save(); }
        catch (const humming::ScoreError& e) { saveError = e.code; }
        done = true;
    });
    bool ok = waitFor([&] { return done.load() && !state.busy(); }, 16000);
    save.join();
    state.saveAndClose([&](const std::string& code, const std::string& message) {
        closeError = code;
        closeMessage = message;
        closed = true;
    });
    ok &= closed && saveError == "PluginStateRecoveryRequired" &&
          closeError == saveError &&
          (failure ? closeMessage.find(file.getFullPathName().toStdString()) != std::string::npos &&
                    closeMessage.find(marker.getFullPathName().toStdString()) != std::string::npos &&
                    marker.isDirectory()
                  : closeMessage == "preserve candidates") &&
          writes == 1 && file.loadFileAsString() == "old";
    closed = false;
    closeError.clear();
    state.saveAndClose([&](const std::string& code, const std::string&) {
        closeError = code;
        closed = true;
    });
    ok &= closed && closeError == "PluginStateRecoveryRequired" && writes == 1;
    done = false;
    saveError.clear();
    std::thread retry([&] {
        try { state.save(); }
        catch (const humming::ScoreError& e) { saveError = e.code; }
        done = true;
    });
    ok &= waitFor([&] { return done.load(); });
    retry.join();
    ok &= saveError == "PluginStateRecoveryRequired" && writes == 1;
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    const bool removedMarker = !failure || marker.deleteFile();
    return file.deleteFile() && removedMarker && ok;
}

bool testPlaybackReceipt(bool failProcess)
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"1/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}},
        {"1/4", {}}}}}, 0);
    profile.singleMaxPitch = 40;
    std::atomic<bool> releaseRead{false};
    PlaybackRuntimeOptions options{profile, 48000, 96, 1, 16};
    options.beforeContinuationRead = [&] {
        while (!releaseRead.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    PlaybackRuntime runtime(stream, std::move(options));
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    plugin.holdNoteOn = true;
    plugin.holdNoteOff = true;
    plugin.throwNoteOff = failProcess;
    PluginRender render(plugin, &runtime);
    render.start();
    const auto start = runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                          measures.inserted[0].id + R"(","beatOffset":"0/1"}})");
    bool ok = start["error"].isVoid();
    const bool noteOnEntered = waitFor([&] { return plugin.noteOn.load(); }, 6000);
    ok &= noteOnEntered && runtime.lastError().empty();
    try
    {
        // Simulate a later storage change after preflight while the first NoteOn is in flight.
        if (noteOnEntered)
            stream.applyScoreBatch({ReplaceMeasureRange{measures.inserted[1].id, 1, {
                {"1/4", {{"0/1", "1/1", "singleNote", "F1", "normal"}}}}}}, 1);
    }
    catch (...)
    {
        releaseRead = true;
        plugin.holdNoteOn = false;
        plugin.holdNoteOff = false;
        render.stop();
        plugin.releaseResources();
        throw;
    }
    releaseRead = true;
    plugin.holdNoteOn = false;
    ok &= waitFor([&] { return plugin.noteOnReturned && !runtime.lastError().empty(); }, 6000);
    ok &= waitFor([&] { return plugin.noteOffEntered.load(); }, 6000);
    const auto failed = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
    ok &= failed["state"] == "Stopped" && failed["lastError"]["code"] == "UnsupportedNotation" &&
          static_cast<int>(failed["lastError"]["revision"]) == 2 &&
          failed["lastError"]["details"][0]["measureId"] == juce::String(measures.inserted[1].id) &&
          !plugin.noteOffReturned && !plugin.laterNoteOn && plugin.noteOffBlockSize > 0 &&
          plugin.noteOffBlockSize <= 512 && plugin.noteOffOffset == 0;
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    ok &= runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["lastError"]["code"] == "UnsupportedNotation" &&
          !plugin.noteOffReturned && !runtime.shutdownReady();
    plugin.holdNoteOff = false;
    if (failProcess)
    {
        ok &= waitFor([&] {
            const auto status = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
            return render.failed() && status["state"] == "Stopped" && status["lastError"]["code"] == "InternalError";
        }) && !plugin.noteOffReturned;
        ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
        ok &= !runtime.shutdownReady() &&
              runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["lastError"]["code"] == "InternalError";
    }
    else
    {
        ok &= waitFor([&] { return plugin.noteOffReturned && runtime.lastError().empty() && runtime.shutdownReady(); }, 6000);
        const auto blocks = render.blocks();
        ok &= waitFor([&] { return render.blocks() > blocks; }) && !render.failed();
    }
    plugin.holdNoteOff = false;
    render.stop();
    plugin.releaseResources();
    return ok;
}

bool testStopDuringNoteOnAndSuspend(bool failProcess)
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto measures = stream.applyScoreBatch({AppendMeasures{{
        {"4/4", {{"0/1", "3/1", "singleNote", "E1", "normal"}}}}}}, 0);
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    plugin.holdNoteOn = true;
    plugin.throwNoteOn = failProcess;
    PluginRender render(plugin, &runtime);
    render.start();
    const auto start = runtime.commands().executeJson(R"({"type":"startPlayback","position":{"measureId":")" +
                          measures.inserted[0].id + R"(","beatOffset":"0/1"}})");
    bool ok = start["error"].isVoid();
    ok &= waitFor([&] { return plugin.noteOn.load(); }, 6000);
    render.requestSuspend();
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    ok &= !render.suspended() && !runtime.shutdownReady() && !plugin.noteOffEntered;
    plugin.holdNoteOn = false;
    if (failProcess)
    {
        ok &= waitFor([&] {
            const auto status = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
            return render.failed() && status["state"] == "Stopped" && status["lastError"]["code"] == "InternalError";
        }, 6000);
        ok &= !runtime.shutdownReady() && !plugin.noteOffEntered;
        ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
        ok &= !runtime.shutdownReady() && !runtime.lastError().empty();
        render.stop();
        bool rejectedRestart = false;
        try { render.start(); }
        catch (const std::logic_error&) { rejectedRestart = true; }
        ok &= rejectedRestart;
        plugin.releaseResources();
        return ok;
    }

    ok &= waitFor([&] { return render.suspended(); }, 6000);
    ok &= !runtime.shutdownReady() && !plugin.noteOffEntered;
    render.resume();
    ok &= waitFor([&] { return plugin.noteOffReturned && runtime.shutdownReady(); }, 6000);
    ok &= !render.failed();
    render.stop();
    plugin.releaseResources();
    return ok;
}

bool testSilenceStartsAfterStopReceipt()
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
    FakePlugin plugin;
    plugin.silentOutput = true;
    plugin.prepareToPlay(48000, 512);
    PluginRender render(plugin, &runtime);
    render.start();
    bool ok = waitFor([&] { return render.observedSilent(); }, 5000);
    plugin.hold = true;
    ok &= waitFor([&] { return plugin.active.load(); });
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    ok &= render.observedSilent() && !runtime.shutdownReady();
    plugin.hold = false;
    ok &= waitFor([&] { return runtime.shutdownReady(); });
    ok &= !render.observedSilent();
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    render.stop();
    plugin.releaseResources();
    return ok;
}

bool testSafeCaptureGate()
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    const auto id = stream.applyScoreBatch({AppendMeasures{{{"4/4", {}}}}}, 0).inserted[0].id;
    const auto start = R"({"type":"startPlayback","position":{"measureId":")" + id +
                       R"(","beatOffset":"0/1"}})";
    CaptureGate gate;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16}, nullptr, &gate);
    FakePlugin plugin;
    plugin.silentOutput = true;
    plugin.prepareToPlay(48000, 512);
    PluginRender render(plugin, &runtime);
    std::atomic<int> writes{0};
    std::atomic<bool> holdWriter{false}, writerEntered{false};
    PluginStateCoordinator state(plugin, render, juce::File::createTempFile(".state"),
        [&](const juce::MemoryBlock&, const juce::File&) {
            ++writes;
            writerEntered = true;
            while (holdWriter) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return PluginStateWriteResult(true);
        }, &runtime, &gate);
    render.start();
    auto save = [&] {
        std::atomic<bool> done{false};
        std::string error;
        std::thread thread([&] {
            try { state.save(); }
            catch (const ScoreError& e) { error = e.code; }
            done = true;
        });
        const bool finished = waitFor([&] { return done.load(); }, 5000);
        thread.join();
        return finished ? error : "timeout";
    };
    const auto initialError = save();
    bool ok = initialError == "PluginStateNotStopped" && plugin.stateCalls == 0;
    if (!ok) std::cerr << "initial capture error: " << initialError << '\n';
    auto priorStop = gate.tryMutation();
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto pendingStatus = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
    ok &= pendingStatus["state"] == "WaitingForData" && pendingStatus["lastError"].isVoid();
    const auto pendingInitial = save();
    if (pendingInitial != "PluginStateNotStopped") std::cerr << "pending initial: " << pendingInitial << '\n';
    ok &= priorStop.has_value() && pendingInitial == "PluginStateNotStopped";
    auto stopReceipt = std::make_shared<CloseReceipt>();
    ok &= state.submitClose(CloseMode::saveAndClose, stopReceipt) == CloseSubmit::accepted &&
          stopReceipt->ready() && stopReceipt->result().code == "PluginStateNotStopped";
    if (!ok) std::cerr << "initial close classification: " << stopReceipt->result().code
                       << " prior=" << priorStop.has_value()
                       << " status=" << runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"].toString() << '\n';
    priorStop.reset();
    ok &= waitFor([&] { return runtime.shutdownReady() && gate.tryMutation().has_value(); }, 5000);
    auto laterStop = gate.tryMutation();
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    const auto pendingStopped = save();
    if (pendingStopped != "PluginStateNotSilent") std::cerr << "pending stopped: " << pendingStopped << '\n';
    ok &= laterStop.has_value() && pendingStopped == "PluginStateNotSilent";
    std::string closeError;
    state.saveAndClose([&](const std::string& code, const std::string&) { closeError = code; });
    ok &= closeError == "PluginStateNotSilent";
    if (closeError != "PluginStateNotSilent") std::cerr << "pending close: " << closeError << '\n';
    laterStop.reset();
    ok &= waitFor([&] { return runtime.shutdownReady() && gate.tryMutation().has_value(); }, 5000);
    const auto silentError = save();
    if (silentError != "PluginStateNotSilent" || plugin.stateCalls != 0)
        std::cerr << "silence capture error: " << silentError << '\n';
    ok &= silentError == "PluginStateNotSilent" && plugin.stateCalls == 0;
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    plugin.parameter->setValueNotifyingHost(0.5f);
    ok &= !render.observedSilent() && save() == "PluginStateNotSilent" && plugin.stateCalls == 0;
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    const auto successError = save();
    if (!successError.empty() || plugin.stateCalls != 1 || writes != 1)
        std::cerr << "ready capture error: " << successError << '\n';
    ok &= successError.empty() && plugin.stateCalls == 1 && writes == 1;
    auto prior = gate.tryMutation();
    std::atomic<bool> cancelledDone{false};
    std::string cancelledError;
    std::thread cancelledSave([&] {
        try { state.save(); }
        catch (const ScoreError& e) { cancelledError = e.code; }
        cancelledDone = true;
    });
    ok &= prior.has_value() && waitFor([&] { return state.busy(); });
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    prior.reset();
    ok &= waitFor([&] { return cancelledDone.load(); }, 5000);
    cancelledSave.join();
    ok &= cancelledError == "PluginStateNotSilent" && plugin.stateCalls == 1 && writes == 1;
    if (cancelledError != "PluginStateNotSilent") std::cerr << "cancelled save: " << cancelledError << '\n';
    ok &= waitFor([&] { return runtime.shutdownReady() && gate.tryMutation().has_value(); }, 5000);
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    plugin.stateEntered = false;
    plugin.holdState = true;
    plugin.pumpState = true;
    writerEntered = false;
    holdWriter = true;
    std::atomic<bool> captureChecks{false}, done{false};
    std::string captureError;
    std::thread controller([&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!plugin.stateEntered && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (plugin.stateEntered)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const bool held = plugin.stateRunning && render.suspended() && state.busy() && !writerEntered;
            const auto before = runtime.commands().executeJson(start);
            const auto stop = runtime.commands().executeJson(R"({"type":"stopPlayback"})");
            const auto after = runtime.commands().executeJson(start);
            captureChecks = held && before["error"]["code"] == "PluginStateBusy" && stop["error"].isVoid() &&
                            after["error"]["code"] == "PluginStateBusy";
        }
        plugin.holdState = false;
    });
    std::thread capture([&] {
        try { state.save(); }
        catch (const ScoreError& e) { captureError = e.code; }
        done = true;
    });
    const bool writing = waitFor([&] { return writerEntered.load(); }, 6000);
    controller.join();
    ok &= writing && captureChecks && !done && !plugin.stateOverlap;
    const auto anotherSave = save();
    ok &= anotherSave == "PluginStateBusy";
    ok &= waitFor([&] { return runtime.shutdownReady() && gate.tryMutation().has_value(); }, 5000);
    ok &= runtime.commands().executeJson(start)["error"].isVoid();
    holdWriter = false;
    ok &= waitFor([&] { return done.load(); }, 5000);
    capture.join();
    ok &= captureError.empty() && writes == 2 && !plugin.stateOverlap;
    if (!ok) std::cerr << "capture integration checks failed; error=" << captureError
                       << " writing=" << writing << " captureChecks=" << captureChecks.load()
                       << " overlap=" << plugin.stateOverlap.load() << " writes=" << writes.load() << '\n';
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    return ok;
}

bool testPcmSaveContinuity(bool writeFailure)
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    CaptureGate gate;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16}, nullptr, &gate);
    FakePlugin plugin;
    plugin.silentOutput = true;
    plugin.prepareToPlay(48000, 512);
    PcmQueue pcm;
    PluginRender render(plugin, &runtime, &pcm);
    const auto file = juce::File::createTempFile(".state");
    if (!file.replaceWithText("old")) return false;
    std::atomic<bool> writerEntered{false}, releaseWriter{false}, saved{false};
    PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock& block, const juce::File& destination) {
            writerEntered = true;
            while (!releaseWriter) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return writeFailure ? PluginStateWriteResult(false) : writePluginState(block, destination);
        }, &runtime, &gate);
    render.start();
    bool ok = runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid() &&
              waitFor([&] { return runtime.shutdownReady() && render.observedSilent(); }, 6000);
    if (!ok)
    {
        state.shutdown();
        render.stop();
        plugin.releaseResources();
        file.deleteFile();
        return false;
    }
    pcm.subscribe(1);
    const auto droppedBefore = pcm.dropped();
    std::atomic<bool> normalReady{false}, observed{false}, controllerDone{false};
    std::thread controller([&] {
        std::uint64_t received = 0, last = 0;
        bool seen = false, checks = true;
        auto consume = [&] {
            PcmQueue::Block block;
            if (!pcm.pop(block)) return false;
            checks &= block.generation == 1 && block.position % PcmQueue::frames == 0 &&
                      (!seen || block.position == last + PcmQueue::frames);
            for (const auto sample : block.samples)
                checks &= std::isfinite(sample) && sample == 0.0f;
            seen = true;
            last = block.position;
            ++received;
            return true;
        };
        auto until = [&](const auto& condition) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
            while (!condition() && std::chrono::steady_clock::now() < deadline)
                if (!consume()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return condition();
        };
        auto frames = [&](std::uint64_t count) {
            const auto target = received + count;
            return until([&] { return received >= target; });
        };
        checks &= frames(4);
        normalReady = true;
        const bool entered = until([&] { return plugin.stateEntered.load(); });
        checks &= entered;
        if (entered)
        {
            while (consume()) {}
            const auto beforeCapture = render.blocks();
            checks &= frames(8);
            checks &= plugin.stateRunning && render.suspended() && !writerEntered &&
                      render.blocks() == beforeCapture && !plugin.stateOverlap &&
                      runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped";
        }
        plugin.holdState = false;
        const bool writing = until([&] { return writerEntered.load(); });
        checks &= writing;
        if (writing)
        {
            const auto beforeWrite = render.blocks();
            const auto messageDelivered = std::make_shared<std::atomic<bool>>(false);
            checks &= juce::MessageManager::callAsync([messageDelivered] { *messageDelivered = true; });
            checks &= frames(8);
            checks &= until([&] { return render.blocks() >= beforeWrite + 3; });
            checks &= until([&] { return messageDelivered->load(); });
            checks &= !render.suspended() && state.busy() && !saved &&
                      file.loadFileAsString() == "old" &&
                      runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})")["state"] == "Stopped";
        }
        releaseWriter = true;
        checks &= until([&] { return saved.load(); });
        checks &= frames(4);
        observed = checks && pcm.dropped() == droppedBefore;
        controllerDone = true;
    });
    ok &= waitFor([&] { return normalReady.load(); }, 8000);
    plugin.stateEntered = false;
    plugin.holdState = true;
    std::string error;
    std::thread save([&] {
        try { state.save(); }
        catch (const ScoreError& e) { error = e.code; }
        catch (...) { error = "unexpected exception"; }
        saved = true;
    });
    ok &= waitFor([&] { return saved.load() && controllerDone.load(); }, 30000);
    plugin.holdState = false;
    releaseWriter = true;
    controller.join();
    ok &= waitFor([&] { return saved.load(); }, 16000);
    save.join();
    juce::MemoryBlock result;
    ok &= observed && !plugin.stateOverlap && error == (writeFailure ? "PluginStateError" : "");
    if (writeFailure) ok &= file.loadFileAsString() == "old";
    else ok &= file.loadFileAsData(result) && result.getSize() == sizeof(plugin.value) &&
               std::memcmp(result.getData(), &plugin.value, sizeof(plugin.value)) == 0;
    if (!ok)
        std::cerr << "PCM save continuity failed; writeFailure=" << writeFailure
                  << " observed=" << observed.load() << " error=" << error
                  << " dropped=" << pcm.dropped() - droppedBefore << '\n';
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    ok &= file.deleteFile();
    return ok;
}

bool testCaptureShutdown()
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    CaptureGate gate;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16}, nullptr, &gate);
    FakePlugin plugin;
    plugin.silentOutput = true;
    plugin.prepareToPlay(48000, 512);
    PluginRender render(plugin, &runtime);
    std::atomic<int> writes{0};
    auto writer = [&](const juce::MemoryBlock&, const juce::File&) {
        ++writes;
        return PluginStateWriteResult(true);
    };
    bool ok = true;
    {
        PluginStateCoordinator state(plugin, render, juce::File::createTempFile(".state"), writer, &runtime, &gate);
        auto prior = gate.tryMutation();
        auto receipt = std::make_shared<CloseReceipt>();
        ok &= prior.has_value() && state.submitClose(CloseMode::saveAndClose, receipt) == CloseSubmit::accepted;
        state.shutdown();
        prior.reset();
        ok &= receipt->ready() && receipt->result().code == "PluginStateUnavailable" &&
              gate.tryMutation().has_value();
    }
    render.start();
    ok &= runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    ok &= waitFor([&] { return runtime.shutdownReady() && gate.tryMutation().has_value(); }, 5000);
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    PluginStateCoordinator state(plugin, render, juce::File::createTempFile(".state"), writer, &runtime, &gate);
    plugin.holdState = true;
    plugin.pumpState = true;
    std::atomic<bool> done{false}, shutdownReturned{false}, held{false};
    std::string error;
    std::thread controller([&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!plugin.stateEntered && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (plugin.stateEntered)
        {
            juce::MessageManager::callAsync([&] {
                state.shutdown();
                shutdownReturned = true;
            });
            while (!shutdownReturned && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            held = shutdownReturned && plugin.stateRunning && render.suspended() &&
                   state.busy() && !gate.tryMutation().has_value();
        }
        plugin.holdState = false;
    });
    std::thread save([&] {
        try { state.save(); }
        catch (const ScoreError& e) { error = e.code; }
        done = true;
    });
    ok &= waitFor([&] { return done.load(); }, 7000);
    controller.join();
    save.join();
    ok &= held && error == "PluginStateUnavailable" && !plugin.stateOverlap &&
          writes == 0 && gate.tryMutation().has_value();
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    return ok;
}

bool testCaptureChangeNotification()
{
    using namespace humming;
    HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
    HummingbirdMidi converter(profile);
    ScoreStream stream(":memory:", converter.capabilities());
    CaptureGate gate;
    PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16}, nullptr, &gate);
    FakePlugin plugin;
    plugin.silentOutput = true;
    plugin.prepareToPlay(48000, 512);
    PluginRender render(plugin, &runtime);
    std::atomic<int> writes{0};
    PluginStateCoordinator state(plugin, render, juce::File::createTempFile(".state"),
        [&](const juce::MemoryBlock&, const juce::File&) {
            ++writes;
            return PluginStateWriteResult(true);
        }, &runtime, &gate);
    render.start();
    bool ok = runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid();
    ok &= waitFor([&] { return runtime.shutdownReady() && gate.tryMutation().has_value(); }, 5000);
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    plugin.notifyDuringState = true;
    std::atomic<bool> done{false};
    std::string error;
    std::thread save([&] {
        try { state.save(); }
        catch (const ScoreError& e) { error = e.code; }
        done = true;
    });
    ok &= waitFor([&] { return done.load(); }, 5000);
    save.join();
    ok &= error == "PluginStateNotSilent" && writes == 0 && plugin.stateCalls == 1;
    if (!ok) std::cerr << "capture notification error=" << error << " writes=" << writes << '\n';
    plugin.notifyDuringState = false;
    ok &= waitFor([&] { return render.observedSilent(); }, 5000);
    done = false;
    error.clear();
    std::thread retry([&] {
        try { state.save(); }
        catch (const ScoreError& e) { error = e.code; }
        done = true;
    });
    ok &= waitFor([&] { return done.load(); }, 5000);
    retry.join();
    ok &= error.empty() && writes == 1 && plugin.stateCalls == 2;
    state.shutdown();
    render.stop();
    plugin.releaseResources();
    return ok;
}

bool testStateLock()
{
    const auto state = juce::File::createTempFile(".state");
    const juce::File lock(state.getFullPathName() + ".humming-stream.lock");
    if (lock.exists() || !lock.replaceWithText("preserve")) return false;
    const auto childCommand = "\"" + juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName() +
                              "\" --try-state-lock \"" + state.getFullPathName() + "\"";
    bool ok = true;
    {
        humming::PluginStateLock first(state);
        juce::ChildProcess child;
        ok &= child.start(childCommand) && child.waitForProcessToFinish(10000) && child.getExitCode() == 1;
    }
    {
        juce::ChildProcess child;
        ok &= child.start(childCommand) && child.waitForProcessToFinish(10000) && child.getExitCode() == 0;
    }
    ok &= lock.loadFileAsString() == "preserve";
    ok &= lock.deleteFile();
    if (state.exists()) ok &= state.deleteFile();
    return ok;
}

bool testCloseReceipt()
{
    using namespace humming;
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-close-receipt-state.bin");
    if (file.exists() || !file.replaceWithText("old")) return false;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    PluginRender render(plugin);
    std::atomic<int> writes{0};
    std::atomic<bool> entered{false}, release{false}, done{false};
    std::string saveError;
    PluginStateCoordinator state(plugin, render, file,
        [&](const juce::MemoryBlock&, const juce::File&) -> PluginStateWriteResult {
            ++writes;
            entered = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return {false, "PluginStateRecoveryRequired", "preserve candidates"};
        });
    render.start();
    bool ok = true;
    auto empty = std::make_shared<CloseReceipt>();
    bool threw = false;
    setFinishCommitHookForTest([] { throw std::bad_alloc(); });
    try { state.submitClose(CloseMode::finishPendingOnly, empty, true); }
    catch (const std::bad_alloc&) { threw = true; }
    setFinishCommitHookForTest({});
    ok &= threw && !empty->ready() &&
          state.submitClose(CloseMode::finishPendingOnly, empty) == CloseSubmit::accepted &&
          empty->ready() && empty->result().code.empty() && writes == 0;
    ok &= state.submitClose(CloseMode::finishPendingOnly, empty) == CloseSubmit::busy;

    std::thread save([&] {
        try { state.save(); }
        catch (const ScoreError& e) { saveError = e.code; }
        done = true;
    });
    ok &= waitFor([&] { return entered.load(); });
    auto receipt = std::make_shared<CloseReceipt>();
    ok &= state.submitClose(CloseMode::finishPendingOnly, receipt) == CloseSubmit::accepted &&
          !receipt->ready();
    auto other = std::make_shared<CloseReceipt>();
    ok &= state.submitClose(CloseMode::saveAndClose, other) == CloseSubmit::busy && !other->ready();
    bool callbackCalled = false;
    std::string callbackError;
    ok &= state.finishPendingAndClose([&](const std::string& code, const std::string&) {
        callbackError = code;
        callbackCalled = true;
    }, true);
    ok &= !state.finishPendingAndClose([](const std::string&, const std::string&) {}, true);
    int publicationAttempts = 0;
    setFinishCommitHookForTest([&] { if (++publicationAttempts == 1) throw std::bad_alloc(); });
    release = true;
    ok &= waitFor([&] { return receipt->ready() && done.load(); }, 16000);
    save.join();
    setFinishCommitHookForTest({});
    ok &= callbackCalled && callbackError == "PluginStateRecoveryRequired" &&
          publicationAttempts >= 2 && writes == 1 &&
          saveError == "PluginStateRecoveryRequired" &&
          receipt->result().code == saveError && receipt->result().message == "preserve candidates";

    auto immediate = std::make_shared<CloseReceipt>();
    threw = false;
    setFinishCommitHookForTest([] { throw std::bad_alloc(); });
    try { state.submitClose(CloseMode::saveAndClose, immediate); }
    catch (const std::bad_alloc&) { threw = true; }
    setFinishCommitHookForTest({});
    ok &= threw && !immediate->ready() &&
          state.submitClose(CloseMode::saveAndClose, immediate, true) == CloseSubmit::accepted &&
          immediate->ready() && immediate->result().code == "PluginStateRecoveryRequired" &&
          immediate->result().message == "preserve candidates" && writes == 1 &&
          file.loadFileAsString() == "old";
    std::string sealedRecoveryCode;
    std::thread sealedRecovery([&] {
        try { state.save(); }
        catch (const ScoreError& e) { sealedRecoveryCode = e.code; }
    });
    sealedRecovery.join();
    ok &= sealedRecoveryCode == "PluginStateRecoveryRequired" && state.releaseCloseSeal(immediate);
    state.shutdown();
    {
        std::atomic<int> sealedWrites{0};
        std::atomic<bool> saveDone{false};
        std::string blockedCode;
        PluginStateCoordinator sealedState(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) {
                ++sealedWrites;
                return PluginStateWriteResult(true);
            });
        auto sealed = std::make_shared<CloseReceipt>();
        auto otherSeal = std::make_shared<CloseReceipt>();
        ok &= sealedState.submitClose(CloseMode::finishPendingOnly, sealed, true) == CloseSubmit::accepted &&
              sealed->ready() && sealed->result().code.empty() &&
              sealedState.submitClose(CloseMode::saveAndClose, otherSeal) == CloseSubmit::busy &&
              !sealedState.releaseCloseSeal(otherSeal) &&
              !sealedState.finishPendingAndClose([](const std::string&, const std::string&) {});
        std::thread blockedSave([&] {
            try { sealedState.save(); }
            catch (const ScoreError& e) { blockedCode = e.code; }
        });
        blockedSave.join();
        FailureCloseOwner cancelledOwner;
        ok &= cancelledOwner.begin() && cancelledOwner.submission(cancelledOwner.operation(), true) &&
              cancelledOwner.answer(cancelledOwner.epoch(), false) &&
              cancelledOwner.acceptResult(cancelledOwner.operation(),
                                          std::shared_ptr<const CloseResult>(sealed, &sealed->result()));
        cancelledOwner.pump();
        cancelledOwner.pump();
        ok &= blockedCode == "PluginStateUnavailable" && sealedWrites == 0 &&
              cancelledOwner.cancelledAndSettled() && sealedState.releaseCloseSeal(sealed) &&
              cancelledOwner.clearCancelled() && !sealedState.releaseCloseSeal(sealed);
        std::string laterCode;
        std::thread laterSave([&] {
            try { sealedState.save(); }
            catch (const ScoreError& e) { laterCode = e.code; }
            saveDone = true;
        });
        ok &= waitFor([&] { return saveDone.load(); });
        laterSave.join();
        ok &= laterCode.empty() && sealedWrites == 1;
        sealedState.shutdown();
    }
    {
        PluginRender failedRender(plugin);
        PluginStateCoordinator failedCommit(plugin, failedRender, file);
        auto cancelledSeal = std::make_shared<CloseReceipt>();
        FailureCloseOwner normal;
        ok &= normal.beginAutomatic() && failedCommit.submitClose(CloseMode::finishPendingOnly, cancelledSeal, true) ==
                  CloseSubmit::accepted && normal.submission(normal.operation(), true) &&
              normal.answer(normal.epoch(), true) &&
              normal.acceptResult(normal.operation(),
                                  std::shared_ptr<const CloseResult>(cancelledSeal, &cancelledSeal->result()));
        normal.pump();
        normal.pump();
        ok &= normal.claim(normal.effectId()) && failedRender.failureQuitGate().reportFailure() &&
              !failedCommit.commitSealedClose(cancelledSeal, normal, normal.operation(), normal.effectId(), false) &&
              failedCommit.releaseCloseSeal(cancelledSeal);
        failedCommit.shutdown();
    }
    {
        PluginRender finalRender(plugin);
        PluginStateCoordinator finalState(plugin, finalRender, file);
        auto staleSeal = std::make_shared<CloseReceipt>();
        ok &= finalState.submitClose(CloseMode::finishPendingOnly, staleSeal, true) == CloseSubmit::accepted &&
              finalState.releaseCloseSeal(staleSeal);
        auto finalSeal = std::make_shared<CloseReceipt>();
        FailureCloseOwner finalOwner;
        ok &= finalOwner.beginAutomatic() &&
              finalState.submitClose(CloseMode::finishPendingOnly, finalSeal, true) == CloseSubmit::accepted &&
              finalOwner.submission(finalOwner.operation(), true) && finalOwner.answer(finalOwner.epoch(), true) &&
              finalOwner.acceptResult(finalOwner.operation(),
                                      std::shared_ptr<const CloseResult>(finalSeal, &finalSeal->result()));
        finalOwner.pump();
        finalOwner.pump();
        FailureCloseOwner wrongOwner;
        ok &= wrongOwner.beginAutomatic() && wrongOwner.submission(wrongOwner.operation(), true) &&
              wrongOwner.answer(wrongOwner.epoch(), true) &&
              wrongOwner.acceptResult(wrongOwner.operation(), std::make_shared<CloseResult>());
        wrongOwner.pump();
        wrongOwner.pump();
        ok &= wrongOwner.claim(wrongOwner.effectId()) &&
              !finalState.commitSealedClose(finalSeal, wrongOwner, wrongOwner.operation(),
                                            wrongOwner.effectId(), false) &&
              !finalRender.failureQuitGate().quitCommitted();
        ok &= finalOwner.claim(finalOwner.effectId()) && !finalState.releaseCloseSeal(staleSeal) &&
              !finalState.commitSealedClose(finalSeal, finalOwner, finalOwner.operation(),
                                            finalOwner.effectId(), true) &&
              finalState.commitSealedClose(finalSeal, finalOwner, finalOwner.operation(),
                                           finalOwner.effectId(), false) &&
              finalRender.failureQuitGate().quitCommitted() && !finalState.releaseCloseSeal(finalSeal);
        finalState.shutdown();
    }
    {
        std::atomic<int> closeWrites{0};
        std::atomic<bool> closeEntered{false}, closeRelease{false};
        PluginStateCoordinator closeState(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) {
                ++closeWrites;
                closeEntered = true;
                while (!closeRelease) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return PluginStateWriteResult(true);
            });
        auto close = std::make_shared<CloseReceipt>();
        FailureCloseOwner owner;
        ok &= owner.begin();
        const auto abandoned = owner.operation();
        threw = false;
        setFinishCommitHookForTest([] { throw std::bad_alloc(); });
        try { closeState.submitClose(CloseMode::saveAndClose, close); }
        catch (const std::bad_alloc&) { threw = true; }
        setFinishCommitHookForTest({});
        ok &= threw && !close->ready() && !closeState.busy() && owner.submission(abandoned, false) &&
              owner.begin();
        const auto operation = owner.operation(), firstEpoch = owner.epoch();
        ok &= closeState.submitClose(CloseMode::saveAndClose, close) == CloseSubmit::accepted &&
              owner.submission(operation, true);
        ok &= waitFor([&] { return closeEntered.load(); }) && !close->ready();
        ok &= owner.answer(firstEpoch, false);
        owner.pump();
        ok &= owner.begin() && owner.operation() == operation && owner.answer(owner.epoch(), true);
        owner.pump();
        closeRelease = true;
        ok &= waitFor([&] { return close->ready(); }) &&
              close->result().code.empty() && closeWrites == 1;
        closeState.shutdown();
        std::weak_ptr<CloseReceipt> weakClose = close;
        ok &= owner.acceptResult(operation, std::shared_ptr<const CloseResult>(close, &close->result()));
        close.reset();
        ok &= !weakClose.expired();
        owner.pump();
        ok &= owner.effect() == FailureClose::Action::quit && owner.claim(owner.effectId());
    }
    {
        std::atomic<int> retryWrites{0};
        std::atomic<bool> retryEntered{false}, retryRelease{false}, timedOut{false};
        std::string timeoutCode;
        PluginStateCoordinator retryState(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) {
                ++retryWrites;
                retryEntered = true;
                while (!retryRelease) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return PluginStateWriteResult(true);
            });
        std::thread pendingSave([&] {
            try { retryState.save(); }
            catch (const ScoreError& e) { timeoutCode = e.code; }
            timedOut = true;
        });
        ok &= waitFor([&] { return retryEntered.load(); });
        ok &= waitFor([&] { return timedOut.load(); }, 17000);
        pendingSave.join();
        auto close = std::make_shared<CloseReceipt>();
        auto unrelated = std::make_shared<CloseReceipt>();
        ok &= timeoutCode == "PluginStateTimeout" &&
              retryState.submitClose(CloseMode::saveAndClose, close, true) == CloseSubmit::accepted &&
              !retryState.suppressCloseRetry(unrelated) && retryState.suppressCloseRetry(close) &&
              retryState.suppressCloseRetry(close) && !retryState.releaseCloseSeal(close);
        retryRelease = true;
        ok &= waitFor([&] { return close->ready(); }) &&
              close->result().code.empty() && retryWrites == 1 &&
              !retryState.suppressCloseRetry(close) && retryState.releaseCloseSeal(close);
        retryState.shutdown();
    }
    {
        std::atomic<int> captureWrites{0};
        const int before = plugin.stateCalls.load();
        plugin.throwState = true;
        PluginStateCoordinator captureFailure(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) {
                ++captureWrites;
                return PluginStateWriteResult(true);
            });
        auto captureReceipt = std::make_shared<CloseReceipt>();
        ok &= captureFailure.submitClose(CloseMode::saveAndClose, captureReceipt) == CloseSubmit::accepted;
        int attempts = 0;
        setFinishCommitHookForTest([&] { if (++attempts <= 2) throw std::bad_alloc(); });
        ok &= waitFor([&] { return captureReceipt->ready(); });
        setFinishCommitHookForTest({});
        ok &= captureReceipt->result().code == "PluginStateError" &&
              attempts >= 3 && plugin.stateCalls == before + 1 && captureWrites == 0;
        captureFailure.shutdown();
        plugin.throwState = false;
    }
    {
        const int before = plugin.stateCalls.load();
        plugin.throwState = true;
        PluginStateCoordinator captureFailure(plugin, render, file);
        auto captureReceipt = std::make_shared<CloseReceipt>();
        ok &= captureFailure.submitClose(CloseMode::saveAndClose, captureReceipt) == CloseSubmit::accepted;
        int attempts = 0;
        setFinishCommitHookForTest([&] { ++attempts; throw std::bad_alloc(); });
        ok &= waitFor([&] { return attempts > 0; }) && !captureReceipt->ready();
        setFinishCommitHookForTest({});
        captureFailure.shutdown();
        ok &= captureReceipt->ready() && captureReceipt->result().code == "PluginStateError" &&
              plugin.stateCalls == before + 1;
        plugin.throwState = false;
    }
    for (int scenario = 0; scenario < 4; ++scenario)
    {
        std::atomic<int> shutdownWrites{0};
        std::atomic<bool> started{false}, allow{false}, saveDone{false};
        std::string shutdownError;
        auto shutdownReceipt = std::make_shared<CloseReceipt>();
        {
            PluginStateCoordinator stopping(plugin, render, file,
                [&](const juce::MemoryBlock&, const juce::File&) -> PluginStateWriteResult {
                    ++shutdownWrites;
                    started = true;
                    while (!allow) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (scenario == 1) return true;
                    if (scenario == 2) return {false, "PluginStateError", "writer failed"};
                    return {false, "PluginStateRecoveryRequired", "preserve during shutdown"};
                });
            std::thread waiting;
            if (scenario != 0)
            {
                waiting = std::thread([&] {
                    try { stopping.save(); }
                    catch (const ScoreError& e) { shutdownError = e.code; }
                    saveDone = true;
                });
                ok &= waitFor([&] { return started.load(); });
                ok &= stopping.submitClose(CloseMode::finishPendingOnly, shutdownReceipt) == CloseSubmit::accepted;
            }
            else
                ok &= stopping.submitClose(CloseMode::saveAndClose, shutdownReceipt) == CloseSubmit::accepted;
            if (scenario == 3)
            {
                setWriterFinishHookForTest([&] { stopping.shutdown(); throw std::bad_alloc(); });
                allow = true;
                ok &= waitFor([&] { return shutdownReceipt->ready() && saveDone.load(); });
                setWriterFinishHookForTest({});
            }
            else
            {
                allow = true;
                stopping.shutdown();
            }
            if (waiting.joinable()) waiting.join();
            const std::string expected = scenario == 0 ? "PluginStateUnavailable" :
                                         scenario == 1 ? "" :
                                         scenario == 2 ? "PluginStateError" : "PluginStateRecoveryRequired";
            ok &= shutdownReceipt->ready() && shutdownReceipt->result().code == expected &&
                  (scenario == 0 || shutdownError == expected) &&
                  shutdownWrites == (scenario == 0 ? 0 : 1);
            stopping.shutdown();
        }
        ok &= shutdownReceipt->ready() &&
              (scenario != 3 || shutdownReceipt->result().message == "preserve during shutdown");
    }
    {
        std::atomic<int> calls{0};
        std::atomic<bool> enteredSecond{false}, allowSecond{false}, firstDone{false};
        std::string firstError, secondError;
        PluginStateCoordinator retained(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) -> PluginStateWriteResult {
                if (++calls == 1) return {false, "PluginStateError", "earlier write failed"};
                enteredSecond = true;
                while (!allowSecond) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return true;
            });
        std::thread first([&] {
            try { retained.save(); }
            catch (const ScoreError& e) { firstError = e.code; }
            firstDone = true;
        });
        ok &= waitFor([&] { return firstDone.load(); });
        first.join();
        std::thread second([&] {
            try { retained.save(); }
            catch (const ScoreError& e) { secondError = e.code; }
        });
        ok &= waitFor([&] { return enteredSecond.load(); });
        auto priorError = std::make_shared<CloseReceipt>();
        ok &= retained.submitClose(CloseMode::finishPendingOnly, priorError) == CloseSubmit::accepted;
        allowSecond = true;
        retained.shutdown();
        second.join();
        ok &= firstError == "PluginStateError" && secondError.empty() && calls == 2 &&
              priorError->ready() && priorError->result().code == "PluginStateError" &&
              priorError->result().message == "earlier write failed";
    }
    render.stop();
    plugin.releaseResources();
    return file.deleteFile() && ok;
}
}

bool testRenderFailureQuitGate()
{
    bool ok = true;
    {
        FakePlugin plugin;
        plugin.prepareToPlay(48000, 512);
        humming::PluginRender render(plugin);
        render.start();
        ok &= waitFor([&] { return render.blocks() > 0; }) &&
              render.failureQuitGate().commitNormalQuit();
        render.stop();
        bool rejected = false;
        try { render.start(); }
        catch (const std::logic_error&) { rejected = true; }
        ok &= rejected && !render.failed();
        render.stop();
        plugin.releaseResources();
    }
    for (bool quitFirst : {false, true})
    {
        using namespace humming;
        HummingbirdProfile profile{5, 96, 17, 40, 100, 23, std::chrono::microseconds(1000), {}, {}, {}};
        HummingbirdMidi converter(profile);
        ScoreStream stream(":memory:", converter.capabilities());
        PlaybackRuntime runtime(stream, {profile, 48000, 96, 1, 16});
        FakePlugin plugin;
        plugin.prepareToPlay(48000, 512);
        PluginRender render(plugin, &runtime);
        ok &= &render.failureQuitGate() == &runtime.failureQuitGate();
        render.start();
        ok &= waitFor([&] { return render.blocks() > 0; });
        if (quitFirst) ok &= render.failureQuitGate().commitNormalQuit();
        plugin.throwNext = true;
        ok &= waitFor([&] { return render.failed(); });
        const auto status = runtime.commands().executeJson(R"({"type":"getPlaybackStatus"})");
        ok &= status["state"].toString() == "Stopped" && status["lastError"]["code"].toString() == "InternalError" &&
              runtime.commands().executeJson(R"({"type":"stopPlayback"})")["error"].isVoid() &&
              !runtime.shutdownReady();
        if (!quitFirst)
            ok &= !render.failureQuitGate().commitNormalQuit() &&
                  render.failureQuitGate().commitConfirmedFailureQuit();
        ok &= render.failureQuitGate().failureReported() && render.failureQuitGate().quitCommitted();
        render.stop();
        bool rejected = false;
        try { render.start(); }
        catch (const std::logic_error&) { rejected = true; }
        ok &= rejected;
        render.stop();
        plugin.releaseResources();
    }
    return ok;
}

bool testCloseWarning()
{
    using namespace humming;
    static_assert(!std::is_move_constructible_v<CloseWarning>);
    static_assert(!std::is_move_assignable_v<CloseWarning>);
    FailureCloseOwner owner;
    bool ok = owner.begin() && owner.submission(owner.operation(), true) &&
              owner.acceptResult(owner.operation(),
                                 std::make_shared<CloseResult>(CloseResult{"PluginStateRecoveryRequired", "keep"})) &&
              owner.answer(owner.epoch(), true);
    owner.pump();
    owner.pump();
    ok &= owner.effect() == FailureClose::Action::reportError;
    CloseWarning warning;
    ok &= warning.prepare(owner);
    const auto window = warning.windowForTest();
    const auto effect = owner.effectId();
    FailureCloseOwner unrelated;
    ok &= unrelated.begin() && unrelated.submission(unrelated.operation(), true) &&
          unrelated.acceptResult(unrelated.operation(),
                                 std::make_shared<CloseResult>(CloseResult{"PluginStateError", "other"})) &&
          unrelated.answer(unrelated.epoch(), true);
    unrelated.pump();
    unrelated.pump();
    ok &= unrelated.effectId() == effect && unrelated.claim(effect);
    warning.pump(unrelated);
    ok &= !warning.showingForTest() && unrelated.active() && owner.active();
    int attempts = 0;
    warning.setAfterEnter([&] {
        ++attempts;
        warning.pump(owner);
        throw std::bad_alloc();
    });
    warning.pump(owner);
    ok &= attempts == 1 && warning.active() && warning.windowForTest() == window && owner.active() &&
          !owner.acknowledge(effect);
    warning.setAfterEnter({});
    warning.pump(owner);
    ok &= warning.active() && warning.showingForTest() && warning.windowForTest() == window && owner.active() &&
          !warning.prepareRenderNotice(owner);
    warning.pressForTest();
    ok &= waitFor([&] { return warning.inputForTest(); }) && owner.active() && warning.active();
    warning.pump(owner);
    ok &= !owner.active() && !warning.active();
    ok &= warning.prepareRenderNotice(owner) && !warning.inputForTest();
    warning.pump(owner);
    ok &= warning.showingForTest() && warning.active();
    warning.pressForTest();
    ok &= waitFor([&] { return warning.inputForTest(); });
    warning.pump(owner);
    ok &= !warning.active() && warning.takeRenderNoticeCompletion();
    {
        FailureCloseOwner second;
        ok &= second.begin() && second.submission(second.operation(), true) &&
              second.answer(second.epoch(), true) &&
              second.acceptResult(second.operation(),
                                  std::make_shared<CloseResult>(CloseResult{"PluginStateError", "keep"}));
        second.pump();
        second.pump();
        CloseWarning interrupted;
        ok &= interrupted.prepare(second);
        interrupted.pump(second);
        ok &= interrupted.showingForTest();
        interrupted.dismissForTest();
        interrupted.pump(second);
        ok &= interrupted.active() && second.active() &&
              second.effect() == FailureClose::Action::reportError;
    }
    {
        FailureCloseOwner queued;
        ok &= queued.begin() && queued.submission(queued.operation(), true) &&
              queued.answer(queued.epoch(), true) &&
              queued.acceptResult(queued.operation(),
                                  std::make_shared<CloseResult>(CloseResult{"PluginStateError", "queued"}));
        queued.pump();
        queued.pump();
        CloseWarning serialized;
        ok &= serialized.prepareRenderNotice(queued) && !serialized.prepare(queued);
        serialized.pump(queued);
        ok &= serialized.showingForTest();
        serialized.pressForTest();
        ok &= waitFor([&] { return serialized.inputForTest(); });
        serialized.pump(queued);
        ok &= !serialized.active() && queued.active() &&
              queued.effect() == FailureClose::Action::reportError &&
              !serialized.prepareRenderNotice(queued) && serialized.prepare(queued);
        serialized.pump(queued);
        ok &= serialized.showingForTest();
        serialized.pressForTest();
        ok &= waitFor([&] { return serialized.inputForTest(); });
        serialized.pump(queued);
        ok &= !serialized.active() && !queued.active() &&
              serialized.takeRenderNoticeCompletion() && !serialized.takeRenderNoticeCompletion();
    }
    return ok;
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--waiting-delete-audio")
    {
        juce::ScopedJuceInitialiser_GUI gui;
        return testWaitingDeletionAudio() ? 0 : 1;
    }
    if (argc == 3 && std::string(argv[1]) == "--try-state-lock")
    {
        try { humming::PluginStateLock lock{juce::File(argv[2])}; return 0; }
        catch (const std::exception&) { return 1; }
    }
    if (argc == 2 && std::string(argv[1]) == "--state-lock")
        return testStateLock() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--silence")
        return testPluginSilence() ? 0 : 1;
    juce::ScopedJuceInitialiser_GUI juce;
    if (argc == 2 && std::string(argv[1]) == "--partial-block")
        return testPartialPlaybackBlock(0) && testPartialPlaybackBlock(1) &&
               testPartialPlaybackBlock(2) ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--close-receipt")
        return testCloseReceipt() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--failure-quit-gate")
        return testRenderFailureQuitGate() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--close-warning")
        return testCloseWarning() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--receipt")
    {
        const auto check = [](bool result, const char* name) {
            if (!result) std::cerr << name << " failed\n";
            return result;
        };
        return check(testPlaybackReceipt(false), "playback receipt") &&
               check(testPlaybackReceipt(true), "failed playback receipt") &&
               check(testStopDuringNoteOnAndSuspend(false), "stop during note-on") &&
               check(testStopDuringNoteOnAndSuspend(true), "failed stop during note-on") &&
               check(testPartialPlaybackBlock(0), "partial block") &&
               check(testPartialPlaybackBlock(1), "failed first partial block") &&
               check(testPartialPlaybackBlock(2), "failed second partial block") ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--tail-partial")
        return testPartialPlaybackBlock(0, true) ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--partial-continuous")
        return testPartialPlaybackBlock(0) ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--partial-status")
        return testPartialPlaybackBlock(0, false, true) ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--continuous-worker-ownership")
        return testContinuousWorkerOwnership() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--fractional-continuous")
        return testFractionalContinuousPluginTiming() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--stop-silence")
        return testSilenceStartsAfterStopReceipt() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--safe-capture")
        return testSafeCaptureGate() && testCaptureShutdown() && testCaptureChangeNotification() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--pcm-save")
        return testPcmSaveContinuity(false) && testPcmSaveContinuity(true) ? 0 : 1;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    CountingObserver observer;
    humming::PluginRender render(plugin, nullptr, &observer);
    if (argc == 2 && std::string(argv[1]) == "--failure-during-write")
    {
        const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-failure-write-state.bin");
        if (file.exists() || !file.replaceWithText("old")) return 2;
        std::atomic<bool> entered{false}, release{false}, done{false};
        std::string error;
        humming::PluginStateCoordinator state(plugin, render, file,
            [&](const juce::MemoryBlock& data, const juce::File& destination) {
                entered = true;
                while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return humming::writePluginState(data, destination);
            });
        render.start();
        std::thread save([&] {
            try { state.save(); }
            catch (const humming::ScoreError& e) { error = e.code; }
            done = true;
        });
        bool ok = waitFor([&] { return entered.load(); });
        plugin.throwNext = true;
        ok &= waitFor([&] { return render.failed(); }) && !done && state.busy() &&
              file.loadFileAsString() == "old";
        release = true;
        ok &= waitFor([&] { return done.load(); }, 16000);
        save.join();
        juce::MemoryBlock saved;
        ok &= error.empty() && file.loadFileAsData(saved) && saved.getSize() == sizeof(plugin.value) &&
              std::memcmp(saved.getData(), &plugin.value, sizeof(plugin.value)) == 0;
        done = false;
        std::thread retry([&] {
            try { state.save(); }
            catch (const humming::ScoreError& e) { error = e.code; }
            done = true;
        });
        ok &= waitFor([&] { return done.load(); }, 16000);
        retry.join();
        ok &= error == "PluginStateUnavailable";
        state.shutdown();
        render.stop();
        plugin.releaseResources();
        ok &= file.deleteFile();
        return ok && testShutdownDuringFailedRender() && testFailureCloseReportsPendingWrite() &&
               testCancelCloseKeepsPendingWrite() && testFailureBeforeCloseIsReported() &&
               testRecoveryBeforeNormalCloseIsReported(0) &&
               testRecoveryBeforeNormalCloseIsReported(1) &&
               testRecoveryBeforeNormalCloseIsReported(2) ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--notifications")
    {
        plugin.silentOutput = true;
        render.start();
        bool ok = waitFor([&] { return render.observedSilent(); }, 5000);
        plugin.updateHostDisplay();
        ok &= !render.observedSilent();
        ok &= waitFor([&] { return render.observedSilent(); }, 5000);
        plugin.parameter->setValueNotifyingHost(0.5f);
        ok &= !render.observedSilent();
        ok &= waitFor([&] { return render.observedSilent(); }, 5000);
        render.stop();
        plugin.releaseResources();
        return ok ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--async-write")
    {
        const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-async-state-test.bin");
        if (file.exists() || !file.replaceWithText("old")) return 2;
        std::atomic<bool> entered{false}, release{false}, wrongThread{false};
        const auto owner = std::this_thread::get_id();
        humming::PluginStateCoordinator state(plugin, render, file,
            [&](const juce::MemoryBlock& data, const juce::File& destination) {
                wrongThread = std::this_thread::get_id() == owner;
                entered = true;
                while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return humming::writePluginState(data, destination);
            });
        render.start();
        std::atomic<bool> done{false}, secondDone{false};
        std::string error, secondError;
        std::thread first([&] {
            try { state.save(); }
            catch (const humming::ScoreError& e) { error = e.code; }
            done = true;
        });
        bool ok = waitFor([&] { return entered.load(); });
        if (!ok)
        {
            release = true;
            waitFor([&] { return done.load(); }, 16000);
            first.join();
            state.shutdown();
            render.stop();
            plugin.releaseResources();
            file.deleteFile();
            return 1;
        }
        const auto before = render.blocks();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
        ok &= render.blocks() >= before + 3 && !done && file.loadFileAsString() == "old";
        std::thread second([&] {
            try { state.save(); }
            catch (const humming::ScoreError& e) { secondError = e.code; }
            secondDone = true;
        });
        const bool secondFinished = waitFor([&] { return secondDone.load(); });
        if (!secondFinished) release = true;
        ok &= secondFinished;
        second.join();
        ok &= secondError == "PluginStateBusy";
        release = true;
        ok &= waitFor([&] { return done.load(); });
        first.join();
        ok &= error.empty() && !wrongThread && file.getSize() == sizeof(plugin.value);
        state.shutdown();
        juce::MemoryBlock original;
        ok &= file.loadFileAsData(original);
        humming::PluginStateCoordinator failing(plugin, render, file,
            [](const juce::MemoryBlock&, const juce::File&) { return false; });
        done = false;
        error.clear();
        std::thread failSave([&] {
            try { failing.save(); }
            catch (const humming::ScoreError& e) { error = e.code; }
            done = true;
        });
        ok &= waitFor([&] { return done.load(); });
        failSave.join();
        juce::MemoryBlock after;
        ok &= error == "PluginStateError" && file.loadFileAsData(after) &&
              original == after;
        failing.shutdown();
        for (int scenario = 0; scenario < 3; ++scenario)
        {
            const bool pending = scenario != 0, recovery = scenario == 2;
            std::atomic<int> writes{0};
            std::atomic<bool> started{false}, allow{false}, initialDone{false};
            humming::PluginStateCoordinator terminal(plugin, render, file,
                [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
                    ++writes; started = true;
                    while (!allow) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (recovery) return {false, "PluginStateRecoveryRequired", "preserve candidates"};
                    return true;
                });
            std::thread initial;
            std::string initialError;
            if (pending)
            {
                initial = std::thread([&] {
                    try { terminal.save(); }
                    catch (const humming::ScoreError& e) { initialError = e.code; }
                    initialDone = true;
                });
                ok &= waitFor([&] { return started.load(); });
            }
            bool closed = false;
            std::string closeError, closeMessage;
            terminal.finishPendingAndClose([&](const std::string& code, const std::string& message) {
                closeError = code;
                closeMessage = message;
                closed = true;
            }, true);
            if (pending)
            {
                ok &= !closed;
                allow = true;
                ok &= waitFor([&] { return closed && initialDone.load(); });
                initial.join();
            }
            ok &= closed && closeError == (recovery ? "PluginStateRecoveryRequired" : "") &&
                  initialError == (recovery ? "PluginStateRecoveryRequired" : "") &&
                  (!recovery || closeMessage == "preserve candidates");
            std::string rejected;
            std::thread afterClose([&] {
                try { terminal.save(); }
                catch (const humming::ScoreError& e) { rejected = e.code; }
            });
            afterClose.join();
            ok &= rejected == (recovery ? "PluginStateRecoveryRequired" : "PluginStateUnavailable") &&
                  writes == (pending ? 1 : 0);
            terminal.shutdown();
        }
        for (int scenario = 0; scenario < 3; ++scenario)
        {
            std::atomic<int> writes{0};
            int attempts = 0;
            humming::PluginStateCoordinator publication(plugin, render, file,
                [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
                    ++writes;
                    if (scenario == 0) return true;
                    return {false, "PluginStateError", "synthetic retained failure"};
                });
            if (scenario == 0)
                humming::setWriterFinishHookForTest([&] { if (++attempts == 1) throw std::bad_alloc(); });
            else if (scenario == 1)
                humming::setFinishCommitHookForTest([&] { if (++attempts == 1) throw std::bad_alloc(); });
            else
                humming::setWriterFinishHookForTest([&] {
                    ++attempts;
                    publication.shutdown();
                    throw std::bad_alloc();
                });
            done = false;
            error.clear();
            std::string message;
            std::thread save([&] {
                try { publication.save(); }
                catch (const humming::ScoreError& e) { error = e.code; message = e.what(); }
                done = true;
            });
            ok &= waitFor([&] { return done.load(); });
            save.join();
            humming::setWriterFinishHookForTest({});
            humming::setFinishCommitHookForTest({});
            ok &= writes == 1 && attempts >= 1;
            if (scenario == 0) ok &= error.empty() && attempts >= 2;
            else ok &= error == "PluginStateError" && message == "synthetic retained failure";
            if (scenario == 1)
            {
                bool closed = false;
                std::string closeError, closeMessage;
                publication.finishPendingAndClose([&](const std::string& code, const std::string& text) {
                    closeError = code; closeMessage = text; closed = true;
                });
                ok &= attempts >= 2 && closed && closeError == "PluginStateError" &&
                      closeMessage == "synthetic retained failure";
            }
            publication.shutdown();
        }
        {
            std::atomic<int> writes{0};
            int finishAttempts = 0;
            std::string concurrentError;
            humming::PluginStateCoordinator throwingPublication(plugin, render, file,
                [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
                    ++writes;
                    throw std::runtime_error("synthetic writer failure");
                });
            humming::setRecoveryFinishHookForTest([&] {
                if (++finishAttempts != 1) return;
                std::thread concurrentSave([&] {
                    try { throwingPublication.save(); }
                    catch (const humming::ScoreError& e) { concurrentError = e.code; }
                });
                concurrentSave.join();
                throw std::bad_alloc();
            });
            done = false;
            error.clear();
            std::thread save([&] {
                try { throwingPublication.save(); }
                catch (const humming::ScoreError& e) { error = e.code; }
                done = true;
            });
            ok &= waitFor([&] { return done.load(); });
            save.join();
            humming::setRecoveryFinishHookForTest({});
            ok &= finishAttempts >= 2 && concurrentError == "PluginStateRecoveryRequired" &&
                  error == "PluginStateRecoveryRequired" && writes == 1;
            throwingPublication.shutdown();
        }
        {
            std::atomic<int> writes{0};
            humming::PluginStateCoordinator interruptedPublication(plugin, render, file,
                [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
                    ++writes;
                    throw std::runtime_error("synthetic writer failure");
                });
            humming::setRecoveryFinishHookForTest([&] {
                interruptedPublication.shutdown();
                throw std::bad_alloc();
            });
            done = false;
            error.clear();
            std::string message;
            std::thread save([&] {
                try { interruptedPublication.save(); }
                catch (const humming::ScoreError& e) { error = e.code; message = e.what(); }
                done = true;
            });
            ok &= waitFor([&] { return done.load(); });
            save.join();
            humming::setRecoveryFinishHookForTest({});
            ok &= error == "PluginStateRecoveryRequired" && writes == 1 &&
                  message.find(humming::pluginStateRecoveryPath(file).getFullPathName().toStdString()) != std::string::npos;
        }
        for (int scenario = 0; scenario < 2; ++scenario)
        {
            std::atomic<int> writes{0};
            const auto exceptionRecovery = humming::pluginStateRecoveryPath(file);
            const auto exceptionMarker = exceptionRecovery.getChildFile("writer-marker");
            humming::PluginStateCoordinator throwing(plugin, render, file,
                [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
                    ++writes;
                    if (scenario == 0) throw std::bad_alloc();
                    if (exceptionRecovery.createDirectory().failed() ||
                        !exceptionMarker.replaceWithText("preserve")) return false;
                    throw std::runtime_error("synthetic writer failure");
                });
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                done = false;
                error.clear();
                if (attempt == 0) humming::setResultExceptionHookForTest([] { throw std::bad_alloc(); });
                std::thread save([&] {
                    try { throwing.save(); }
                    catch (const humming::ScoreError& e) { error = e.code; }
                    catch (const std::bad_alloc&) { error = "notification allocation failed"; }
                    done = true;
                });
                ok &= waitFor([&] { return done.load(); });
                save.join();
                humming::setResultExceptionHookForTest({});
                ok &= error == (attempt == 0 ? "notification allocation failed" : "PluginStateRecoveryRequired") &&
                      writes == 1;
            }
            bool closeDone = false;
            std::string closeError;
            throwing.saveAndClose([&](const std::string& code, const std::string&) {
                closeError = code;
                closeDone = true;
            });
            after.reset();
            ok &= closeDone && closeError == "PluginStateRecoveryRequired" && writes == 1 &&
                  file.loadFileAsData(after) && original == after;
            throwing.shutdown();
            if (scenario == 0) ok &= !exceptionRecovery.exists();
            else ok &= exceptionMarker.loadFileAsString() == "preserve" &&
                       exceptionMarker.deleteFile() && exceptionRecovery.deleteFile();
        }
        const auto recovery = humming::pluginStateRecoveryPath(file);
        if (recovery.exists() || recovery.createDirectory().failed()) return 2;
        const auto backup = recovery.getChildFile("backup");
        if (!backup.replaceWithText("preserve backup")) return 2;
        humming::PluginStateCoordinator blocked(plugin, render, file);
        done = false;
        error.clear();
        std::string recoveryMessage;
        std::thread blockedSave([&] {
            try { blocked.save(); }
            catch (const humming::ScoreError& e) { error = e.code; recoveryMessage = e.what(); }
            done = true;
        });
        ok &= waitFor([&] { return done.load(); });
        blockedSave.join();
        ok &= error == "PluginStateRecoveryRequired" &&
              recoveryMessage.find(recovery.getFullPathName().toStdString()) != std::string::npos &&
              recoveryMessage.find("backup: " + backup.getFullPathName().toStdString() + " (present)") != std::string::npos &&
              recoveryMessage.find("new state: " + recovery.getChildFile("new-state").getFullPathName().toStdString() + " (missing)") != std::string::npos;
        bool blockedClose = false;
        std::string closeError, closeMessage;
        blocked.saveAndClose([&](const std::string& code, const std::string& message) {
            closeError = code; closeMessage = message; blockedClose = true;
        });
        ok &= waitFor([&] { return blockedClose; }) && closeError == "PluginStateRecoveryRequired" &&
              closeMessage.find(recovery.getFullPathName().toStdString()) != std::string::npos;
        after.reset();
        ok &= file.loadFileAsData(after) && original == after;
        blocked.shutdown();
        ok &= backup.loadFileAsString() == "preserve backup" && backup.deleteFile() && recovery.deleteFile();
        int attempts = 0;
        bool closeDone = false, closeOk = true;
        humming::PluginStateCoordinator retry(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) { return ++attempts > 1; });
        retry.saveAndClose([&](const std::string& code, const std::string&) { closeOk = code.empty(); closeDone = true; });
        ok &= waitFor([&] { return closeDone; }) && !closeOk && !retry.busy();
        closeDone = false;
        retry.saveAndClose([&](const std::string& code, const std::string&) { closeOk = code.empty(); closeDone = true; });
        ok &= waitFor([&] { return closeDone; }) && closeOk && attempts == 2;
        retry.shutdown();
        std::atomic<bool> slowEntered{false}, releaseSlow{false}, timedOut{false};
        std::atomic<int> slowWrites{0};
        std::string timeoutError;
        humming::PluginStateCoordinator slow(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) {
                ++slowWrites;
                slowEntered = true;
                while (!releaseSlow) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return true;
            });
        std::thread slowSave([&] {
            try { slow.save(); }
            catch (const humming::ScoreError& e) { timeoutError = e.code; }
            timedOut = true;
        });
        ok &= waitFor([&] { return slowEntered.load(); });
        ok &= waitFor([&] { return timedOut.load(); }, 17000);
        slowSave.join();
        ok &= timeoutError == "PluginStateTimeout" && slow.busy();
        closeDone = false;
        closeOk = false;
        slow.saveAndClose([&](const std::string& code, const std::string&) { closeOk = code.empty(); closeDone = true; });
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
        ok &= !closeDone && slow.busy() && slowWrites == 1;
        releaseSlow = true;
        ok &= waitFor([&] { return closeDone; }, 5000) && closeOk && slowWrites == 2;
        slow.shutdown();
        slowEntered = false;
        releaseSlow = false;
        timedOut = false;
        slowWrites = 0;
        timeoutError.clear();
        humming::PluginStateCoordinator recoverySlow(plugin, render, file,
            [&](const juce::MemoryBlock&, const juce::File&) -> humming::PluginStateWriteResult {
                ++slowWrites;
                slowEntered = true;
                while (!releaseSlow) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return {false, "PluginStateRecoveryRequired", "preserve recovery files"};
            });
        std::thread recoverySave([&] {
            try { recoverySlow.save(); }
            catch (const humming::ScoreError& e) { timeoutError = e.code; }
            timedOut = true;
        });
        ok &= waitFor([&] { return slowEntered.load(); });
        ok &= waitFor([&] { return timedOut.load(); }, 17000);
        recoverySave.join();
        ok &= timeoutError == "PluginStateTimeout";
        closeDone = false;
        closeError.clear();
        recoverySlow.saveAndClose([&](const std::string& code, const std::string&) {
            closeError = code; closeDone = true;
        });
        releaseSlow = true;
        ok &= waitFor([&] { return closeDone; }, 5000) &&
              closeError == "PluginStateRecoveryRequired" && slowWrites == 1;
        recoverySlow.shutdown();
        const auto lock = CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (lock == INVALID_HANDLE_VALUE) ok = false;
        else
        {
            juce::MemoryBlock replacement("new", 3);
            const auto failed = humming::writePluginState(replacement, file);
            ok &= !failed && failed.code.empty() &&
                  !humming::pluginStateRecoveryPath(file).exists();
            CloseHandle(lock);
            after.reset();
            ok &= file.loadFileAsData(after) && original == after;
        }
        render.stop();
        plugin.releaseResources();
        ok &= file.deleteFile();
        return ok ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--require-continuous")
    {
        const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-gap-state-test.bin");
        if (file.exists()) return 2;
        render.start();
        if (!waitFor([&] { return render.blocks() >= 3; })) return 2;
        const auto baselineStart = render.blocks();
        const auto baselineClock = std::chrono::steady_clock::now();
        const bool baselineCompleted = waitFor([&] { return render.blocks() - baselineStart >= 15; });
        const auto baselineElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - baselineClock).count();
        const auto baselineBlocks = render.blocks() - baselineStart;
        plugin.hold = true;
        if (!waitFor([&] { return plugin.active.load(); })) { plugin.hold = false; return 2; }
        humming::PluginStateCoordinator state(plugin, render, file);
        std::atomic<bool> done{false};
        std::string error;
        std::thread save([&] {
            try { state.save(); }
            catch (const std::exception& e) { error = e.what(); }
            done = true;
        });
        const bool requested = waitFor([&] { return state.busy(); });
        juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
        plugin.hold = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const bool suspended = render.suspended();
        const auto before = render.blocks();
        const auto silentBefore = observer.silentBlocks.load();
        const auto start = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(160));
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        const auto processed = render.blocks() - before;
        const auto silence = observer.silentBlocks.load() - silentBefore;
        const bool completed = waitFor([&] { return done.load(); });
        save.join();
        plugin.stateEntered = false;
        plugin.holdState = true;
        done = false;
        std::atomic<std::uint64_t> captureBlocks{0};
        std::atomic<std::uint64_t> captureSilentBlocks{0};
        std::atomic<bool> captureObserved{false};
        std::thread monitor([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!plugin.stateEntered && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (plugin.stateEntered)
            {
                captureObserved = true;
                const auto beforeCapture = render.blocks();
                const auto beforeSilence = observer.silentBlocks.load();
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
                captureBlocks = render.blocks() - beforeCapture;
                captureSilentBlocks = observer.silentBlocks.load() - beforeSilence;
            }
            plugin.holdState = false;
        });
        std::thread slowSave([&] {
            try { state.save(); }
            catch (const std::exception& e) { error = e.what(); }
            done = true;
        });
        const bool slowCompleted = waitFor([&] { return done.load(); });
        monitor.join();
        slowSave.join();
        state.shutdown();
        render.stop();
        const bool cleaned = file.deleteFile();
        plugin.releaseResources();
        std::cerr << "baseline " << baselineElapsed << " ms; processBlock calls " << baselineBlocks
                  << "; message delay " << elapsed << " ms; processBlock calls " << processed
                  << "; silent PCM blocks " << silence
                  << "; state capture 160 ms; processBlock calls " << captureBlocks.load()
                  << "; silent PCM blocks " << captureSilentBlocks.load()
                  << "; suspended " << suspended << "; state/render overlap " << plugin.stateOverlap.load() << '\n';
        return baselineCompleted && baselineBlocks >= 15 && requested && completed && slowCompleted &&
               captureObserved && error.empty() && cleaned && !plugin.stateOverlap && processed == 0 && captureBlocks == 0 &&
               silence >= 10 && captureSilentBlocks >= 10 ? 0 : 1;
    }
    auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-plugin-state-test.bin");
    if (file.exists() || !humming::restorePluginState(plugin, file)) return 1;
    const auto recovery = humming::pluginStateRecoveryPath(file);
    if (recovery.exists() || recovery.createDirectory().failed()) return 1;
    const auto marker = recovery.getChildFile("preserve");
    if (!marker.replaceWithText("unresolved")) return 1;
    unsigned long recoveryError = 0;
    juce::MemoryBlock candidate("new", 3);
    const bool guarded = !humming::pluginStateRecoveryClear(file, recoveryError) &&
                         !humming::restorePluginState(plugin, file) &&
                         !humming::writePluginState(candidate, file) &&
                         !file.exists() && marker.loadFileAsString() == "unresolved";
    if (!marker.deleteFile() || !recovery.deleteFile() || !guarded) return 1;
    render.start();
    bool ok = waitFor([&] { return render.blocks() >= 3; }) && plugin.validSetup && plugin.onRenderThread;
    const auto beforeBusyMessageThread = render.blocks();
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    ok &= render.blocks() >= beforeBusyMessageThread + 3;
    plugin.hold = true;
    ok &= waitFor([&] { return plugin.active.load(); });
    render.requestSuspend();
    std::atomic<bool> messageDelivered{false};
    juce::MessageManager::callAsync([&] { messageDelivered = true; });
    ok &= waitFor([&] { return messageDelivered.load(); });
    ok &= !render.suspended() && !humming::savePluginState(plugin, file, render);
    plugin.hold = false;
    ok &= waitFor([&] { return render.suspended(); });
    const auto stoppedAt = render.blocks();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    ok &= render.blocks() == stoppedAt;
    ok &= humming::savePluginState(plugin, file, render) && !plugin.raced &&
          !recovery.exists();
    plugin.value = 99;
    ok &= humming::restorePluginState(plugin, file) && plugin.value == 17;
    juce::MemoryBlock beforeRecovery, afterRecovery;
    ok &= file.loadFileAsData(beforeRecovery);
    ok &= recovery.replaceWithText("incomplete record");
    ok &= !humming::writePluginState(candidate, file) &&
          !humming::restorePluginState(plugin, file) &&
          file.loadFileAsData(afterRecovery) && beforeRecovery == afterRecovery &&
          recovery.loadFileAsString() == "incomplete record";
    ok &= recovery.deleteFile();
    plugin.emptyState = true;
    ok &= humming::savePluginState(plugin, file, render) && file.existsAsFile() && file.getSize() == 0 &&
          !recovery.exists();
    ok &= humming::restorePluginState(plugin, file) && plugin.restoredEmpty;
    render.resume();
    ok &= waitFor([&] { return render.blocks() > stoppedAt; });
    plugin.hold = true;
    ok &= waitFor([&] { return plugin.active.load(); });
    std::atomic<bool> stopDone{false};
    std::thread stopper([&] { render.stop(); stopDone = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ok &= !stopDone.load();
    plugin.hold = false;
    stopper.join();
    ok &= stopDone.load();
    const auto finalCount = render.blocks();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ok &= render.blocks() == finalCount;
    plugin.throwNext = true;
    render.start();
    ok &= waitFor([&] { return render.failed(); });
    humming::PluginStateCoordinator failedState(plugin, render, file);
    std::atomic<bool> saveFinished{false};
    std::string saveError;
    std::thread failingSave([&] {
        try { failedState.save(); }
        catch (const humming::ScoreError& error) { saveError = error.code; }
        saveFinished = true;
    });
    ok &= waitFor([&] { return saveFinished.load(); });
    failingSave.join();
    ok &= saveError == "PluginStateUnavailable";
    failedState.shutdown();
    render.stop();
    ok &= file.deleteFile();
    plugin.releaseResources();
    if (!ok) std::cerr << "synthetic plugin host test failed\n";
    return ok ? 0 : 1;
}
