#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

namespace org::limitless::riskeron {

/**
 * Philox4x32-10, the counter-based generator of Salmon et al., "Parallel random numbers: as easy as 1, 2, 3" (2011).
 * Any block can be drawn on its own, so the numbers do not depend on the order or the threads that draw them.
 */
inline std::array<std::uint32_t, 4> philox(std::array<std::uint32_t, 4> counter, std::array<std::uint32_t, 2> key)
{
    for (int round = 0; round < 10; ++round)
    {
        const std::uint64_t first = std::uint64_t{ 0xD2511F53 } * counter[0];
        const std::uint64_t second = std::uint64_t{ 0xCD9E8D57 } * counter[2];
        counter = { static_cast<std::uint32_t>(second >> 32) ^ counter[1] ^ key[0], static_cast<std::uint32_t>(second),
                    static_cast<std::uint32_t>(first >> 32) ^ counter[3] ^ key[1], static_cast<std::uint32_t>(first) };
        key[0] += 0x9E3779B9;
        key[1] += 0xBB67AE85;
    }
    return counter;
}

/** Two independent standard normal numbers for a stream and an index, by the Box-Muller transform. */
inline std::pair<double, double> normalPair(const std::uint64_t seed, const std::uint32_t stream,
                                            const std::uint64_t index)
{
    const auto bits = philox({ static_cast<std::uint32_t>(index), static_cast<std::uint32_t>(index >> 32), stream, 0 },
                             { static_cast<std::uint32_t>(seed), static_cast<std::uint32_t>(seed >> 32) });
    // 52 bits, offset by half a step so that neither end of (0, 1) is reached.
    const auto uniform = [](const std::uint32_t low, const std::uint32_t high) {
        const std::uint64_t mantissa = ((std::uint64_t{ high } << 32) | low) >> 12;
        return (static_cast<double>(mantissa) + 0.5) * 0x1p-52;
    };
    const double radius = std::sqrt(-2.0 * std::log(uniform(bits[0], bits[1])));
    const double angle = 2.0 * std::numbers::pi * uniform(bits[2], bits[3]);
    return { radius * std::cos(angle), radius * std::sin(angle) };
}

} // namespace org::limitless::riskeron
