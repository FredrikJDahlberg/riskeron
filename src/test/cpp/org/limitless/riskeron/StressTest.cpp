#include "org/limitless/riskeron/Stress.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"

namespace org::limitless::riskeron {
namespace {

const Market MARKET{ { 100.0, 0.3, 0.0, 0.0 }, { 50.0, 0.2, 0.0, 0.0 } };
const EquityClassification CLASSES{ 2, { 0, 1 }, 1, { 2.0, 0.5 } };

TEST(Stress, RevaluesStocksAndOptions)
{
    const Instrument put{ InstrumentType::Put, 0, 95.0, 0.25, 100.0 };
    const Portfolio portfolio{ 2,
                               { { InstrumentType::Underlying, 0 }, { InstrumentType::Underlying, 1 }, put },
                               { { 0, 0, 10 }, { 0, 1, -20 }, { 1, 2, 3 } } };
    ReferenceBackend backend;
    const std::vector tests{ uniformStress("crash", 2, { -0.2, 1.5 }),
                             sectorStress("rotation", CLASSES, std::vector<StressShock>{ { 0.1 }, { -0.1 } }) };
    const auto report = computeStress(backend, portfolio, MARKET, tests);
    EXPECT_EQ(report.names, (std::vector<std::string>{ "crash", "rotation" }));
    EXPECT_NEAR(report.accounts.account(0)[0], -200.0 + 200.0, 1e-9);
    EXPECT_NEAR(report.accounts.account(0)[1], 100.0 + 100.0, 1e-9);
    const double expected = 300.0 * (price(put, { 80.0, 0.45, 0.0, 0.0 }) - price(put, MARKET[0]));
    EXPECT_NEAR(report.accounts.account(1)[0], expected, 1e-9);
    EXPECT_NEAR(report.book[0], expected, 1e-9);
    EXPECT_NEAR(report.book[1], 200.0 + report.accounts.account(1)[1], 1e-9);
}

TEST(Stress, ScalesFactorsInLogReturns)
{
    const auto test = factorStress("market", CLASSES, std::vector{ -0.6 }, 2.0);
    EXPECT_NEAR(test.shocks[0].spotReturn, 0.4 * 0.4 - 1.0, 1e-12);
    EXPECT_NEAR(test.shocks[1].spotReturn, std::sqrt(0.4) - 1.0, 1e-12);
    EXPECT_EQ(test.shocks[1].volatilityFactor, 2.0);
}

TEST(Stress, RejectsBadTests)
{
    const Portfolio portfolio{ 1, { { InstrumentType::Underlying, 0 } }, { { 0, 0, 1 } } };
    ReferenceBackend backend;
    const auto run = [&](const std::vector<StressTest>& tests) {
        static_cast<void>(computeStress(backend, portfolio, MARKET, tests));
    };
    EXPECT_THROW(run({}), std::invalid_argument);
    EXPECT_THROW(run({ uniformStress("one short", 1, { -0.1 }) }), std::invalid_argument);
    EXPECT_THROW(run({ uniformStress("all gone", 2, { -1.0 }) }), std::invalid_argument);
    EXPECT_THROW(run({ uniformStress("no such volatility", 2, { -0.1, -1.0 }) }), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(sectorStress("", CLASSES, std::vector<StressShock>{ {} })), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(factorStress("", CLASSES, std::vector{ 0.1, 0.1 })), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(factorStress("", CLASSES, std::vector{ -1.0 })), std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
