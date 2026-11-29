#include <juce_audio_processors/juce_audio_processors.h>
#include <cstring>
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
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        buffer.clear();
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
    void getStateInformation(juce::MemoryBlock& block) override { block.append(&value, sizeof(value)); }
    void setStateInformation(const void* data, int bytes) override
    {
        if (bytes == sizeof(value)) { std::memcpy(&value, data, sizeof(value)); ++value; }
    }
private:
    int value = 17;
    HANDLE ready = nullptr;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SyntheticVst; }
