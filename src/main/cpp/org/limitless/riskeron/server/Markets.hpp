#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <utility>

namespace org::limitless::riskeron::server {

/** From the most open to the least. */
enum class MarketState : std::uint8_t
{
    Open,
    Unknown, // nobody has said
    Halted,
    Closed,
    Disconnected // the client system has lost the market, which may be trading
};

/** What is known of the market of an instrument. */
struct MarketStatus
{
    MarketState state = MarketState::Unknown;
    std::optional<std::int64_t> sinceNs; // by the market's clock, as the client system gave it
    std::optional<std::int64_t> heardNs; // cluster time of the last message from the market, a price or a state

    bool operator==(const MarketStatus&) const = default;
};

/**
 * The states of the markets, as the client system that is connected to them says. They change no figure and forbid no
 * trade: they are passed on with the replies.
 */
class Markets
{
  public:
    struct Market
    {
        MarketState state = MarketState::Unknown;
        std::optional<std::int64_t> sinceNs;
        std::int64_t heardNs = 0;

        bool operator==(const Market&) const = default;
    };

    /** Of a market and an underlying. */
    using Part = std::pair<std::uint32_t, std::uint32_t>;

    struct PartState
    {
        MarketState state = MarketState::Halted;
        std::int64_t sinceNs = 0;

        bool operator==(const PartState&) const = default;
    };

    /** @param marketId where the instrument is traded, or nothing if that is not known */
    void list(std::uint32_t instrumentId, std::optional<std::uint32_t> marketId);

    /** Of the whole market. Leaves the states of single underlyings as they are. */
    void setState(std::uint32_t marketId, MarketState state, std::int64_t sinceNs, std::int64_t clusterTimeNs);

    /** Of what is traded there on one underlying. Open takes back what was said of it before. */
    void setState(const Part& part, MarketState state, std::int64_t sinceNs, std::int64_t clusterTimeNs);

    /** A price came from the market. */
    void hear(std::uint32_t marketId, std::int64_t clusterTimeNs);

    [[nodiscard]] std::optional<std::uint32_t> marketOf(std::uint32_t instrumentId) const;

    /** Of the market or of the underlying there, whichever is less open. */
    [[nodiscard]] MarketStatus statusOf(const Part& part) const;

    /** Of an instrument. */
    [[nodiscard]] MarketStatus statusOf(std::uint32_t instrumentId, std::uint32_t underlyingId) const;

    [[nodiscard]] const std::map<std::uint32_t, std::uint32_t>& listings() const
    {
        return m_marketOf;
    }

    [[nodiscard]] const std::map<std::uint32_t, Market>& markets() const
    {
        return m_markets;
    }

    /** Those that are not open. */
    [[nodiscard]] const std::map<Part, PartState>& parts() const
    {
        return m_parts;
    }

    /** For a snapshot. */
    static Markets of(std::map<std::uint32_t, std::uint32_t> listings, std::map<std::uint32_t, Market> markets,
                      std::map<Part, PartState> parts);

  private:
    std::map<std::uint32_t, std::uint32_t> m_marketOf; // by instrument
    std::map<std::uint32_t, Market> m_markets;
    std::map<Part, PartState> m_parts;
};

} // namespace org::limitless::riskeron::server
