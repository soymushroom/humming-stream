#include "local_api.h"
#include "mcp_adapter.h"
#include <ixwebsocket/IXNetSystem.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

namespace
{
std::atomic<bool> running{true};
void stopSignal(int) { running = false; }

bool readLine(std::istream& input, std::string& line)
{
    line.clear();
    char ch;
    bool read = false;
    while (input.get(ch))
    {
        read = true;
        if (ch == '\n') break;
        if (line.size() <= 1024 * 1024) line.push_back(ch);
    }
    return read;
}

class UnavailablePlayback : public humming::PlaybackBoundary
{
public:
    std::unique_ptr<humming::PlaybackLease> acquireEditLease() override
    {
        return std::make_unique<humming::PlaybackLease>();
    }
    humming::PlaybackStatus status() override { return {"WaitingForData", std::nullopt}; }
    void start(const humming::ScorePosition&) override
    {
        throw humming::ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    humming::ScorePosition nextUnrenderedPosition() override
    {
        throw humming::ScoreError("PlaybackUnavailable", "playback engine is not implemented");
    }
    void scoreChanged() noexcept override {}
};
}

int main(int argc, char** argv)
{
    const bool mcp = argc == 2 && std::string(argv[1]) == "--mcp";
    if (argc > 1 && !mcp) { std::cerr << "usage: humming_stream_server [--mcp]\n"; return 1; }
    if (!ix::initNetSystem()) { std::cerr << "network initialization failed\n"; return 1; }
    try
    {
        auto capabilities = humming::documentedHummingbirdCapabilities();
        humming::ScoreStream stream("score_stream.db", capabilities);
        UnavailablePlayback playback;
        humming::ScoreCommands commands(stream, capabilities, playback);
        humming::LocalApi api(commands);
        if (!api.start()) { std::cerr << "cannot bind 127.0.0.1:8765\n"; ix::uninitNetSystem(); return 1; }
        if (mcp)
        {
            humming::McpAdapter adapter(commands);
            std::string line;
            while (readLine(std::cin, line))
                if (auto result = adapter.handleLine(line)) std::cout << *result << std::endl;
        }
        else
        {
            std::signal(SIGINT, stopSignal);
            std::signal(SIGTERM, stopSignal);
            while (running) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        api.stop();
    }
    catch (const std::exception& e)
    {
        std::cerr << "server error: " << e.what() << '\n';
        ix::uninitNetSystem();
        return 1;
    }
    ix::uninitNetSystem();
    return 0;
}
