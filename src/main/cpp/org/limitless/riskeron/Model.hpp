#pragma once

#include <cstdint>
#include <vector>

namespace org::limitless::riskeron {

enum class InstrumentType : std::uint8_t
{
    Underlying,
    Call,
    Put,
    Future
};

[[nodiscard]] constexpr bool isOption(const InstrumentType type)
{
    return type == InstrumentType::Call || type == InstrumentType::Put;
}

/**
 * A European option, the underlying itself (which ignores strike and expiry), or a future on it (which ignores the
 * strike). A future is worth nothing, as its gains are paid out every day. Its price moves by the same share as the
 * underlying's, until it expires.
 */
struct Instrument
{
    InstrumentType type = InstrumentType::Underlying;
    std::uint32_t underlying = 0; // index into Market
    double strike = 0.0;
    double expiryYears = 0.0; // from the valuation time; 0 or less is expired, worth its intrinsic value
    double multiplier = 1.0;
    double price = 0.0; // of a future: its own, which is not quite the spot; others ignore it
};

/** The base market of one underlying. Rates and yields are continuously compounded, per year. */
struct UnderlyingMarket
{
    double spot = 0.0;
    double volatility = 0.0;
    double rate = 0.0;
    double dividendYield = 0.0;
};

/** An account's net position in one instrument. */
struct Position
{
    std::uint32_t account = 0; // 0 to accountCount - 1
    std::uint32_t instrument = 0;
    std::int64_t quantity = 0; // negative is short
};

struct Portfolio
{
    std::uint32_t accountCount = 0;
    std::vector<Instrument> instruments;
    std::vector<Position> positions;
};

using Market = std::vector<UnderlyingMarket>;

/**
 * Checks that every index is in range and every number usable, so that the backends need not.
 *
 * @throws std::invalid_argument naming the first fault found
 */
void validate(const Portfolio& portfolio, const Market& market);

} // namespace org::limitless::riskeron
