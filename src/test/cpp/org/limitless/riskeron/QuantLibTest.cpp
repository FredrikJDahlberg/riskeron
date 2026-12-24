#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

#include "org/limitless/riskeron/BlackScholes.hpp"

namespace org::limitless::riskeron {
namespace {

// Reference values written by tools/quantlib_reference.py, so that building the tests does not need QuantLib.
TEST(QuantLib, PricesAndGreeksMatch)
{
    std::ifstream file(RISKERON_TEST_RESOURCES "/quantlib.csv");
    ASSERT_TRUE(file) << "no quantlib.csv: run tools/quantlib_reference.py";
    std::string line;
    int rows = 0;
    while (std::getline(file, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::ranges::replace(line, ',', ' ');
        std::istringstream fields(line);
        std::string type;
        Instrument instrument;
        UnderlyingMarket market;
        Valuation expected;
        fields >> type >> market.spot >> instrument.strike >> instrument.expiryYears >> market.volatility >>
            market.rate >> market.dividendYield >> expected.value >> expected.delta >> expected.gamma >>
            expected.vega >> expected.theta;
        ASSERT_TRUE(fields) << line;
        instrument.type = type == "call" ? InstrumentType::Call : InstrumentType::Put;
        const auto actual = valuate(instrument, market);
        EXPECT_NEAR(actual.value, expected.value, 1e-9) << line;
        EXPECT_NEAR(actual.delta, expected.delta, 1e-9) << line;
        EXPECT_NEAR(actual.gamma, expected.gamma, 1e-9) << line;
        EXPECT_NEAR(actual.vega, expected.vega, 1e-8) << line;
        EXPECT_NEAR(actual.theta, expected.theta, 1e-8) << line;
        ++rows;
    }
    EXPECT_EQ(rows, 270);
}

} // namespace
} // namespace org::limitless::riskeron
