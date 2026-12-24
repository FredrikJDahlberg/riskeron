#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "org/limitless/riskeron/PreTradeRisk.hpp"
#include "org/limitless/riskeron/server/RiskState.hpp"

namespace org::limitless::riskeron::server {

/**
 * Answers trade checks with the prices and scenarios of a cut, and the positions of the moment: what an account has
 * traded since the cut is added when it is asked for. Not thread-safe.
 */
class TradeChecker
{
  public:
    /** @param pnl of the model's accounts, in the scenarios */
    TradeChecker(const Cut& cut, RiskModel model, std::shared_ptr<const ScenarioSet> scenarios, PnlMatrix pnl);

    /**
     * @param inputs the present ones, of which the positions count
     * @return nothing if the instrument, or one that the account has traded, is not in the cut as it is defined now
     */
    [[nodiscard]] std::optional<TradeImpact> check(std::uint32_t accountId, std::uint32_t instrumentId,
                                                   std::int64_t quantity, const RiskInputs& inputs);

    [[nodiscard]] std::int64_t cut() const
    {
        return m_cut.seqNo;
    }

    [[nodiscard]] std::int64_t valuationTimeNs() const
    {
        return m_cut.valuationTimeNs;
    }

  private:
    struct Account
    {
        std::vector<double> pnl;                         // in every scenario
        std::map<std::uint32_t, std::int64_t> positions; // that pnl is of
        TailRisk tail;
    };

    Account& account(std::uint32_t accountId);
    [[nodiscard]] std::optional<Instrument> instrument(std::uint32_t instrumentId, const RiskInputs& inputs) const;

    Cut m_cut;
    RiskModel m_model;
    std::shared_ptr<const ScenarioSet> m_scenarios;
    PnlMatrix m_pnl;
    std::map<std::uint32_t, std::uint32_t> m_underlyings; // index in the market, by id
    std::map<std::uint32_t, Account> m_accounts;          // those asked for
};

} // namespace org::limitless::riskeron::server
