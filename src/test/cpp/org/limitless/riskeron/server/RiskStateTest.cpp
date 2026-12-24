#include <cmath>
#include <limits>
#include <stdexcept>

#include <gtest/gtest.h>

#include "org/limitless/riskeron/server/RiskState.hpp"

namespace org::limitless::riskeron::server {
namespace {

constexpr std::int64_t SECOND = 1'000'000'000;
constexpr std::int64_t YEAR = 365 * 24 * 3600 * SECOND;
constexpr double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();

ScenarioParameters scenariosOf(const std::uint32_t setId, const std::vector<std::uint32_t>& underlyingIds)
{
    ScenarioParameters parameters;
    parameters.definition.id = setId;
    parameters.definition.seed = 7;
    parameters.definition.count = 1'000;
    parameters.definition.shocks.assign(underlyingIds.size(), { 0.02, 0.05 });
    parameters.underlyingIds = underlyingIds;
    parameters.runIntervalMs = 1'000;
    return parameters;
}

// Underlyings 5 and 3 with a stock on the first and an option on the second; two accounts. The next input is 8.
RiskState smallState()
{
    RiskState state;
    EXPECT_TRUE(state.onInstrument(1, 10, { InstrumentType::Underlying, 5, 0.0, 1.0, 0 }));
    EXPECT_TRUE(state.onInstrument(2, 11, { InstrumentType::Call, 3, 50.0, 100.0, 2 * YEAR }));
    EXPECT_TRUE(state.onMarket(3, 5, { 100.0, 0.2, 0.03, 0.0 }));
    EXPECT_TRUE(state.onMarket(4, 3, { 48.0, 0.3, 0.03, 0.01 }));
    EXPECT_TRUE(state.onFill(5, 1'002, 11, -4));
    EXPECT_TRUE(state.onFill(6, 1'001, 10, 300));
    EXPECT_TRUE(state.onScenarioSet(7, scenariosOf(1, { 5, 3 }), 0));
    return state;
}

RiskRun startOf(const std::int64_t cut)
{
    RiskRun run;
    run.cut = cut;
    run.valuationTimeNs = YEAR;
    run.backend = "test";
    return run;
}

// Sequences a whole run in which every figure is `figure`.
void completeRun(RiskState& state, const std::int64_t cut, const double figure)
{
    const AccountRisk risk{ { figure, figure }, { figure, figure, figure, figure, figure } };
    ASSERT_TRUE(state.onRunStarted(startOf(cut)));
    ASSERT_TRUE(state.onResult(cut, { false, 1'001 }, risk));
    ASSERT_TRUE(state.onResult(cut, { false, 1'002 }, risk));
    ASSERT_TRUE(state.onResult(cut, { true, 0 }, risk));
    ASSERT_TRUE(state.onRunCompleted(cut, 3, false));
}

TEST(RiskState, MakesACutWhenInputsChangedAndTheIntervalHasPassed)
{
    auto state = smallState();
    EXPECT_EQ(state.pendingCut(), nullptr);
    state.onTime(YEAR);
    ASSERT_NE(state.pendingCut(), nullptr);
    EXPECT_EQ(state.pendingCut()->seqNo, 7);
    EXPECT_EQ(state.pendingCut()->valuationTimeNs, YEAR);

    // Nothing new.
    state.onTime(YEAR + 5 * SECOND);
    EXPECT_EQ(state.pendingCut()->valuationTimeNs, YEAR);

    // Something new, but too soon after the last cut; then not.
    ASSERT_TRUE(state.onMarket(8, 5, { 101.0, 0.2, 0.03, 0.0 }));
    state.onTime(YEAR + SECOND / 2);
    EXPECT_EQ(state.pendingCut()->seqNo, 7);
    state.onTime(YEAR + SECOND);
    EXPECT_EQ(state.pendingCut()->seqNo, 8);
}

TEST(RiskState, ACutKeepsItsInputs)
{
    auto state = smallState();
    state.onTime(YEAR);
    ASSERT_TRUE(state.onMarket(8, 5, { 200.0, 0.2, 0.03, 0.0 }));
    EXPECT_EQ(state.pendingCut()->inputs->market.at(5).spot, 100.0);
    EXPECT_EQ(state.inputs().market.at(5).spot, 200.0);
}

TEST(RiskState, WaitsForEverythingThatIsHeld)
{
    RiskState state;
    ASSERT_TRUE(state.onInstrument(1, 10, { InstrumentType::Underlying, 5, 0.0, 1.0, 0 }));
    ASSERT_TRUE(state.onScenarioSet(2, scenariosOf(1, { 5 }), 0));
    state.onTime(YEAR);
    EXPECT_EQ(state.pendingCut(), nullptr) << "nothing is held";
    ASSERT_TRUE(state.onFill(3, 1, 10, 5));
    state.onTime(YEAR);
    EXPECT_EQ(state.pendingCut(), nullptr) << "no market";
    ASSERT_TRUE(state.onMarket(4, 5, { 100.0, 0.2, 0.0, 0.0 }));
    state.onTime(YEAR);
    EXPECT_NE(state.pendingCut(), nullptr);

    ASSERT_TRUE(state.onInstrument(5, 11, { InstrumentType::Underlying, 6, 0.0, 1.0, 0 }));
    ASSERT_TRUE(state.onMarket(6, 6, { 100.0, 0.2, 0.0, 0.0 }));
    ASSERT_TRUE(state.onFill(7, 1, 11, 5));
    state.onTime(2 * YEAR);
    EXPECT_EQ(state.pendingCut()->seqNo, 4) << "no shock for underlying 6";
}

TEST(RiskState, ModelIsInTheOrderOfTheScenarioSet)
{
    auto state = smallState();
    ASSERT_TRUE(state.onFill(8, 1'000, 10, 1));
    ASSERT_TRUE(state.onFill(9, 1'000, 10, -1)); // leaves an account without risk, but known
    const auto model = modelOf(state.inputs(), YEAR);
    EXPECT_EQ(model.accountIds, (std::vector<std::uint32_t>{ 1'000, 1'001, 1'002 }));
    ASSERT_EQ(model.market.size(), 2u);
    EXPECT_EQ(model.market[0].spot, 100.0);
    EXPECT_EQ(model.market[1].spot, 48.0);
    ASSERT_EQ(model.portfolio.positions.size(), 2u);
    const auto& option = model.portfolio.instruments[model.portfolio.positions[1].instrument];
    EXPECT_EQ(option.underlying, 1u);
    EXPECT_DOUBLE_EQ(option.expiryYears, 1.0);
    EXPECT_NO_THROW(validate(model.portfolio, model.market));
}

TEST(RiskState, SkipsUnusableInputs)
{
    auto state = smallState();
    const auto before = state.serialize();
    EXPECT_FALSE(state.onInstrument(8, 12, { InstrumentType::Put, 5, 0.0, 1.0, 0 }));
    EXPECT_FALSE(state.onInstrument(8, 12, { InstrumentType::Put, 5, 1.0, NOT_A_NUMBER, 0 }));
    EXPECT_FALSE(state.onMarket(8, 5, { 0.0, 0.2, 0.0, 0.0 }));
    EXPECT_FALSE(state.onMarket(8, 5, { 1.0, -0.2, 0.0, 0.0 }));
    EXPECT_FALSE(state.onMarket(8, 5, { 1.0, 0.2, NOT_A_NUMBER, 0.0 }));
    EXPECT_FALSE(state.onFill(8, 1'001, 99, 1)) << "not defined";
    EXPECT_FALSE(state.onFill(8, 1'001, 10, std::numeric_limits<std::int64_t>::max())) << "overflow";
    EXPECT_FALSE(state.onScenarioSet(8, scenariosOf(2, {}), 0));
    EXPECT_FALSE(state.onScenarioSet(8, scenariosOf(2, { 5, 5 }), 0));
    EXPECT_FALSE(state.onScenarioSet(8, scenariosOf(2, { 5, 3 }), 5)) << "6 for 4 factors";
    EXPECT_FALSE(state.onCorrelations(8, 1, 0, {}));
    EXPECT_EQ(state.serialize(), before);
}

TEST(RiskState, ScenariosWaitForTheirCorrelations)
{
    auto state = smallState();
    ASSERT_TRUE(state.onScenarioSet(8, scenariosOf(2, { 5, 3 }), 6));
    EXPECT_EQ(state.inputs().scenarios->definition.id, 1u);
    const std::vector<double> first{ 0.1, 0.2, 0.3, 0.4 };
    const std::vector<double> rest{ 0.5, 0.6 };
    EXPECT_FALSE(state.onCorrelations(9, 2, 4, rest)) << "out of order";
    EXPECT_FALSE(state.onCorrelations(9, 3, 0, first)) << "of another set";
    ASSERT_TRUE(state.onCorrelations(9, 2, 0, first));
    EXPECT_FALSE(state.onCorrelations(10, 2, 4, first)) << "too many";
    ASSERT_TRUE(state.onCorrelations(10, 2, 4, rest));
    const auto& definition = state.inputs().scenarios->definition;
    EXPECT_EQ(definition.id, 2u);
    EXPECT_EQ(definition.correlation, (std::vector<double>{ 1.0, 0.1, 0.2, 0.4, //
                                                            0.1, 1.0, 0.3, 0.5, //
                                                            0.2, 0.3, 1.0, 0.6, //
                                                            0.4, 0.5, 0.6, 1.0 }));
}

TEST(RiskState, AdoptsOnlyAWholeRun)
{
    auto state = smallState();
    state.onTime(YEAR);
    const AccountRisk risk{ { 1.0, 1.0 }, {} };

    // One result is missing, as after a failover, and the run starts over.
    ASSERT_TRUE(state.onRunStarted(startOf(7)));
    ASSERT_TRUE(state.onResult(7, { false, 1'001 }, risk));
    EXPECT_FALSE(state.onRunCompleted(7, 3, false));
    EXPECT_EQ(state.lastRun(), nullptr);
    EXPECT_NE(state.pendingCut(), nullptr);

    completeRun(state, 7, 2.0);
    ASSERT_NE(state.lastRun(), nullptr);
    EXPECT_EQ(state.lastRun()->accounts.at(1'001).tail.valueAtRisk99, 2.0);
    EXPECT_EQ(state.pendingCut(), nullptr);

    // The cut has its run.
    EXPECT_FALSE(state.onRunStarted(startOf(7)));
    EXPECT_FALSE(state.onResult(7, { true, 0 }, risk));
    EXPECT_FALSE(state.onRunCompleted(7, 1, false));
    EXPECT_EQ(state.lastRun()->book->tail.valueAtRisk99, 2.0);
}

TEST(RiskState, ACutKeepsItsInputsWhenItHasItsRun)
{
    auto state = smallState();
    state.onTime(YEAR);
    const Cut cut = *state.pendingCut();
    const double spot = cut.inputs->market.at(5).spot;
    completeRun(state, 7, 1.0);
    ASSERT_TRUE(state.onMarket(8, 5, { spot + 1.0, 0.2, 0.03, 0.0 }));
    EXPECT_EQ(cut.inputs->market.at(5).spot, spot);
    EXPECT_EQ(state.inputs().market.at(5).spot, spot + 1.0);
}

TEST(RiskState, AnOlderRunLeavesTheNewestCutPending)
{
    auto state = smallState();
    state.onTime(YEAR);
    ASSERT_TRUE(state.onMarket(8, 5, { 101.0, 0.2, 0.03, 0.0 }));
    state.onTime(YEAR + SECOND);
    completeRun(state, 7, 1.0);
    EXPECT_EQ(state.lastRun()->cut, 7);
    ASSERT_NE(state.pendingCut(), nullptr);
    EXPECT_EQ(state.pendingCut()->seqNo, 8);
}

TEST(RiskState, AFailedRunSettlesTheCutButKeepsTheLastResults)
{
    auto state = smallState();
    state.onTime(YEAR);
    completeRun(state, 7, 1.0);
    ASSERT_TRUE(state.onMarket(8, 5, { 101.0, 0.2, 0.03, 0.0 }));
    state.onTime(2 * YEAR);
    ASSERT_TRUE(state.onRunStarted(startOf(8)));
    state.onRunCompleted(8, 0, true);
    EXPECT_EQ(state.pendingCut(), nullptr);
    EXPECT_EQ(state.lastRun()->cut, 7);
}

TEST(RiskState, AQueryIsAnsweredFromTheRunBeforeIt)
{
    auto state = smallState();
    const Requester requester{ 21, 4, 1 };
    state.onQuery(8, requester, 70, { true, 0 });
    state.onTime(YEAR);
    completeRun(state, 7, 1.0);
    state.onQuery(9, requester, 71, { false, 1'002 });
    state.onQuery(10, requester, 72, { false, 5 });
    ASSERT_TRUE(state.onMarket(11, 5, { 101.0, 0.2, 0.03, 0.0 }));
    state.onTime(2 * YEAR);
    completeRun(state, 11, 2.0);

    const auto& queries = state.openQueries();
    ASSERT_EQ(queries.size(), 3u);
    EXPECT_EQ(queries.at(8).status, AnsweredQuery::Status::NoResult);
    EXPECT_EQ(queries.at(9).status, AnsweredQuery::Status::Ok);
    EXPECT_EQ(queries.at(9).cut, 7);
    EXPECT_EQ(queries.at(9).risk.tail.valueAtRisk99, 1.0);
    EXPECT_EQ(queries.at(10).status, AnsweredQuery::Status::UnknownAccount);

    state.onReply(9);
    state.onReply(9);
    EXPECT_EQ(state.openQueries().size(), 2u);
}

// A state with something in every member, at three stages of the newest cut.
std::vector<RiskState> stages()
{
    std::vector<RiskState> stages;
    auto state = smallState();
    state.onTime(YEAR);
    completeRun(state, 7, 1.0);
    state.onQuery(8, { 21, 4, 1 }, 70, { false, 1'001 });
    state.onCheck(8, { { 21, 4, 1 }, 71, 1'001, 7, -5 });
    EXPECT_TRUE(state.onScenarioSet(9, scenariosOf(2, { 5, 3 }), 6));
    EXPECT_TRUE(state.onCorrelations(10, 2, 0, std::vector{ 0.1, 0.2 }));
    EXPECT_TRUE(state.onMarket(11, 5, { 101.0, 0.2, 0.03, 0.0 }));
    stages.push_back(state); // no cut pending
    state.onTime(2 * YEAR);
    stages.push_back(state); // one that has the present inputs
    EXPECT_TRUE(state.onMarket(12, 5, { 102.0, 0.2, 0.03, 0.0 }));
    EXPECT_TRUE(state.onRunStarted(startOf(11)));
    EXPECT_TRUE(state.onResult(11, { false, 1'001 }, { { 3.0, 4.0 }, {} }));
    stages.push_back(state); // one with inputs of its own, and a run under way
    return stages;
}

TEST(RiskState, SnapshotRestoresTheWholeState)
{
    for (auto& state : stages())
    {
        const auto bytes = state.serialize();
        auto restored = RiskState::deserialize(bytes);
        EXPECT_EQ(restored.serialize(), bytes);

        // And the two go on alike.
        for (RiskState* const one : { &state, &restored })
        {
            EXPECT_TRUE(one->onCorrelations(20, 2, 2, std::vector{ 0.1, 0.1, 0.1, 0.1 }));
            one->onReply(8);
            ASSERT_EQ(one->openChecks().size(), 1u);
            EXPECT_EQ(one->openChecks().at(8).quantity, -5);
            one->onCheckReply(8);
            one->onTime(3 * YEAR);
        }
        EXPECT_EQ(restored.serialize(), state.serialize());
        EXPECT_EQ(restored.pendingCut()->seqNo, 20);
    }
}

TEST(RiskState, ARunUnderWayIsCompletedAfterARestore)
{
    auto restored = RiskState::deserialize(stages().back().serialize());
    ASSERT_TRUE(restored.onResult(11, { true, 0 }, { { 5.0, 6.0 }, {} }));
    ASSERT_TRUE(restored.onRunCompleted(11, 2, false));
    EXPECT_EQ(restored.lastRun()->cut, 11);
    EXPECT_EQ(restored.lastRun()->backend, "test");
    EXPECT_EQ(restored.lastRun()->accounts.at(1'001).tail.valueAtRisk99, 3.0);
    EXPECT_EQ(restored.lastRun()->book->tail.expectedShortfall975, 6.0);
    EXPECT_EQ(restored.pendingCut(), nullptr);
}

TEST(RiskState, RejectsADamagedSnapshot)
{
    const auto bytes = stages().back().serialize();
    for (std::size_t length = 0; length < bytes.size(); ++length)
    {
        EXPECT_THROW((void)RiskState::deserialize(std::span(bytes).first(length)), std::runtime_error) << length;
    }
    auto longer = bytes;
    longer.push_back(0);
    EXPECT_THROW((void)RiskState::deserialize(longer), std::runtime_error);
}

} // namespace
} // namespace org::limitless::riskeron::server
