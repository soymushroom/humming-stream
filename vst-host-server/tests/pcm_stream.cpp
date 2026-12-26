#include "pcm_stream.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace humming;
void require(bool ok, const char* message)
{
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}
int main()
{
    PcmQueue queue;
    juce::AudioBuffer<float> audio(2, 512);
    audio.clear();
    audio.setSample(0, 0, 1.0f);
    audio.setSample(1, 0, -0.5f);
    queue.rendered(audio);
    queue.subscribe(1);
    queue.rendered(audio);
    std::atomic<bool> inSend{false}, releaseSend{false};
    std::thread blockedSender([&] {
        PcmQueue::Block inFlight;
        require(queue.pop(inFlight) && inFlight.position == 512, "first in-flight block");
        inSend = true;
        while (!releaseSend) std::this_thread::yield();
    });
    while (!inSend) std::this_thread::yield();
    for (int i = 0; i < 1000; ++i) queue.rendered(audio);
    releaseSend = true;
    blockedSender.join();
    require(queue.dropped() == 1000 - PcmQueue::capacity, "overflow drop count");
    PcmQueue::Block block;
    for (std::size_t i = 0; i < PcmQueue::capacity; ++i)
    {
        require(queue.pop(block), "missing queued block");
        require(block.position == (2 + 1000 - PcmQueue::capacity + i) * 512, "latest blocks out of order");
        require(block.generation == 1, "wrong generation");
    }
    require(!queue.pop(block), "unexpected block");
    block.position = 0x0102030405060708ULL;
    auto encoded = PcmQueue::encode(block);
    const unsigned char expected[] = {8,7,6,5,4,3,2,1, 0,0,0x80,0x3f, 0,0,0,0xbf};
    for (std::size_t i = 0; i < sizeof(expected); ++i)
        require(static_cast<unsigned char>(encoded[i]) == expected[i], "incorrect little-endian wire bytes");
    for (std::size_t i = sizeof(expected); i < encoded.size(); ++i)
        require(encoded[i] == 0, "unexpected trailing PCM data");
    queue.subscribe(0);
    queue.rendered(audio);
    require(!queue.pop(block), "inactive subscription queued data");
    queue.subscribe(2);
    queue.rendered(audio);
    require(queue.pop(block) && block.generation == 2 && block.position == 1003 * 512,
            "reconnection rewound sample position");

    const auto waitSeen = queue.sequence();
    std::atomic<long long> wokeAfterMs{-1};
    const auto published = std::chrono::steady_clock::now();
    std::thread waiter([&] {
        queue.waitForBlock(waitSeen, 5000);
        wokeAfterMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - published).count();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    queue.rendered(audio);
    waiter.join();
    require(wokeAfterMs >= 0 && wokeAfterMs < 2000, "publishing a block did not wake the sender");
    queue.waitForBlock(waitSeen, 5000);
    PcmQueue concurrent;
    concurrent.subscribe(3);
    std::atomic<bool> done{false};
    std::thread producer([&] {
        juce::AudioBuffer<float> data(2, 512);
        data.clear();
        for (int i = 0; i < 10000; ++i)
        {
            data.setSample(0, 0, static_cast<float>(i));
            data.setSample(1, 0, -static_cast<float>(i));
            concurrent.rendered(data);
        }
        done = true;
    });
    bool seen = false;
    std::uint64_t last = 0;
    for (;;)
    {
        if (!concurrent.pop(block))
        {
            if (!done) { std::this_thread::yield(); continue; }
            if (!concurrent.pop(block)) break;
        }
        if (seen && block.position <= last)
            std::cerr << "previous=" << last << " next=" << block.position << '\n';
        require(!seen || block.position > last, "concurrent blocks out of order");
        require(block.samples[0] == static_cast<float>(block.position / 512) &&
                block.samples[1] == -block.samples[0], "concurrent PCM corruption");
        seen = true;
        last = block.position;
    }
    producer.join();
    require(seen, "concurrent consumer received no blocks");
}
