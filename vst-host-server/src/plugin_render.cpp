#include "plugin_render.h"
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace humming
{
PluginRender::PluginRender(juce::AudioProcessor& processor, PlaybackRuntime* playback, RenderObserver* observer)
    : processor_(processor), playback_(playback), observer_(observer),
      initialization_(playback ? playback->initialization() : std::vector<MidiAction>{}),
      quitGate_(playback ? playback->failureQuitGate() : localQuitGate_)
{
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) throw std::runtime_error("cannot create render stop event");
    // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION is supported on recent Windows 10.
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, 2, TIMER_ALL_ACCESS);
    if (!timer_) timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (!timer_)
    {
        CloseHandle(static_cast<HANDLE>(stopEvent_));
        throw std::runtime_error("cannot create render timer");
    }
    processor_.addListener(this);
}
PluginRender::~PluginRender()
{
    stop();
    processor_.removeListener(this);
    CloseHandle(static_cast<HANDLE>(timer_));
    CloseHandle(static_cast<HANDLE>(stopEvent_));
}
void PluginRender::start()
{
    if (thread_.joinable()) throw std::logic_error("render already started");
    if (failed() || quitGate_.quitCommitted())
        throw std::logic_error("failed or closing plugin instance cannot be restarted");
    segment_.setSize(std::max(2, std::max(processor_.getTotalNumInputChannels(),
                                          processor_.getTotalNumOutputChannels())), blockSize,
                     false, false, true);
    ResetEvent(static_cast<HANDLE>(stopEvent_));
    stopping_ = false;
    state_ = 0;
    silence_.invalidate();
    thread_ = std::thread(&PluginRender::run, this);
}
void PluginRender::stop()
{
    stopping_ = true;
    silence_.invalidate();
    SetEvent(static_cast<HANDLE>(stopEvent_));
    if (thread_.joinable()) thread_.join();
}
void PluginRender::requestSuspend() noexcept
{
    int running = 0;
    state_.compare_exchange_strong(running, 1);
}
bool PluginRender::suspended() const noexcept { return state_.load() == 2; }
void PluginRender::resume() noexcept { state_ = 0; }

void PluginRender::run() noexcept
{
    try { runImpl(); }
    catch (...) { reportFailure(); }
}

void PluginRender::reportFailure() noexcept
{
    if (playback_) playback_->notifyHostFailure();
    else quitGate_.reportFailure();
}

void PluginRender::runImpl()
{
    const HANDLE handles[]{static_cast<HANDLE>(stopEvent_), static_cast<HANDLE>(timer_)};
    juce::AudioBuffer<float> audio(segment_.getNumChannels(), blockSize);
    juce::MidiBuffer midi;
    constexpr std::size_t maxEvents = 16 * 128 + RealtimeVoices::capacity * 4;
    std::array<RenderMidiEvent, maxEvents> events{};
    midi.ensureSize(static_cast<int>((maxEvents + initialization_.size()) * 16));
    bool initialized = false;
    const auto addMidi = [&](MidiMessage type, int channel, int number, int value, int offset)
    {
        const auto status = type == MidiMessage::noteOn ? 0x90 :
                            type == MidiMessage::noteOff ? 0x80 : 0xb0;
        const unsigned char bytes[]{static_cast<unsigned char>(status | (channel - 1)),
                                    static_cast<unsigned char>(number), static_cast<unsigned char>(value)};
        return midi.addEvent(bytes, 3, offset);
    };
    using clock = std::chrono::steady_clock;
    const auto period = std::chrono::duration_cast<clock::duration>(
        std::chrono::duration<double>(blockSize / sampleRate));
    auto next = clock::now();
    while (!stopping_)
    {
        int requested = 1;
        state_.compare_exchange_strong(requested, 2);
        if (state_.load() == 0)
        {
            audio.clear();
            midi.clear();
            if (!initialized)
            {
                for (const auto& action : initialization_)
                    if (!addMidi(action.message, action.channel, action.number, action.value, 0))
                        throw std::runtime_error("cannot enqueue initialization MIDI");
                initialized = true;
            }
            bool hadMidi = false;
            const auto silenceToken = silence_.beginBlock();
            int offset = 0;
            while (offset < blockSize)
            {
                const int remaining = blockSize - offset;
                std::uint64_t receipt = 0;
                std::uint32_t consumed = 0;
                std::size_t written = 0;
                if (playback_ && playback_->render(remaining, events, written, consumed, receipt))
                {
                    if (consumed > static_cast<std::uint32_t>(remaining) || written > events.size())
                        throw std::runtime_error("invalid playback render result");
                    for (std::size_t i = 0; i < written; ++i)
                    {
                        const auto& event = events[i];
                        if (consumed ? event.sampleOffset >= consumed : event.sampleOffset != 0)
                            throw std::runtime_error("invalid playback MIDI offset");
                        if (!addMidi(event.message, event.channel, event.number, event.value,
                                     static_cast<int>(event.sampleOffset)))
                            throw std::runtime_error("cannot enqueue playback MIDI");
                    }
                }
                else if (playback_) ++refused_;
                hadMidi |= !midi.isEmpty();
                // Cleanup or refusal advances the plugin through the remainder
                // without advancing the score clock or retrying in this block.
                const int frames = consumed ? static_cast<int>(consumed) : remaining;
                if (offset == 0 && frames == blockSize)
                    processor_.processBlock(audio, midi);
                else
                {
                    segment_.setSize(audio.getNumChannels(), frames, false, false, true);
                    segment_.clear();
                    processor_.processBlock(segment_, midi);
                    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
                        audio.copyFrom(channel, offset, segment_, channel, 0, frames);
                }
                if (receipt)
                {
                    if (playback_->confirmsStop(receipt)) silence_.invalidate();
                    playback_->acknowledgeProcessed(receipt);
                }
                midi.clear();
                offset += frames;
            }
            silence_.observe(audio, processor_.getTotalNumOutputChannels(), hadMidi, silenceToken);
            if (observer_) observer_->rendered(audio);
            ++blocks_;
        }
        else
        {
            audio.clear();
            if (observer_) observer_->rendered(audio);
        }
        next += period;
        const auto now = clock::now();
        if (next < now) next = now + period;
        auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(next - now).count() / 100;
        LARGE_INTEGER due;
        due.QuadPart = -std::max<std::int64_t>(1, ticks);
        if (!SetWaitableTimer(static_cast<HANDLE>(timer_), &due, 0, nullptr, nullptr, FALSE))
        { reportFailure(); break; }
        const auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0) break;
        if (result != WAIT_OBJECT_0 + 1) { reportFailure(); break; }
    }
}
}
