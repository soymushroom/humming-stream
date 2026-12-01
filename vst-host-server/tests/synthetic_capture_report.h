#pragma once
#include <cstdint>

struct SyntheticCaptureReport
{
    static constexpr std::uint32_t signature = 0x48534350;
    std::uint32_t magic = signature;
    std::uint32_t overlappingBlocks = 0;
    std::int64_t startNs = 0;
    std::int64_t endNs = 0;
    std::uint32_t messageThread = 0;
};
