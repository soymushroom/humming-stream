#include "playback_boundary.h"

namespace humming
{
namespace
{
struct LockedLease : PlaybackLease
{
    explicit LockedLease(std::mutex& mutex) : lock(mutex) {}
    std::unique_lock<std::mutex> lock;
};
const char* name(PlaybackState state)
{
    switch (state)
    {
        case PlaybackState::Playing: return "Playing";
        case PlaybackState::Paused: return "Paused";
        case PlaybackState::Stopped: return "Stopped";
        case PlaybackState::WaitingForData: return "WaitingForData";
    }
    return "WaitingForData";
}
}

ScorePlaybackBoundary::ScorePlaybackBoundary(ScoreStream& stream) : control_(stream) {}
std::unique_ptr<PlaybackLease> ScorePlaybackBoundary::acquireEditLease()
{
    auto lease = std::make_unique<LockedLease>(mutex_);
    lease->guard = control_.editGuard();
    return lease;
}
PlaybackStatus ScorePlaybackBoundary::status() { return {name(control_.state()), control_.position()}; }
bool ScorePlaybackBoundary::room() const noexcept
{
    return write_.load(std::memory_order_relaxed) - read_.load(std::memory_order_acquire) < capacity;
}
void ScorePlaybackBoundary::publish(PlaybackEffects effects) noexcept
{
    const auto index = write_.load(std::memory_order_relaxed);
    notices_[index % capacity] = {control_.state(), effects.endNotes, effects.restoreNotes};
    write_.store(index + 1, std::memory_order_release);
}
void ScorePlaybackBoundary::start(const ScorePosition& position)
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto effects = control_.start(position);
    publish(effects);
}
void ScorePlaybackBoundary::pause()
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    if (!control_.pause()) throw ScoreError("InvalidPlaybackState", "cannot pause");
    publish({});
}
void ScorePlaybackBoundary::resume()
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    PlaybackEffects effects;
    if (!control_.resume(effects)) throw ScoreError("InvalidPlaybackState", "cannot resume");
    publish(effects);
}
void ScorePlaybackBoundary::stop()
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto effects = control_.stop();
    publish(effects);
}
void ScorePlaybackBoundary::skip(SkipDirection direction, std::size_t count)
{
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto effects = control_.skip(direction, count);
    publish(effects);
}
ScorePosition ScorePlaybackBoundary::nextUnrenderedPosition()
{
    if (!control_.position()) throw ScoreError("InvalidPosition", "no next-unrendered position");
    return *control_.position();
}
void ScorePlaybackBoundary::scoreChanged() noexcept { changed_.store(true, std::memory_order_release); }
void ScorePlaybackBoundary::acknowledgeNextUnrendered(const ScorePosition& position)
{
    std::lock_guard lock(mutex_);
    control_.acknowledgeNextUnrendered(position);
}
void ScorePlaybackBoundary::reachedEnd()
{
    std::lock_guard lock(mutex_);
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    const auto previous = control_.state();
    control_.reachedEnd();
    if (previous != control_.state()) publish({});
}
bool ScorePlaybackBoundary::notifyAppended(const ScorePosition& firstNewPosition)
{
    std::lock_guard lock(mutex_);
    if (!room()) throw ScoreError("PlaybackLimitReached", "playback notice queue is full");
    if (!control_.appended(firstNewPosition)) return false;
    publish({});
    return true;
}
bool ScorePlaybackBoundary::takeNotice(PlaybackNotice& notice) noexcept
{
    const auto index = read_.load(std::memory_order_relaxed);
    if (index == write_.load(std::memory_order_acquire)) return false;
    notice = notices_[index % capacity];
    read_.store(index + 1, std::memory_order_release);
    return true;
}
}
