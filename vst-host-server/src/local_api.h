#pragma once

#include "score_commands.h"
#include <ixwebsocket/IXWebSocketServer.h>

namespace humming
{
class LocalApi
{
public:
    explicit LocalApi(ScoreCommands& commands, int port = 8765);
    bool start();
    void stop();
private:
    ScoreCommands& commands;
    ix::WebSocketServer server;
};
}
