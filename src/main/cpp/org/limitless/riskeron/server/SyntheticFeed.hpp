#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron::server {

/**
 * An endless sequence of input messages: a synthetic portfolio and its scenarios, then changing prices and fills. A
 * message depends only on its index and on what this was made with, so a feed that restarts, or takes over from
 * another, goes on after the messages that are on the log.
 *
 * Underlyings and instruments have ids from 1, the first instruments being the underlyings; accounts from 1001, all
 * below account 1000. The first and every other one after it have a limit of 0: they may not add to their risk.
 * Underlyings are traded on market 1, options and futures on market 2. Both are open, but for a halt of the first
 * underlying on market 1 now and then.
 */
class SyntheticFeed
{
  public:
    /**
     * @param runIntervalMs time between risk runs
     * @throws std::invalid_argument for more underlyings than a ScenarioSet message holds
     */
    SyntheticFeed(const SyntheticSize& size, std::uint64_t seed, std::uint32_t runIntervalMs);

    /** How many messages it takes until there is something to compute. */
    [[nodiscard]] std::uint64_t setupCount() const;

    /** @param baseTimeNs what expiries count from; the same for every message */
    [[nodiscard]] std::vector<char> message(std::uint64_t index, std::int64_t baseTimeNs) const;

    /** Whether message() makes messages of this kind, and nothing else that its sender sends is of it. */
    [[nodiscard]] static bool isOfFeed(std::uint16_t templateId);

    /** A check for an order, whose id is the correlationId. Goes through the instruments and accounts as index rises.
     */
    [[nodiscard]] std::vector<char> tradeCheck(std::uint64_t index, std::uint64_t correlationId) const;

    [[nodiscard]] std::uint32_t accountId(std::uint32_t account) const
    {
        return 1'001 + account;
    }

  private:
    [[nodiscard]] std::vector<char> scenarioSet() const;
    [[nodiscard]] std::vector<char> correlations(std::size_t part) const;
    [[nodiscard]] std::vector<char> accountDefinition(std::uint32_t index) const;
    [[nodiscard]] std::vector<char> marketData(std::uint32_t underlying, double spotFactor) const;
    [[nodiscard]] static std::vector<char> marketState(std::uint32_t marketId,
                                                       std::optional<std::uint32_t> underlyingId, bool isOpen,
                                                       std::int64_t eventTimeNs);
    [[nodiscard]] std::vector<char> futurePrice(std::uint32_t future, double factor) const;
    [[nodiscard]] std::vector<char> fill(std::uint64_t index, std::uint32_t account, std::uint32_t instrument,
                                         std::int64_t quantity) const;

    std::uint64_t m_seed;
    std::uint32_t m_runIntervalMs;
    std::uint32_t m_futureCount;
    SyntheticInputs m_inputs;
    std::vector<double> m_triangle; // the correlations as they are sent
    std::size_t m_correlationParts;
};

} // namespace org::limitless::riskeron::server
