#include "plugin_state.h"
#include "plugin_state_coordinator.h"
#include "score_types.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

namespace
{
class FakePlugin final : public juce::AudioProcessor
{
public:
    FakePlugin() : AudioProcessor(BusesProperties().withOutput("out", juce::AudioChannelSet::stereo(), true)) {}
    const juce::String getName() const override { return "synthetic"; }
    void prepareToPlay(double rate, int size) override { validSetup = rate == 48000 && size == 512; }
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (throwNext.exchange(false)) throw std::runtime_error("synthetic process failure");
        onRenderThread = std::this_thread::get_id() != owner;
        if (buffer.getNumSamples() != 512) validSetup = false;
        active = true;
        while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(1));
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
        raced = active.load();
        if (!emptyState) state.append(&value, sizeof(value));
    }
    void setStateInformation(const void* data, int size) override
    {
        if (size == sizeof(value)) std::memcpy(&value, data, sizeof(value));
        else if (size == 0) restoredEmpty = true;
    }
    std::thread::id owner = std::this_thread::get_id();
    std::atomic<bool> hold{false}, active{false}, onRenderThread{false}, validSetup{false}, raced{false};
    std::atomic<bool> throwNext{false};
    int value = 17;
    bool emptyState = false, restoredEmpty = false;
};

bool waitFor(const std::function<bool()>& condition, int milliseconds = 2000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (!condition() && std::chrono::steady_clock::now() < until)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    return condition();
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    humming::PluginRender render(plugin);
    auto file = juce::File::getCurrentWorkingDirectory().getChildFile("synthetic-plugin-state-test.bin");
    if (file.exists() || !humming::restorePluginState(plugin, file)) return 1;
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
    ok &= humming::savePluginState(plugin, file, render) && !plugin.raced;
    plugin.value = 99;
    ok &= humming::restorePluginState(plugin, file) && plugin.value == 17;
    plugin.emptyState = true;
    ok &= humming::savePluginState(plugin, file, render) && file.existsAsFile() && file.getSize() == 0;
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
