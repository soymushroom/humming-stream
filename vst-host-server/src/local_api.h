#pragma once

#include "score_commands.h"
#include <ixwebsocket/IXWebSocketServer.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace humming
{
class PcmQueue;
class LocalApi
{
public:
    static constexpr std::size_t pcmPendingLimit = 64 * 1024;
    static constexpr auto pcmSendStallLimit = std::chrono::milliseconds(250);
    struct PcmTransportStats
    {
        std::uint64_t backpressureDisconnects;
        std::size_t pendingHighWaterBytes;
        std::size_t pendingAtLastDisconnectBytes;
        std::uint64_t stalledSendTimeouts;
        std::uint64_t lastStalledSendMs;
    };
    explicit LocalApi(ScoreCommands& commands, int port = 8765, PcmQueue* pcm = nullptr);
    ~LocalApi();
    bool start();
    void stop();
    PcmTransportStats pcmTransportStats() const noexcept;
private:
    class Server;
    void sendPcm();
    void watchPcm();
    void recordPending(std::size_t bytes) noexcept;
    ScoreCommands& commands;
    std::unique_ptr<Server> server;
    PcmQueue* pcm_;
    std::mutex subscriberMutex_;
    std::weak_ptr<ix::WebSocket> subscriber_;
    std::uint64_t generation_ = 0;
    std::weak_ptr<ix::WebSocket> inFlight_;
    std::uint64_t inFlightGeneration_ = 0, inFlightSerial_ = 0;
    std::chrono::steady_clock::time_point inFlightStarted_{};
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> backpressureDisconnects_{0};
    std::atomic<std::uint64_t> stalledSendTimeouts_{0}, lastStalledSendMs_{0};
    std::atomic<std::size_t> pendingHighWaterBytes_{0}, pendingAtLastDisconnectBytes_{0};
    std::thread sender_;
    std::thread watchdog_;
};
}
