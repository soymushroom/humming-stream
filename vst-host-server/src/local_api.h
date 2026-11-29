#pragma once

#include "score_commands.h"
#include <ixwebsocket/IXWebSocketServer.h>
#include <atomic>
#include <mutex>
#include <thread>

namespace humming
{
class PcmQueue;
class LocalApi
{
public:
    explicit LocalApi(ScoreCommands& commands, int port = 8765, PcmQueue* pcm = nullptr);
    ~LocalApi();
    bool start();
    void stop();
private:
    class Server;
    void sendPcm();
    ScoreCommands& commands;
    std::unique_ptr<Server> server;
    PcmQueue* pcm_;
    std::mutex subscriberMutex_;
    std::weak_ptr<ix::WebSocket> subscriber_;
    std::uint64_t generation_ = 0;
    std::atomic<bool> stopping_{false};
    std::thread sender_;
};
}
