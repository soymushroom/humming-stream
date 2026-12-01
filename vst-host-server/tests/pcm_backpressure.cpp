#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include "local_api.h"
#include "pcm_stream.h"
#include "unavailable_playback.h"
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>

using namespace humming;
using Clock = std::chrono::steady_clock;
void require(bool ok, const char* text) { if (!ok) { std::cerr << text << '\n'; std::exit(1); } }

class RawClient
{
public:
    explicit RawClient(int port)
    {
        fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        require(fd != INVALID_SOCKET, "create stalled socket");
        int buffer = 16384;
        require(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer)) == 0,
                "limit receive buffer");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(static_cast<u_short>(port));
        require(connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "connect stalled socket");
        const std::string request = "GET / HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nOrigin: http://localhost\r\n\r\n";
        sendAll(request);
        std::string response;
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (!response.ends_with("\r\n\r\n") && response.size() < 8192)
        {
            char byte;
            require(readExact(&byte, 1, deadline), "read upgrade response");
            response += byte;
        }
        require(response.starts_with("HTTP/1.1 101"), "websocket upgrade");
    }
    ~RawClient() { closesocket(fd); }
    void sendText(const std::string& text)
    {
        require(text.size() < 126, "test command too long");
        std::string frame{static_cast<char>(0x81), static_cast<char>(0x80 | text.size()), 1, 2, 3, 4};
        for (std::size_t i = 0; i < text.size(); ++i)
            frame += static_cast<char>(text[i] ^ frame[2 + i % 4]);
        sendAll(frame);
    }
    bool readFrame(unsigned& opcode, std::string& data, Clock::time_point deadline)
    {
        unsigned char header[2];
        if (!readExact(reinterpret_cast<char*>(header), 2, deadline)) return false;
        require((header[0] & 0x80) != 0 && (header[1] & 0x80) == 0, "unexpected server frame");
        opcode = header[0] & 0x0f;
        std::uint64_t size = header[1] & 0x7f;
        if (size == 126)
        {
            unsigned char length[2];
            if (!readExact(reinterpret_cast<char*>(length), 2, deadline)) return false;
            size = (length[0] << 8) | length[1];
        }
        else require(size != 127, "unexpected frame length");
        require(size <= PcmQueue::bytes, "oversized server frame");
        data.resize(static_cast<std::size_t>(size));
        return readExact(data.data(), data.size(), deadline);
    }
    bool ended() const { return ended_; }
private:
    void sendAll(const std::string& data)
    {
        std::size_t offset = 0;
        while (offset < data.size())
        {
            const auto sent = send(fd, data.data() + offset, static_cast<int>(data.size() - offset), 0);
            require(sent > 0, "send test command");
            offset += static_cast<std::size_t>(sent);
        }
    }
    bool readExact(char* data, std::size_t size, Clock::time_point deadline)
    {
        std::size_t offset = 0;
        while (offset < size)
        {
            const auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now());
            require(left.count() > 0, "stalled socket read timed out");
            timeval timeout{static_cast<long>(left.count() / 1000000),
                            static_cast<long>(left.count() % 1000000)};
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(fd, &readable);
            require(select(0, &readable, nullptr, nullptr, &timeout) > 0, "stalled socket read timed out");
            const auto got = recv(fd, data + offset, static_cast<int>(size - offset), 0);
            if (got == 0 || (got < 0 && WSAGetLastError() == WSAECONNRESET))
            { ended_ = true; return false; }
            require(got > 0, "stalled socket read failed");
            offset += static_cast<std::size_t>(got);
        }
        return true;
    }
    SOCKET fd = INVALID_SOCKET;
    bool ended_ = false;
};

class Client
{
public:
    explicit Client(int port)
    {
        socket.setUrl("ws://127.0.0.1:" + std::to_string(port));
        socket.disableAutomaticReconnection();
        socket.setExtraHeaders({{"Origin", "http://localhost:5173"}});
        socket.setOnMessageCallback([this](const ix::WebSocketMessagePtr& message) {
            std::lock_guard lock(mutex);
            if (message->type == ix::WebSocketMessageType::Open) opened = true;
            if (message->type == ix::WebSocketMessageType::Error)
                error = message->errorInfo.reason;
            if (message->type == ix::WebSocketMessageType::Message)
            {
                if (message->binary) binary = message->str;
                else text = message->str;
            }
            cv.notify_all();
        });
        socket.start();
        std::unique_lock lock(mutex);
        const auto connected = cv.wait_for(lock, std::chrono::seconds(10), [&] { return opened || !error.empty(); });
        if (!opened) std::cerr << "reconnect error: " << error << " signal=" << connected << '\n';
        require(opened, "reconnect");
    }
    ~Client() { socket.stop(); }
    std::string command(const char* request)
    {
        { std::lock_guard lock(mutex); text.clear(); }
        socket.sendText(request);
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, std::chrono::seconds(10), [&] { return !text.empty(); }), "control response");
        return text;
    }
    void subscribe()
    {
        const auto deadline = Clock::now() + std::chrono::seconds(5);
        do
        {
            if (command(R"({"type":"subscribePcm"})").find("\"ok\":true") != std::string::npos) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (Clock::now() < deadline);
        require(false, "resubscribe rejected");
    }
    std::string frame()
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, std::chrono::seconds(10), [&] { return !binary.empty(); }), "resubscribe PCM");
        return binary;
    }
private:
    ix::WebSocket socket;
    std::mutex mutex;
    std::condition_variable cv;
    bool opened = false;
    std::string text, binary;
    std::string error;
};

std::uint64_t position(const std::string& frame)
{
    require(frame.size() == PcmQueue::bytes, "PCM frame size");
    std::uint64_t result = 0;
    for (int i = 0; i < 8; ++i)
        result |= std::uint64_t(static_cast<unsigned char>(frame[i])) << (8 * i);
    return result;
}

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
        RawClient stalled(port);
        stalled.sendText(R"({"type":"subscribePcm"})");
        unsigned opcode = 0;
        std::string frame;
        require(stalled.readFrame(opcode, frame, Clock::now() + std::chrono::seconds(10)) &&
                opcode == 1 && frame.find("\"ok\":true") != std::string::npos, "initial subscribe");

        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> rendered{0};
        std::thread render([&] {
            juce::AudioBuffer<float> audio(2, 512);
            audio.clear();
            while (!stop)
            {
                pcm.rendered(audio);
                ++rendered;
                std::this_thread::sleep_for(std::chrono::microseconds(250));
            }
        });
        require(stalled.readFrame(opcode, frame, Clock::now() + std::chrono::seconds(10)) &&
                opcode == 2, "initial PCM");
        const auto initialPosition = position(frame);
        const auto beforeStall = rendered.load();
        const auto cutoffDeadline = Clock::now() + std::chrono::seconds(30);
        while (server.pcmTransportStats().backpressureDisconnects == 0 && Clock::now() < cutoffDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto stats = server.pcmTransportStats();
        if (!stats.backpressureDisconnects)
            std::cerr << "timeout: rendered=" << rendered.load() << " dropped=" << pcm.dropped()
                      << " highWater=" << stats.pendingHighWaterBytes << '\n';
        require(stats.backpressureDisconnects == 1, "real socket did not reach backpressure cutoff");
        require(stats.stalledSendTimeouts == 1 &&
                stats.lastStalledSendMs >= static_cast<std::uint64_t>(LocalApi::pcmSendStallLimit.count()) &&
                stats.lastStalledSendMs < 5000 && stats.pendingAtLastDisconnectBytes > 0 &&
                stats.pendingAtLastDisconnectBytes <= PcmQueue::bytes + 4 &&
                stats.pendingHighWaterBytes >= stats.pendingAtLastDisconnectBytes &&
                stats.pendingHighWaterBytes <= PcmQueue::bytes + 4 + 128,
                "PCM transport buffer was not bounded");
        require(rendered.load() > beforeStall + 16, "render did not advance while socket stalled");
        require(pcm.dropped() > 0, "stalled sender did not overflow the finite PCM queue");
        const auto atCutoff = rendered.load();
        const auto progressDeadline = Clock::now() + std::chrono::seconds(5);
        while (rendered.load() < atCutoff + 16 && Clock::now() < progressDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(rendered.load() >= atCutoff + 16, "render stopped after cutoff");

        Client fresh(port);
        const auto reported = juce::JSON::parse(fresh.command(R"({"type":"pcmStats"})"));
        require(static_cast<juce::int64>(reported["backpressureDisconnects"]) == 1 &&
                static_cast<juce::int64>(reported["stalledSendTimeouts"]) == 1 &&
                static_cast<juce::int64>(reported["pendingHighWaterBytes"]) >=
                    static_cast<juce::int64>(stats.pendingHighWaterBytes) &&
                static_cast<juce::int64>(reported["pendingHighWaterBytes"]) <=
                    static_cast<juce::int64>(LocalApi::pcmPendingLimit), "PCM transport statistics");
        const auto baseline = rendered.load();
        fresh.subscribe();
        const auto resumedPosition = position(fresh.frame());
        require(resumedPosition > initialPosition && resumedPosition >= baseline * PcmQueue::frames,
                "resubscription replayed or rewound PCM");
        stop = true;
        render.join();

        const auto drainDeadline = Clock::now() + std::chrono::seconds(15);
        std::size_t drained = 0;
        bool close1013 = false;
        while (stalled.readFrame(opcode, frame, drainDeadline))
        {
            drained += frame.size();
            require(drained <= 64 * 1024 * 1024, "unbounded stalled socket output");
            if (opcode == 8)
            {
                require(frame.size() >= 2 &&
                        (static_cast<unsigned char>(frame[0]) << 8 |
                         static_cast<unsigned char>(frame[1])) == 1013, "unexpected close code");
                close1013 = true;
            }
        }
        require(stalled.ended(), "stalled socket did not disconnect");
        std::cout << "pending=" << stats.pendingAtLastDisconnectBytes
                  << " highWater=" << stats.pendingHighWaterBytes
                  << " rendered=" << rendered.load()
                  << " dropped=" << pcm.dropped()
                  << " stallMs=" << stats.lastStalledSendMs
                  << " initial=" << initialPosition << " resumed=" << resumedPosition
                  << " drained=" << drained << " close1013=" << close1013 << '\n';
        server.stop();
    }
    ix::uninitNetSystem();
}
