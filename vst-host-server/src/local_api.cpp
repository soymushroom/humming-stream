#include "local_api.h"

namespace humming
{
LocalApi::LocalApi(ScoreCommands& c, int port) : commands(c), server(port, "127.0.0.1")
{
    server.disablePerMessageDeflate();
    server.setOnClientMessageCallback([this](std::shared_ptr<ix::ConnectionState>, ix::WebSocket& socket,
                                              const ix::WebSocketMessagePtr& message) {
        if (message->type == ix::WebSocketMessageType::Message && !message->binary)
        {
            const auto response = commands.executeJson(message->str);
            socket.sendText(juce::JSON::toString(response, true).toStdString());
        }
    });
}
bool LocalApi::start() { return server.listenAndStart(); }
void LocalApi::stop() { server.stop(); }
}
