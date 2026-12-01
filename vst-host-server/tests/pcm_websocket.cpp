#define NOMINMAX
#include "local_api.h"
#include "pcm_stream.h"
#include "unavailable_playback.h"
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>
#include <condition_variable>
#include <cstdlib>
#include <iostream>

using namespace humming;
void require(bool ok, const char* text) { if (!ok) { std::cerr << text << '\n'; std::exit(1); } }
class Client
{
public:
    explicit Client(int port)
    {
        socket.setUrl("ws://127.0.0.1:" + std::to_string(port));
        socket.disableAutomaticReconnection();
        socket.setExtraHeaders({{"Origin", "http://localhost:5173"}});
        socket.setOnMessageCallback([this](const ix::WebSocketMessagePtr& msg) {
            std::lock_guard lock(mutex);
            if (msg->type == ix::WebSocketMessageType::Open) opened = true;
            if (msg->type == ix::WebSocketMessageType::Message)
            {
                if (msg->binary) binary = msg->str;
                else text = msg->str;
            }
            cv.notify_all();
        });
        socket.start();
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, std::chrono::seconds(10), [&] { return opened; }), "connect");
    }
    ~Client() { socket.stop(); }
    std::string command(const char* command)
    {
        { std::lock_guard lock(mutex); text.clear(); }
        socket.sendText(command);
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, std::chrono::seconds(10), [&] { return !text.empty(); }), "command response");
        return text;
    }
    std::string frame()
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, std::chrono::seconds(10), [&] { return !binary.empty(); }), "PCM frame");
        auto result = binary;
        binary.clear();
        return result;
    }
    ix::WebSocket socket;
private:
    std::mutex mutex;
    std::condition_variable cv;
    bool opened = false;
    std::string text, binary;
};
int main()
{
    require(ix::initNetSystem(), "network init");
    {
        NotationCapabilities capabilities{{}, {}, {}};
        ScoreStream stream(":memory:", capabilities);
        UnavailablePlayback playback;
        ScoreCommands commands(stream, capabilities, playback);
        PcmQueue pcm;
        const auto port = ix::getFreePort();
        require(port > 0, "test port");
        LocalApi server(commands, port, &pcm);
        require(server.start(), "server start");
        juce::AudioBuffer<float> audio(2, 512);
        audio.clear();
        audio.setSample(0, 0, 1.0f);
        {
            Client first(port), second(port);
            require(first.command(R"({"type":"subscribePcm"})").find("\"ok\":true") != std::string::npos, "subscribe");
            require(second.command(R"({"type":"subscribePcm"})").find("\"ok\":false") != std::string::npos, "second subscriber");
            require(second.command(R"({"type":"getPlaybackStatus"})").find("WaitingForData") != std::string::npos, "control client");
            pcm.rendered(audio);
            auto firstFrame = first.frame();
            require(firstFrame.size() == PcmQueue::bytes && static_cast<unsigned char>(firstFrame[10]) == 0x80 &&
                    static_cast<unsigned char>(firstFrame[11]) == 0x3f, "first PCM frame");
            std::thread render([&] { for (int i = 0; i < 1000; ++i) pcm.rendered(audio); });
            first.socket.stop();
            render.join();
            // Wait until the server has observed the disconnect.
            bool subscribed = false;
            for (int i = 0; i < 100 && !subscribed; ++i)
            {
                subscribed = second.command(R"({"type":"subscribePcm"})").find("\"ok\":true") != std::string::npos;
                if (!subscribed) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            require(subscribed, "reconnect subscription");
            pcm.rendered(audio);
            auto secondFrame = second.frame();
            std::uint64_t position = 0;
            require(secondFrame.size() == PcmQueue::bytes, "reconnect frame size");
            for (int i = 0; i < 8; ++i)
                position |= std::uint64_t(static_cast<unsigned char>(secondFrame[i])) << (8 * i);
            require(position == 1001 * 512, "reconnect position");
            server.stop();
        }
    }
    ix::uninitNetSystem();
}
