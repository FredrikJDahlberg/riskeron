#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "org/limitless/riskeron/Backend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"

namespace org::limitless::riskeron {

/** Adds the profit of a position in every scenario, in double precision. The inputs have passed validate(). */
void addPnl(std::span<double> pnl, const Instrument& instrument, double quantity, const Market& market,
            const ScenarioSet& scenarios);

/** What a trade does to its account. */
struct TradeImpact
{
    TailRisk before;
    TailRisk after;
    Exposure trade; // of the trade alone; exposures add up
};

/**
 * Answers "what would this order do to my risk" without revaluing the portfolio: it keeps the profit of every account
 * in every scenario, and prices only the order. An order is judged as if filled in full at the market it was made with.
 *
 * check() may be called from several threads at once, but not during apply().
 */
class PreTradeRisk
{
  public:
    /**
     * @param backend   revalues the portfolio, here only
     * @param scenarios not null
     * @throws std::invalid_argument for unusable inputs
     */
    PreTradeRisk(Backend& backend, Portfolio portfolio, Market market, std::shared_ptr<const ScenarioSet> scenarios);

    /**
     * @param trade the quantity is the change, negative for a sale
     * @throws std::invalid_argument for an unknown account or instrument
     */
    [[nodiscard]] TradeImpact check(const Position& trade) const;

    /** Takes a trade into the portfolio, so that later checks count it. Throws as check() does. */
    void apply(const Position& trade);

  private:
    // The account's profit in every scenario once it has the trade.
    [[nodiscard]] std::vector<double> pnlWith(const Position& trade) const;

    Portfolio m_portfolio; // without its positions, which are in m_pnl
    Market m_market;
    std::shared_ptr<const ScenarioSet> m_scenarios;
    PnlMatrix m_pnl;
    std::vector<TailRisk> m_tails; // one per account
};

} // namespace org::limitless::riskeron
