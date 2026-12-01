#include "plugin_render.h"
#include "synthetic_capture_report.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

namespace
{
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
std::int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
template<class F> void eventually(F condition, const char* message)
{
    const auto deadline = Clock::now() + 10s;
    while (!condition() && Clock::now() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    require(condition(), message);
}

class TimedProcessor final : public juce::AudioProcessor
{
public:
    explicit TimedProcessor(juce::AudioPluginInstance& p)
        : AudioProcessor(BusesProperties().withOutput("out", juce::AudioChannelSet::stereo(), true)), plugin(p) {}
    struct Call { std::int64_t begin = 0, end = 0; bool marked = false; };
    void processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        if (count == 0) midi.addEvent(juce::MidiMessage::controllerEvent(16, 119, 42), 0);
        const auto start = nowNs();
        plugin.processBlock(audio, midi);
        const auto end = nowNs();
        if (count < calls.size())
            calls[count++] = {start, end, audio.getNumChannels() > 0 && audio.getSample(0, 0) == 0.125f};
        else overflow = true;
    }
    const juce::String getName() const override { return "timed synthetic wrapper"; }
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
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
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}
    juce::AudioPluginInstance& plugin;
    std::array<Call, 512> calls{};
    std::size_t count = 0;
    bool overflow = false;
};
}

int main(int argc, char** argv)
{
    require(argc == 2 && juce::File(argv[1]).getFileName() == "Humming Synthetic.vst3",
            "expected the project-built Humming Synthetic.vst3 only");
    juce::ScopedJuceInitialiser_GUI juce;
    juce::AudioPluginFormatManager formats;
    formats.addFormat(new juce::VST3PluginFormat());
    juce::OwnedArray<juce::PluginDescription> types;
    formats.getFormat(0)->findAllTypesForFile(types, argv[1]);
    require(types.size() == 1 && types[0]->manufacturerName == "HummingSynthetic",
            "expected synthetic VST description");
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    bool created = false;
    formats.createPluginInstanceAsync(*types[0], 48000, 512,
        [&](std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String&) {
            plugin = std::move(instance);
            created = true;
        });
    eventually([&] { return created; }, "synthetic VST creation timed out");
    require(plugin != nullptr, "synthetic VST failed to load");
    plugin->setRateAndBufferSizeDetails(48000, 512);
    plugin->prepareToPlay(48000, 512);
    TimedProcessor timed(*plugin);
    humming::PluginRender render(timed);
    render.start();
    eventually([&] { return render.blocks() >= 12 || render.failed(); }, "baseline timed out");
    require(!render.failed(), "baseline render failed");

    juce::MemoryBlock state;
    const auto stateStart = nowNs();
    plugin->getStateInformation(state);
    const auto stateEnd = nowNs();
    std::this_thread::sleep_for(120ms);
    render.stop();
    plugin->releaseResources();

    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), static_cast<int>(state.getSize()));
    require(xml != nullptr, "missing VST3 state XML");
    const auto* component = xml->getChildByName("IComponent");
    require(component != nullptr, "missing VST3 component state");
    juce::MemoryBlock bytes;
    require(bytes.fromBase64Encoding(component->getAllSubText()) && bytes.getSize() >= sizeof(SyntheticCaptureReport),
            "missing synthetic capture report");
    SyntheticCaptureReport report;
    std::memcpy(&report, bytes.getData(), sizeof(report));
    require(report.magic == SyntheticCaptureReport::signature && report.startNs >= stateStart &&
            report.endNs <= stateEnd && report.endNs > report.startNs, "invalid synthetic capture report");
    require(!timed.overflow && !render.failed(), "render measurements overflowed or failed");

    std::size_t during = 0, marked = 0;
    std::int64_t maxGap = 0, minGap = INT64_MAX, sumGap = 0, maxDuration = 0;
    std::size_t gaps = 0;
    const auto ms = [](std::int64_t ns) { return ns / 1e6; };
    std::cout << "wrapper getState start=0 ms end=" << ms(stateEnd - stateStart)
              << " ms; synthetic getState start=" << ms(report.startNs - stateStart)
              << " ms end=" << ms(report.endNs - stateStart) << " ms; messageThread=" << report.messageThread << '\n';
    for (std::size_t i = 0; i < timed.count; ++i)
    {
        const auto& call = timed.calls[i];
        const auto gap = i ? call.begin - timed.calls[i - 1].begin : 0;
        std::cout << "block " << i << " start=" << ms(call.begin - stateStart)
                  << " ms end=" << ms(call.end - stateStart) << " ms interval=" << ms(gap)
                  << " ms captureMarker=" << call.marked << '\n';
        if (call.begin < report.endNs && call.end > report.startNs)
            maxDuration = std::max(maxDuration, call.end - call.begin);
        if (call.begin >= report.startNs && call.begin < report.endNs)
        {
            ++during;
            marked += call.marked;
        }
        // Include intervals crossing either boundary, even if a callback blocks
        // for the whole capture and no callback starts within the interval.
        if (i && timed.calls[i - 1].begin < report.endNs && call.begin >= report.startNs)
        {
            maxGap = std::max(maxGap, gap);
            minGap = std::min(minGap, gap);
            sumGap += gap;
            ++gaps;
        }
    }
    constexpr std::int64_t nominalPeriodNs = 512000000000LL / 48000;
    std::cout << "process starts during capture=" << during << "; plugin overlap count=" << report.overlappingBlocks
              << "; audio markers=" << marked << "; start interval min/mean/max="
              << ms(gaps ? minGap : 0) << "/" << ms(gaps ? sumGap / gaps : 0) << "/" << ms(maxGap)
              << " ms; maximum interval excess over 512/48000=" << ms(std::max<std::int64_t>(0, maxGap - nominalPeriodNs))
              << " ms; maximum process call duration=" << ms(maxDuration) << " ms\n";
    require(report.messageThread && report.endNs - report.startNs >= 160000000 &&
            during >= 3 && report.overlappingBlocks >= 3 && marked >= 3,
            "concurrent synthetic capture/process observation failed");
    return 0;
}
