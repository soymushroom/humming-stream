#pragma once

#include "score_commands.h"
#include <ixwebsocket/IXWebSocketServer.h>

namespace humming
{
class LocalApi
{
public:
    explicit LocalApi(ScoreCommands& commands, int port = 8765);
    ~LocalApi();
    bool start();
    void stop();
private:
    class Server;
    ScoreCommands& commands;
    std::unique_ptr<Server> server;
};
}
