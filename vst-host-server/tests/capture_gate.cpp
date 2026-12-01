#include "capture_gate.h"

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

int main()
{
    humming::CaptureGate gate;
    std::promise<bool> started;
    auto entered = started.get_future();
    std::atomic<bool> release{false};
    std::thread prior([&] {
        auto mutation = gate.tryMutation();
        started.set_value(mutation.has_value());
        if (!mutation) return;
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
    });
    if (entered.wait_for(std::chrono::seconds(5)) != std::future_status::ready || !entered.get())
    {
        release.store(true, std::memory_order_release);
        prior.join();
        return 1;
    }
    auto reservation = gate.tryReserve();
    if (!reservation)
    {
        release.store(true, std::memory_order_release);
        prior.join();
        return 1;
    }
    bool ok = !reservation->quiescent() &&
              !gate.tryMutation().has_value() && !gate.tryReserve().has_value();
    release.store(true, std::memory_order_release);
    prior.join();
    ok &= reservation->quiescent() && !gate.tryMutation().has_value();
    reservation.reset();
    auto later = gate.tryMutation();
    ok &= later.has_value();
    if (!later) return 1;
    std::promise<void> transferred, finish;
    auto ready = transferred.get_future();
    auto done = finish.get_future();
    std::thread consumer([token = std::move(*later), &transferred, &done]() mutable {
        transferred.set_value();
        done.wait();
    });
    later.reset();
    if (ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        ok = false;
    auto next = gate.tryReserve();
    ok &= next.has_value() && !next->quiescent();
    finish.set_value();
    consumer.join();
    ok &= next && next->quiescent();
    next.reset();

    auto active = gate.tryMutation();
    if (!active) return 1;
    gate.requestStop();
    ok &= !gate.tryTakeStop() && !gate.tryReserve() && !gate.tryMutation();
    active.reset();
    auto pendingStop = gate.tryTakeStop();
    ok &= pendingStop.has_value();
    if (!pendingStop) return 1;
    pendingStop->delivered();
    pendingStop.reset();

    auto before = gate.tryReserve();
    if (!before) return 1;
    gate.requestStop();
    ok &= before->cancelled() && !before->tryBeginCapture() &&
          !gate.tryTakeStop() && !gate.tryMutation();
    before.reset();
    auto stop = gate.tryTakeStop();
    ok &= stop.has_value() && !gate.tryMutation() && !gate.tryReserve();
    gate.requestStop();
    ok &= !gate.tryTakeStop();
    if (!stop) return 1;
    stop->delivered();
    stop.reset();
    auto secondStop = gate.tryTakeStop();
    ok &= secondStop.has_value() && !gate.tryMutation();
    if (!secondStop) return 1;
    secondStop.reset();
    auto retryStop = gate.tryTakeStop();
    ok &= retryStop.has_value() && !gate.tryMutation();
    if (!retryStop) return 1;
    retryStop->delivered();
    retryStop.reset();

    auto during = gate.tryReserve();
    if (!during) return 1;
    ok &= during->tryBeginCapture() && !during->tryBeginCapture();
    gate.requestStop();
    ok &= !during->cancelled() && !gate.tryTakeStop() && !gate.tryMutation();
    during.reset();
    auto deferredStop = gate.tryTakeStop();
    ok &= deferredStop.has_value() && !gate.tryMutation();
    if (!deferredStop) return 1;
    deferredStop->delivered();
    deferredStop.reset();
    ok &= gate.tryMutation().has_value();

    for (int i = 0; i < 200; ++i)
    {
        auto racing = gate.tryReserve();
        if (!racing) return 1;
        std::atomic<bool> go{false};
        std::thread stopper([&] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            gate.requestStop();
        });
        go.store(true, std::memory_order_release);
        const bool begun = racing->tryBeginCapture();
        stopper.join();
        ok &= racing->cancelled() != begun && !gate.tryTakeStop();
        racing.reset();
        auto racedStop = gate.tryTakeStop();
        if (!racedStop) return 1;
        racedStop->delivered();
    }
    return ok ? 0 : 1;
}
