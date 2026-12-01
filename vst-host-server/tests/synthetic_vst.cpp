#include <juce_audio_processors/juce_audio_processors.h>
#include "synthetic_capture_report.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <thread>
#define NOMINMAX
#include <windows.h>

class SyntheticEditor final : public juce::GenericAudioProcessorEditor, private juce::Timer
{
public:
    explicit SyntheticEditor(juce::AudioProcessor& processor)
        : GenericAudioProcessorEditor(processor)
    {
        wchar_t prefix[256]{};
        if (GetEnvironmentVariableW(L"HUMMING_SYNTHETIC_EDITOR_RESIZE", prefix, 256))
        {
            request_ = OpenEventW(SYNCHRONIZE, FALSE, (std::wstring(prefix) + L"-request").c_str());
            resized_ = OpenEventW(EVENT_MODIFY_STATE, FALSE, (std::wstring(prefix) + L"-resized").c_str());
            if (request_ && resized_) startTimer(10);
        }
    }
    ~SyntheticEditor() override
    {
        stopTimer();
        if (request_) CloseHandle(request_);
        if (resized_) CloseHandle(resized_);
    }
private:
    void timerCallback() override
    {
        if (WaitForSingleObject(request_, 0) != WAIT_OBJECT_0) return;
        setSize(large_ ? 900 : 700, large_ ? 600 : 300);
        large_ = !large_;
        SetEvent(resized_);
    }
    HANDLE request_ = nullptr;
    HANDLE resized_ = nullptr;
    bool large_ = true;
};

class SyntheticVst final : public juce::AudioProcessor
{
public:
    SyntheticVst() : AudioProcessor(BusesProperties().withOutput("out", juce::AudioChannelSet::stereo(), true))
    {
        const auto name = L"Local\\humming-synthetic-render-" + std::to_wstring(GetCurrentProcessId());
        ready = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        wchar_t prefix[256]{};
        if (GetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix, 256))
            faultEvent = OpenEventW(SYNCHRONIZE, FALSE, (std::wstring(prefix) + L"-fault").c_str());
        wchar_t silent[2]{};
        silentOutput = GetEnvironmentVariableW(L"HUMMING_SYNTHETIC_SILENT", silent, 2) == 1 && silent[0] == L'1';
        wchar_t reentry[256]{};
        if (GetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", reentry, 256))
            overlapEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, (std::wstring(reentry) + L"-overlap").c_str());
    }
    ~SyntheticVst() override
    {
        if (ready) CloseHandle(ready);
        if (faultEvent) CloseHandle(faultEvent);
        if (overlapEvent) CloseHandle(overlapEvent);
    }
    const juce::String getName() const override { return "Humming synthetic"; }
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        wchar_t fault[2]{};
        if ((GetEnvironmentVariableW(L"HUMMING_SYNTHETIC_PROCESS_FAILURE", fault, 2) == 1 && fault[0] == L'1') ||
            (faultEvent && WaitForSingleObject(faultEvent, 0) == WAIT_OBJECT_0))
            throw std::runtime_error("synthetic process failure");
        buffer.clear();
        const bool duringCapture = captureRunning.load();
        if (duringCapture)
        {
            ++overlappingBlocks;
            if (overlapEvent) SetEvent(overlapEvent);
        }
        auto it = midi.begin();
        const auto end = midi.end();
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        {
            while (it != end && (*it).samplePosition == sample)
            {
                const auto message = (*it).getMessage();
                if (message.getChannel() == 16 && message.isController() &&
                    message.getControllerNumber() == 119 && message.getControllerValue() == 42)
                    captureArmed = true;
                if (message.getChannel() == 5)
                {
                    if (message.isController() && message.getControllerNumber() == 24 && message.getControllerValue() == 0) flags |= 1;
                    if (message.isController() && message.getControllerNumber() == 54 && message.getControllerValue() == 23) flags |= 2;
                    if (message.isNoteOn() && message.getNoteNumber() == 17) flags |= 4;
                    if (message.isNoteOn() && message.getNoteNumber() == 40) { flags |= 8; playing = true; }
                    if (message.isNoteOff() && message.getNoteNumber() == 40) { flags |= 16; playing = false; }
                }
                ++it;
            }
            if (buffer.getNumChannels() > 0) buffer.setSample(0, sample, playing ? 0.25f : 0.0f);
            if (buffer.getNumChannels() > 1 && !silentOutput)
                buffer.setSample(1, sample, static_cast<float>(flags) / 100.0f);
        }
        if (duringCapture && buffer.getNumChannels() > 0) buffer.setSample(0, 0, 0.125f);
        if (ready) SetEvent(ready);
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new SyntheticEditor(*this); }
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock& block) override
    {
        wchar_t reentry[256]{};
        if (GetEnvironmentVariableW(L"HUMMING_SYNTHETIC_REENTRY", reentry, 256))
        {
            const std::wstring name(reentry);
            const auto begin = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"-begin").c_str());
            const auto end = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"-end").c_str());
            const auto release = OpenEventW(SYNCHRONIZE, FALSE, (name + L"-release").c_str());
            captureRunning = true;
            if (begin) { SetEvent(begin); CloseHandle(begin); }
            const auto until = std::chrono::steady_clock::now() +
                (release ? std::chrono::seconds(15) : std::chrono::milliseconds(700));
            while (std::chrono::steady_clock::now() < until &&
                   (!release || WaitForSingleObject(release, 0) != WAIT_OBJECT_0))
            {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                {
                    if (message.message == WM_QUIT) { PostQuitMessage(static_cast<int>(message.wParam)); break; }
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (release) CloseHandle(release);
            captureRunning = false;
            if (end) { SetEvent(end); CloseHandle(end); }
        }
        if (!captureArmed.load()) { block.append(&value, sizeof(value)); return; }
        using clock = std::chrono::steady_clock;
        const auto nowNs = [] { return std::chrono::duration_cast<std::chrono::nanoseconds>(
            clock::now().time_since_epoch()).count(); };
        SyntheticCaptureReport report;
        report.messageThread = juce::MessageManager::getInstanceWithoutCreating() != nullptr &&
                               juce::MessageManager::getInstanceWithoutCreating()->isThisTheMessageThread();
        overlappingBlocks = 0;
        report.startNs = nowNs();
        captureRunning = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(160));
        captureRunning = false;
        report.endNs = nowNs();
        report.overlappingBlocks = overlappingBlocks.load();
        block.append(&report, sizeof(report));
    }
    void setStateInformation(const void* data, int bytes) override
    {
        if (bytes == sizeof(value))
        {
            std::memcpy(&value, data, sizeof(value));
            ++value;
            wchar_t name[256]{};
            if (GetEnvironmentVariableW(L"HUMMING_SYNTHETIC_RESTORED_EVENT", name, 256))
                if (const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name))
                { SetEvent(event); CloseHandle(event); }
        }
    }
private:
    int value = 17;
    int flags = 0;
    bool playing = false;
    bool silentOutput = false;
    std::atomic<bool> captureArmed{false}, captureRunning{false};
    std::atomic<std::uint32_t> overlappingBlocks{0};
    HANDLE ready = nullptr;
    HANDLE faultEvent = nullptr;
    HANDLE overlapEvent = nullptr;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SyntheticVst; }
