#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <utility>

namespace humming
{
// The owner must outlive all issued tokens, including tokens moved to workers.
class CaptureGate
{
public:
    enum class ReserveFailure { none, reserved, stopBarrier };
    class Mutation
    {
    public:
        Mutation(Mutation&& other) noexcept : gate_(std::exchange(other.gate_, nullptr)) {}
        Mutation& operator=(Mutation&&) = delete;
        Mutation(const Mutation&) = delete;
        ~Mutation()
        {
            if (!gate_) return;
            std::lock_guard lock(gate_->mutex_);
            --gate_->active_;
        }
    private:
        friend class CaptureGate;
        explicit Mutation(CaptureGate& gate) noexcept : gate_(&gate) {}
        CaptureGate* gate_;
    };

    class Reservation
    {
    public:
        Reservation(Reservation&& other) noexcept : gate_(std::exchange(other.gate_, nullptr)) {}
        Reservation& operator=(Reservation&&) = delete;
        Reservation(const Reservation&) = delete;
        ~Reservation()
        {
            if (!gate_) return;
            std::lock_guard lock(gate_->mutex_);
            gate_->reserved_ = false;
            gate_->capturing_ = false;
            gate_->cancelled_ = false;
        }
        bool quiescent() const
        {
            std::lock_guard lock(gate_->mutex_);
            return gate_->active_ == 0;
        }
        // After success, retain this reservation until the plugin call returns.
        bool tryBeginCapture()
        {
            std::lock_guard lock(gate_->mutex_);
            if (gate_->cancelled_ || gate_->capturing_ || gate_->active_ != 0) return false;
            gate_->capturing_ = true;
            return true;
        }
        bool cancelled() const
        {
            std::lock_guard lock(gate_->mutex_);
            return gate_->cancelled_;
        }
    private:
        friend class CaptureGate;
        explicit Reservation(CaptureGate& gate) noexcept : gate_(&gate) {}
        CaptureGate* gate_;
    };

    class Stop
    {
    public:
        Stop(Stop&& other) noexcept
            : gate_(std::exchange(other.gate_, nullptr)), delivered_(other.delivered_) {}
        Stop& operator=(Stop&&) = delete;
        Stop(const Stop&) = delete;
        ~Stop()
        {
            if (!gate_) return;
            std::lock_guard lock(gate_->mutex_);
            if (!delivered_) gate_->stopPending_ = true;
            gate_->stopActive_ = false;
        }
        // Mark only after the runtime has accepted responsibility for this stop.
        void delivered() noexcept { delivered_ = true; }
    private:
        friend class CaptureGate;
        explicit Stop(CaptureGate& gate) noexcept : gate_(&gate) {}
        CaptureGate* gate_;
        bool delivered_ = false;
    };

    std::optional<Mutation> tryMutation()
    {
        std::lock_guard lock(mutex_);
        if (reserved_ || stopPending_ || stopActive_) return std::nullopt;
        ++active_;
        return Mutation(*this);
    }

    std::optional<Reservation> tryReserve(ReserveFailure* failure = nullptr)
    {
        std::lock_guard lock(mutex_);
        if (failure) *failure = ReserveFailure::none;
        if (reserved_)
        {
            if (failure) *failure = ReserveFailure::reserved;
            return std::nullopt;
        }
        if (stopPending_ || stopActive_)
        {
            if (failure) *failure = ReserveFailure::stopBarrier;
            return std::nullopt;
        }
        reserved_ = true;
        return Reservation(*this);
    }

    void requestStop()
    {
        std::lock_guard lock(mutex_);
        stopPending_ = true;
        if (reserved_ && !capturing_) cancelled_ = true;
    }

    bool stopPending()
    {
        std::lock_guard lock(mutex_);
        return stopPending_ || stopActive_;
    }

    std::optional<Stop> tryTakeStop()
    {
        std::lock_guard lock(mutex_);
        if (!stopPending_ || stopActive_ || reserved_ || active_) return std::nullopt;
        stopPending_ = false;
        stopActive_ = true;
        return Stop(*this);
    }

private:
    std::mutex mutex_;
    std::size_t active_ = 0;
    bool reserved_ = false;
    bool capturing_ = false;
    bool cancelled_ = false;
    bool stopPending_ = false;
    bool stopActive_ = false;
};
}
