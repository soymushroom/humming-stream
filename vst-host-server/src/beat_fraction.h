#pragma once

#include "score_stream.h"
#include <juce_core/juce_core.h>

#include <algorithm>
#include <string_view>
#include <utility>

namespace humming::detail
{
using Integer = juce::BigInteger;

struct BeatFraction
{
    Integer n;
    Integer d;

    BeatFraction(Integer numerator, Integer denominator) : n(std::move(numerator)), d(std::move(denominator))
    {
        auto gcd = n;
        auto divisor = d;
        gcd.setNegative(false);
        divisor.setNegative(false);
        while (!divisor.isZero())
        {
            auto remainder = gcd % divisor;
            gcd = std::move(divisor);
            divisor = std::move(remainder);
        }
        n /= gcd;
        d /= gcd;
        if (n.getHighestBit() >= 4096 || d.getHighestBit() >= 4096)
            throw ScoreError("PlaybackLimitReached", "beat arithmetic exceeds precision limit");
    }

    static BeatFraction parse(const std::string& value)
    {
        const auto slash = value.find('/');
        if (slash == std::string::npos || value.find('/', slash + 1) != std::string::npos)
            throw ScoreError("InvalidPosition", "invalid fraction");
        auto numerator = std::string_view(value).substr(0, slash);
        const auto denominator = std::string_view(value).substr(slash + 1);
        const bool negative = !numerator.empty() && numerator.front() == '-';
        if (negative) numerator.remove_prefix(1);
        const auto digits = [](std::string_view s) {
            return !s.empty() && s.size() <= maxPositionFractionDigits &&
                   std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
        };
        if (!digits(numerator) || !digits(denominator) ||
            denominator.find_first_not_of('0') == std::string_view::npos ||
            (negative && numerator.find_first_not_of('0') != std::string_view::npos))
            throw ScoreError("InvalidPosition", "invalid fraction");
        Integer n, d;
        n.parseString(juce::String::fromUTF8(numerator.data(), static_cast<int>(numerator.size())), 10);
        d.parseString(juce::String::fromUTF8(denominator.data(), static_cast<int>(denominator.size())), 10);
        return {std::move(n), std::move(d)};
    }
    BeatFraction operator+(const BeatFraction& b) const { return {n * b.d + b.n * d, d * b.d}; }
    BeatFraction operator-(const BeatFraction& b) const { return {n * b.d - b.n * d, d * b.d}; }
    BeatFraction operator*(const BeatFraction& b) const { return {n * b.n, d * b.d}; }
    BeatFraction operator/(const BeatFraction& b) const { return {n * b.d, d * b.n}; }
    bool operator<(const BeatFraction& b) const { return n * b.d < b.n * d; }
    bool operator<=(const BeatFraction& b) const { return n * b.d <= b.n * d; }
    std::string text() const { return n.toString(10).toStdString() + "/" + d.toString(10).toStdString(); }

};
}
