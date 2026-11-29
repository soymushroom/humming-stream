#include <juce_audio_processors/juce_audio_processors.h>
#include "synthetic_capture_report.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#define NOMINMAX
#include <windows.h>

class SyntheticVst final : public juce::AudioProcessor
{
public:
    SyntheticVst() : AudioProcessor(BusesProperties().withOutput("out", juce::AudioChannelSet::stereo(), true))
    {
        const auto name = L"Local\\humming-synthetic-render-" + std::to_wstring(GetCurrentProcessId());
        ready = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    }
    ~SyntheticVst() override { if (ready) CloseHandle(ready); }
    const juce::String getName() const override { return "Humming synthetic"; }
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        buffer.clear();
        const bool duringCapture = captureRunning.load();
        if (duringCapture) ++overlappingBlocks;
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
            if (buffer.getNumChannels() > 1) buffer.setSample(1, sample, static_cast<float>(flags) / 100.0f);
        }
        if (duringCapture && buffer.getNumChannels() > 0) buffer.setSample(0, 0, 0.125f);
        if (ready) SetEvent(ready);
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor(*this); }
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
        if (bytes == sizeof(value)) { std::memcpy(&value, data, sizeof(value)); ++value; }
    }
private:
    int value = 17;
    int flags = 0;
    bool playing = false;
    std::atomic<bool> captureArmed{false}, captureRunning{false};
    std::atomic<std::uint32_t> overlappingBlocks{0};
    HANDLE ready = nullptr;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SyntheticVst; }
