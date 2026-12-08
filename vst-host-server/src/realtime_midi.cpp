#include "realtime_midi.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace humming
{
MidiRenderPlan::MidiRenderPlan(const MidiSchedule& schedule)
{
    std::array<std::array<std::size_t, 128>, 16> pending{};
    for (auto& channel : pending) channel.fill(std::numeric_limits<std::size_t>::max());
    for (const auto& event : schedule.events())
    {
        if (event.role != MidiRole::trigger)
        {
            events_.push_back({event, 0});
            continue;
        }
        auto& slot = pending[event.channel - 1][event.number];
        if (event.message == MidiMessage::noteOn)
        {
            if (slot != std::numeric_limits<std::size_t>::max()) throw std::invalid_argument("overlapping trigger");
            slot = events_.size();
            events_.push_back({event, 0});
        }
        else if (event.message == MidiMessage::noteOff)
        {
            if (slot == std::numeric_limits<std::size_t>::max() || event.sample <= events_[slot].midi.sample)
                throw std::invalid_argument("invalid trigger end");
            events_[slot].duration = static_cast<std::uint64_t>(event.sample - events_[slot].midi.sample);
            slot = std::numeric_limits<std::size_t>::max();
        }
        else throw std::invalid_argument("invalid trigger message");
    }
    for (const auto& event : events_)
        if (event.midi.role == MidiRole::trigger && !event.duration)
            throw std::invalid_argument("missing trigger end");
}

MidiRenderPlan::MidiRenderPlan(const MidiSchedule& schedule, std::int64_t begin, std::int64_t end)
{
    if (begin < 0 || end <= begin || schedule.safeSelectionCut(begin) != begin ||
        schedule.safeSelectionCut(end) != end)
        throw std::invalid_argument("invalid or unsafe MIDI segment");
    constexpr auto empty = std::numeric_limits<std::size_t>::max();
    constexpr auto other = empty - 1;
    std::array<std::array<std::size_t, 128>, 16> pending{};
    for (auto& channel : pending) channel.fill(empty);
    for (const auto& event : schedule.events())
    {
        const bool owned = event.sample >= begin && event.sample < end;
        if (event.role != MidiRole::trigger)
        {
            if (owned)
            {
                auto shifted = event;
                shifted.sample -= begin;
                events_.push_back({shifted, 0});
            }
            continue;
        }
        auto& slot = pending[event.channel - 1][event.number];
        if (event.message == MidiMessage::noteOn)
        {
            if (slot != empty) throw std::invalid_argument("overlapping trigger");
            if (owned)
            {
                slot = events_.size();
                auto shifted = event;
                shifted.sample -= begin;
                events_.push_back({shifted, 0});
            }
            else slot = other;
        }
        else if (event.message == MidiMessage::noteOff)
        {
            if (slot == empty) throw std::invalid_argument("invalid trigger end");
            if (slot != other)
            {
                const auto onset = events_[slot].midi.sample + begin;
                if (event.sample <= onset) throw std::invalid_argument("invalid trigger end");
                events_[slot].duration = static_cast<std::uint64_t>(event.sample - onset);
            }
            slot = empty;
        }
        else throw std::invalid_argument("invalid trigger message");
    }
    for (const auto& event : events_)
        if (event.midi.role == MidiRole::trigger && !event.duration)
            throw std::invalid_argument("missing trigger end");
}

bool RealtimeMidi::drained() const noexcept { return !plan_ || next_ == plan_->events_.size(); }

bool RealtimeMidi::pendingStart(VoiceRetime& voice) const noexcept
{
    if (!plan_) return false;
    for (auto i = next_; i < plan_->events_.size() && plan_->events_[i].midi.sample == sample_; ++i)
    {
        const auto& item = plan_->events_[i];
        if (item.midi.role == MidiRole::trigger && item.midi.message == MidiMessage::noteOn)
        {
            voice = {item.midi.channel, item.midi.number, pendingDuration_ ? pendingDuration_ : item.duration};
            return true;
        }
    }
    return false;
}

bool RealtimeMidi::retimePendingStart(const VoiceRetime& voice) noexcept
{
    VoiceRetime pending{};
    if (!voice.remainingSamples || !pendingStart(pending) ||
        pending.channel != voice.channel || pending.note != voice.note) return false;
    pendingDuration_ = voice.remainingSamples;
    return true;
}

std::unique_ptr<MidiRenderPlan> RealtimeMidi::prependPending(const MidiRenderPlan& following,
                                                             const VoiceRetime& voice) const
{
    VoiceRetime pending{};
    if (!voice.remainingSamples || !pendingStart(pending) ||
        pending.channel != voice.channel || pending.note != voice.note) return {};
    auto combined = std::make_unique<MidiRenderPlan>(following);
    std::vector<MidiRenderPlan::Event> prefix;
    const auto end = plan_->pendingPrefixCount_ ? plan_->pendingPrefixCount_ : plan_->events_.size();
    if (end < next_) return {};
    for (auto i = next_; i < end; ++i)
    {
        auto item = plan_->events_[i];
        if (item.midi.sample != sample_) return {};
        item.midi.sample = 0;
        if (item.midi.role == MidiRole::trigger)
        {
            if (item.midi.channel != voice.channel || item.midi.number != voice.note) return {};
            item.duration = voice.remainingSamples;
        }
        prefix.push_back(item);
    }
    combined->events_.insert(combined->events_.begin(), prefix.begin(), prefix.end());
    combined->pendingPrefixCount_ = prefix.size();
    return combined;
}

bool RealtimeMidi::replacePending(const MidiRenderPlan& plan) noexcept
{
    VoiceRetime pending{};
    if (!pendingStart(pending)) return false;
    plan_ = &plan;
    next_ = 0;
    sample_ = 0;
    pendingDuration_ = 0;
    return true;
}

bool RealtimeMidi::attach(const MidiRenderPlan& plan) noexcept
{
    if (!drained()) return false;
    plan_ = &plan;
    next_ = 0;
    sample_ = 0;
    pendingDuration_ = 0;
    return true;
}
bool RealtimeMidi::detach() noexcept
{
    if (!drained()) return false;
    plan_ = nullptr;
    next_ = 0;
    sample_ = 0;
    pendingDuration_ = 0;
    return true;
}
bool RealtimeMidi::canContinuePreparation(const MidiRenderPlan& plan) const noexcept
{
    if (!plan_) return false;
    std::size_t count = 0;
    while (count < plan.events_.size() && plan.events_[count].midi.sample < sample_) ++count;
    if (count != next_) return false;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& a = plan_->events_[i].midi;
        const auto& b = plan.events_[i].midi;
        if (a.role == MidiRole::trigger || a.sample != b.sample || a.message != b.message ||
            a.role != b.role || a.channel != b.channel || a.number != b.number || a.value != b.value)
            return false;
    }
    return true;
}

bool RealtimeMidi::continuePreparation(const MidiRenderPlan& plan) noexcept
{
    if (!canContinuePreparation(plan)) return false;
    plan_ = &plan;
    return true;
}

bool RealtimeMidi::cancelPending(std::span<RenderMidiEvent> output, std::size_t& written) noexcept
{
    written = 0;
    std::size_t count = 0;
    for (std::size_t channel = 0; channel < keys_.size(); ++channel)
        for (std::size_t key = 0; key < keys_[channel].size(); ++key)
            if (keys_[channel][key] && !voices_.active(static_cast<int>(channel + 1), static_cast<int>(key)))
                ++count;
    if (count > output.size()) return false;
    for (std::size_t channel = 0; channel < keys_.size(); ++channel)
        for (std::size_t key = 0; key < keys_[channel].size(); ++key)
            if (keys_[channel][key] && !voices_.active(static_cast<int>(channel + 1), static_cast<int>(key)))
            {
                output[written++] = {0, MidiMessage::noteOff, MidiRole::selection,
                                     static_cast<int>(channel + 1), static_cast<int>(key), 0};
                keys_[channel][key] = false;
            }
    plan_ = nullptr;
    next_ = 0;
    sample_ = 0;
    pendingDuration_ = 0;
    return true;
}

bool RealtimeMidi::renderSegments(std::span<const Segment> segments,
                                  std::span<RenderMidiEvent> output,
                                  std::size_t& written) noexcept
{
    written = 0;
    if (segments.empty()) return false;
    if (segments.size() == 1 && !segments.front().plan)
        return render(PlaybackState::Playing, segments.front().frames, output, written);
    auto candidate = *this;
    std::uint32_t offset = 0;
    std::size_t total = 0;
    for (const auto& segment : segments)
    {
        if (!segment.frames || segment.frames > std::numeric_limits<std::uint32_t>::max() - offset ||
            (segment.plan && !candidate.attach(*segment.plan))) return false;
        std::size_t count = 0;
        if (!candidate.render(PlaybackState::Playing, segment.frames, output.subspan(total), count))
            return false;
        for (auto& event : output.subspan(total, count)) event.sampleOffset += offset;
        total += count;
        offset += segment.frames;
    }
    *this = candidate;
    written = total;
    return true;
}

bool RealtimeMidi::render(PlaybackState state, std::uint32_t frames,
                          std::span<RenderMidiEvent> output, std::size_t& written) noexcept
{
    written = 0;
    if (!frames || (state == PlaybackState::Playing && plan_ &&
                    sample_ > std::numeric_limits<std::int64_t>::max() - frames)) return false;
    auto voices = voices_;
    auto keys = keys_;
    auto next = next_;
    auto sample = sample_;
    auto pendingDuration = pendingDuration_;
    std::array<VoiceStart, RealtimeVoices::capacity> starts{};
    std::array<RenderMidiEvent, RealtimeVoices::capacity * 4> selected{};
    std::size_t startCount = 0, selectedCount = 0;
    const bool waitingStart = state == PlaybackState::WaitingForData && plan_ &&
        next < plan_->events_.size() && plan_->events_[next].midi.sample == sample;
    if ((state == PlaybackState::Playing || waitingStart) && plan_)
    {
        const auto end = waitingStart ? sample : sample + frames;
        while (next < plan_->events_.size() &&
               (waitingStart ? plan_->events_[next].midi.sample == sample
                             : plan_->events_[next].midi.sample < end))
        {
            const auto& item = plan_->events_[next++];
            if (item.midi.sample < sample) return false;
            const auto offset = static_cast<std::uint32_t>(item.midi.sample - sample);
            if (item.midi.role == MidiRole::trigger)
            {
                if (startCount == starts.size()) return false;
                starts[startCount++] = {offset, pendingDuration ? pendingDuration : item.duration,
                                        item.midi.channel, item.midi.number, item.midi.value};
                pendingDuration = 0;
            }
            else
            {
                if (selectedCount == selected.size()) return false;
                selected[selectedCount++] = {offset, item.midi.message, item.midi.role,
                                              item.midi.channel, item.midi.number, item.midi.value};
            }
        }
        if (!waitingStart) sample = end;
    }
    std::array<VoiceEvent, RealtimeVoices::capacity * 2> voiceEvents{};
    std::size_t voiceCount = 0;
    if (!voices.render(waitingStart ? PlaybackState::Playing : state, frames,
                       std::span(starts).first(startCount), voiceEvents, voiceCount)) return false;
    std::array<RenderMidiEvent, 16 * 128 + RealtimeVoices::capacity * 4> merged{};
    std::size_t vi = 0, si = 0, count = 0;
    const auto push = [&](RenderMidiEvent event) {
        if (count == merged.size()) return false;
        if (event.message != MidiMessage::controlChange)
        {
            auto& key = keys[event.channel - 1][event.number];
            if (event.message == MidiMessage::noteOn) { if (key) return false; key = true; }
            else { if (!key) return false; key = false; }
        }
        merged[count++] = event;
        return true;
    };
    while (si < selectedCount || vi < voiceCount)
    {
        const bool voiceFirst = vi < voiceCount &&
            (si == selectedCount || voiceEvents[vi].sampleOffset < selected[si].sampleOffset ||
             (voiceEvents[vi].sampleOffset == selected[si].sampleOffset &&
              voiceEvents[vi].message == MidiMessage::noteOff));
        if (voiceFirst)
        {
            const auto& v = voiceEvents[vi++];
            if (!push({v.sampleOffset, v.message, MidiRole::trigger, v.channel, v.note, v.velocity})) return false;
        }
        else if (!push(selected[si++])) return false;
    }
    if (state == PlaybackState::Stopped)
        for (std::size_t channel = 0; channel < keys.size(); ++channel)
            for (std::size_t key = 0; key < keys[channel].size(); ++key)
                if (keys[channel][key] &&
                    !push({0, MidiMessage::noteOff, MidiRole::selection, static_cast<int>(channel + 1),
                           static_cast<int>(key), 0})) return false;
    if (count > output.size()) return false;
    std::copy_n(merged.begin(), count, output.begin());
    voices_ = voices;
    keys_ = keys;
    next_ = next;
    sample_ = sample;
    pendingDuration_ = pendingDuration;
    if (state == PlaybackState::Stopped)
    {
        plan_ = nullptr;
        next_ = 0;
        sample_ = 0;
        pendingDuration_ = 0;
    }
    written = count;
    return true;
}
}
