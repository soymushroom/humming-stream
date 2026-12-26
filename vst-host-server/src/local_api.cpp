#define NOMINMAX
#include "local_api.h"
#include "transport_session.h"
#include "pcm_stream.h"
#include <ixwebsocket/IXHttp.h>
#include <ixwebsocket/IXSocket.h>
#include <string_view>

namespace humming
{
namespace
{
struct ApiConnectionState final : ix::ConnectionState
{
    TransportSession session;
};

char lowerAscii(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool trustedOrigin(const std::string& value)
{
    std::string origin;
    origin.reserve(value.size());
    for (char c : value) origin += lowerAscii(c);
    const auto start = origin.starts_with("http://") ? 7u :
                       origin.starts_with("https://") ? 8u : 0u;
    if (!start) return false;
    const auto colon = origin.find(':', start);
    const auto host = origin.substr(start, colon == std::string::npos ? colon : colon - start);
    if (host != "localhost" && host != "127.0.0.1") return false;
    if (colon == std::string::npos) return true;
    if (colon + 1 == origin.size()) return false;
    unsigned port = 0;
    for (auto i = colon + 1; i < origin.size(); ++i)
    {
        const char c = origin[i];
        if (c < '0' || c > '9') return false;
        const auto digit = static_cast<unsigned>(c - '0');
        if (port > (65535u - digit) / 10u) return false;
        port = port * 10 + digit;
    }
    return true;
}

bool readLine(ix::Socket& socket, const ix::CancellationRequest& cancel,
              std::string& line, size_t& total)
{
    line.clear();
    char c;
    while (line.size() < 8192 && total < 65536 && socket.readByte(&c, cancel))
    {
        ++total;
        if (c == '\n')
        {
            if (line.empty() || line.back() != '\r') return false;
            line.pop_back();
            return true;
        }
        line += c;
    }
    return false;
}

bool headerNameCharacter(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
}
}

class LocalApi::Server final : public ix::WebSocketServer
{
public:
    explicit Server(int port) : ix::WebSocketServer(port, "127.0.0.1") {}
private:
    void handleConnection(std::unique_ptr<ix::Socket> socket,
                          std::shared_ptr<ix::ConnectionState> state) override
    {
        std::atomic<bool> cancelled{false};
        const auto cancel = ix::makeCancellationRequestWithTimeout(getHandshakeTimeoutSecs(), cancelled);
        size_t total = 0;
        std::string line;
        ix::HttpRequestPtr request;
        bool invalidOrigin = false;
        // IXWebSocket's header parser overwrites duplicates, so inspect the
        // bounded request headers before handing the upgrade to the library.
        if (readLine(*socket, cancel, line, total))
        {
            auto [method, uri, version] = ix::Http::parseRequestLine(line);
            ix::WebSocketHttpHeaders headers;
            bool valid = true, seenOrigin = false, complete = false;
            for (size_t count = 0; count < 128 && readLine(*socket, cancel, line, total); ++count)
            {
                if (line.empty()) { complete = true; break; }
                const auto colon = line.find(':');
                if (colon == std::string::npos || colon == 0) { valid = false; break; }
                for (size_t i = 0; i < colon; ++i)
                    if (!headerNameCharacter(static_cast<unsigned char>(line[i]))) valid = false;
                for (size_t i = colon + 1; i < line.size(); ++i)
                {
                    const auto c = static_cast<unsigned char>(line[i]);
                    if ((c < 32 && c != '\t') || c == 127) valid = false;
                }
                if (!valid) break;
                const auto name = line.substr(0, colon);
                auto value = line.substr(colon + 1);
                const auto first = value.find_first_not_of(" \t");
                value = first == std::string::npos ? "" :
                        value.substr(first, value.find_last_not_of(" \t") - first + 1);
                if (ix::WebSocketHttpHeaders::key_compare{}(name, "Origin") == false &&
                    ix::WebSocketHttpHeaders::key_compare{}("Origin", name) == false)
                {
                    if (seenOrigin || !trustedOrigin(value)) invalidOrigin = true;
                    seenOrigin = true;
                }
                headers[name] = value;
            }
            if (valid && complete && !invalidOrigin)
                request = std::make_shared<ix::HttpRequest>(uri, method, version, "", headers);
        }
        if (request)
            handleUpgrade(std::move(socket), state, request);
        else
            socket->writeBytes(invalidOrigin ? "HTTP/1.1 403 Forbidden\r\nConnection: close\r\nContent-Length: 0\r\n\r\n" :
                                              "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", cancel);
        state->setTerminated();
    }
};

LocalApi::LocalApi(ScoreCommands& c, int port, PcmQueue* pcm)
    : commands(c), server(std::make_unique<Server>(port)), pcm_(pcm)
{
    server->disablePerMessageDeflate();
    server->setConnectionStateFactory([] { return std::make_shared<ApiConnectionState>(); });
    server->setOnConnectionCallback([this](std::weak_ptr<ix::WebSocket> weak, std::shared_ptr<ix::ConnectionState> connection) {
      if (auto client = weak.lock()) client->setOnMessageCallback(
          [this, weak, state = std::static_pointer_cast<ApiConnectionState>(connection)](const ix::WebSocketMessagePtr& message) {
        auto client = weak.lock();
        if (!client) return;
        auto& socket = *client;
        if (message->type == ix::WebSocketMessageType::Close)
        {
            std::lock_guard lock(subscriberMutex_);
            if (subscriber_.lock() == client)
            {
                subscriber_.reset();
                if (pcm_) pcm_->subscribe(0);
            }
        }
        if (message->type == ix::WebSocketMessageType::Message && !message->binary)
        {
            state->session.respond([&] {
                // Larger control messages retain the existing bounded JSON parser.
                const auto json = message->str.size() <= 128 ? juce::JSON::parse(message->str) : juce::var{};
                const auto* object = json.getDynamicObject();
                const auto type = object && object->getProperties().size() == 1 ?
                                  json.getProperty("type", {}).toString() : juce::String{};
                if (type == "subscribePcm")
                {
                    bool accepted = false;
                    {
                        std::lock_guard lock(subscriberMutex_);
                        if (pcm_ && subscriber_.expired())
                        {
                            accepted = true;
                            subscriber_ = client;
                            ++generation_;
                            if (!generation_) ++generation_;
                        }
                    }
                    const auto sent = socket.sendText(accepted ?
                        R"({"type":"pcmSubscription","ok":true})" :
                        R"({"type":"pcmSubscription","ok":false})").success;
                    if (accepted)
                    {
                        std::lock_guard lock(subscriberMutex_);
                        if (subscriber_.lock() == client)
                        {
                            if (sent) pcm_->subscribe(generation_);
                            else subscriber_.reset();
                        }
                    }
                    return sent;
                }
                if (type == "pcmStats")
                {
                    const auto stats = pcmTransportStats();
                    return socket.sendText("{\"type\":\"pcmStats\",\"droppedBlocks\":" +
                                    std::to_string(pcm_ ? pcm_->dropped() : 0) +
                                    ",\"backpressureDisconnects\":" + std::to_string(stats.backpressureDisconnects) +
                                    ",\"pendingHighWaterBytes\":" + std::to_string(stats.pendingHighWaterBytes) +
                                    ",\"pendingAtLastDisconnectBytes\":" + std::to_string(stats.pendingAtLastDisconnectBytes) +
                                    ",\"stalledSendTimeouts\":" + std::to_string(stats.stalledSendTimeouts) +
                                    ",\"lastStalledSendMs\":" + std::to_string(stats.lastStalledSendMs) + "}").success;
                }
                const auto response = commands.executeJson(message->str);
                return socket.sendText(juce::JSON::toString(response, true).toStdString()).success;
            }, [&] { socket.close(); });
        }
      });
    });
}
LocalApi::~LocalApi() { stop(); }
LocalApi::PcmTransportStats LocalApi::pcmTransportStats() const noexcept
{
    return {backpressureDisconnects_.load(), pendingHighWaterBytes_.load(),
            pendingAtLastDisconnectBytes_.load(), stalledSendTimeouts_.load(), lastStalledSendMs_.load()};
}
bool LocalApi::start()
{
    if (!server->listenAndStart()) return false;
    stopping_ = false;
    if (pcm_)
    {
        sender_ = std::thread(&LocalApi::sendPcm, this);
        watchdog_ = std::thread(&LocalApi::watchPcm, this);
    }
    return true;
}
void LocalApi::stop()
{
    stopping_ = true;
    std::shared_ptr<ix::WebSocket> client, inFlight;
    {
        std::lock_guard lock(subscriberMutex_);
        client = subscriber_.lock();
        inFlight = inFlight_.lock();
        subscriber_.reset();
    }
    if (client) client->close();
    if (inFlight && inFlight != client) inFlight->close();
    if (watchdog_.joinable()) watchdog_.join();
    if (sender_.joinable()) sender_.join();
    if (pcm_) pcm_->subscribe(0);
    server->stop();
}
void LocalApi::recordPending(std::size_t bytes) noexcept
{
    auto highWater = pendingHighWaterBytes_.load();
    while (highWater < bytes && !pendingHighWaterBytes_.compare_exchange_weak(highWater, bytes)) {}
}
void LocalApi::watchPcm()
{
    while (!stopping_)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::shared_ptr<ix::WebSocket> client;
        std::uint64_t serial = 0, generation = 0;
        std::chrono::steady_clock::time_point started;
        {
            std::lock_guard lock(subscriberMutex_);
            client = inFlight_.lock();
            if (!client || subscriber_.lock() != client) continue;
            serial = inFlightSerial_;
            generation = inFlightGeneration_;
            started = inFlightStarted_;
        }
        if (std::chrono::steady_clock::now() - started < pcmSendStallLimit) continue;
        const auto pending = client->bufferedAmount();
        recordPending(pending);
        if (!pending) continue;
        {
            std::lock_guard lock(subscriberMutex_);
            if (inFlightSerial_ != serial || inFlight_.lock() != client ||
                subscriber_.lock() != client || generation_ != generation) continue;
            subscriber_.reset();
            pcm_->subscribe(0);
            pendingAtLastDisconnectBytes_ = pending;
            lastStalledSendMs_ = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started).count());
            ++stalledSendTimeouts_;
            ++backpressureDisconnects_;
        }
        client->close(1013, "PCM backpressure");
    }
}
void LocalApi::sendPcm()
{
    // A poll sleep or a normal-priority wake-up under CPU load delayed blocks by up to ~45 ms.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    PcmQueue::Block block;
    while (!stopping_)
    {
        const auto seen = pcm_->sequence();
        if (!pcm_->pop(block))
        {
            pcm_->waitForBlock(seen, 5);
            continue;
        }
        std::shared_ptr<ix::WebSocket> client;
        {
            std::lock_guard lock(subscriberMutex_);
            client = subscriber_.lock();
            if (!client) { pcm_->subscribe(0); continue; }
            if (block.generation != generation_) continue;
        }
        const auto disconnect = [&] {
            std::lock_guard lock(subscriberMutex_);
            if (subscriber_.lock() == client && block.generation == generation_)
            {
                subscriber_.reset();
                pcm_->subscribe(0);
            }
        };
        if (client->getReadyState() != ix::ReadyState::Open)
        {
            disconnect();
            continue;
        }
        const auto pending = client->bufferedAmount();
        recordPending(pending);
        if (pending + PcmQueue::bytes + 4 > pcmPendingLimit)
        {
            pendingAtLastDisconnectBytes_ = pending;
            ++backpressureDisconnects_;
            disconnect();
            client->close(1013, "PCM backpressure");
            continue;
        }
        const auto bytes = PcmQueue::encode(block);
        {
            std::lock_guard lock(subscriberMutex_);
            if (subscriber_.lock() != client || block.generation != generation_) continue;
            inFlight_ = client;
            inFlightGeneration_ = generation_;
            ++inFlightSerial_;
            inFlightStarted_ = std::chrono::steady_clock::now();
        }
        const auto sent = client->sendBinary(std::string(bytes.data(), bytes.size())).success;
        {
            std::lock_guard lock(subscriberMutex_);
            inFlight_.reset();
        }
        const auto afterSend = client->bufferedAmount();
        recordPending(afterSend);
        if (!sent)
        {
            disconnect();
            client->close();
        }
    }
}
}
