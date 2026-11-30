#include "plugin_state.h"
#include "plugin_state_coordinator.h"
#include "plugin_state_lock.h"
#include "score_types.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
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
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (throwNext.exchange(false)) throw std::runtime_error("synthetic process failure");
        if (stateRunning) stateOverlap = true;
        onRenderThread = std::this_thread::get_id() != owner;
        if (buffer.getNumSamples() != 512) validSetup = false;
        active = true;
        while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
                buffer.setSample(channel, sample, silentOutput ? 0.0f : 0.25f);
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
        stateRunning = true;
        stateEntered = true;
        raced = active.load();
        if (raced) stateOverlap = true;
        while (holdState) std::this_thread::sleep_for(std::chrono::milliseconds(1));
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
    std::atomic<bool> silentOutput{false};
    std::atomic<bool> holdState{false}, stateRunning{false}, stateEntered{false}, stateOverlap{false};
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

bool waitFor(const std::function<bool()>& condition, int milliseconds = 2000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (!condition() && std::chrono::steady_clock::now() < until)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    return condition();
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
}

int main(int argc, char** argv)
{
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
    FakePlugin plugin;
    plugin.prepareToPlay(48000, 512);
    CountingObserver observer;
    humming::PluginRender render(plugin, nullptr, &observer);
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
        const auto recovery = humming::pluginStateRecoveryPath(file);
        if (recovery.exists() || recovery.createDirectory().failed()) return 2;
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
              recoveryMessage.find(recovery.getFullPathName().toStdString()) != std::string::npos;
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
        ok &= recovery.deleteFile();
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
            ok &= !humming::writePluginState(replacement, file);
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
        std::this_thread::sleep_for(std::chrono::milliseconds(160));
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
        std::cerr << "baseline 160 ms; processBlock calls " << baselineBlocks
                  << "; message delay " << elapsed << " ms; processBlock calls " << processed
                  << "; silent PCM blocks " << silence
                  << "; state capture 160 ms; processBlock calls " << captureBlocks.load()
                  << "; silent PCM blocks " << captureSilentBlocks.load()
                  << "; suspended " << suspended << "; state/render overlap " << plugin.stateOverlap.load() << '\n';
        return baselineBlocks >= 15 && requested && completed && slowCompleted && captureObserved &&
               error.empty() && cleaned && !plugin.stateOverlap && processed == 0 && captureBlocks == 0 &&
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
    ok &= humming::savePluginState(plugin, file, render) && !plugin.raced;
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
