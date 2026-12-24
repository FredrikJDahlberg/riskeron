#include "org/limitless/riskeron/kernel/OptionKernel.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include "org/limitless/riskeron/BlackScholes.hpp"

namespace org::limitless::riskeron {
namespace {

TEST(Kernel, ExpIsAccurate)
{
    double worst = 0.0;
    for (int i = -87'000; i <= 88'000; ++i)
    {
        const float x = static_cast<float>(i) * 1e-3f;
        const double exact = std::exp(static_cast<double>(x));
        worst = std::max(worst, std::abs(pricing::expFloat(x) / exact - 1.0));
    }
    EXPECT_LT(worst, 2.0e-7);
}

// The bound that the function documents, and the error of the tail relative to its size.
TEST(Kernel, NormalCdfIsAccurate)
{
    double worst = 0.0;
    double worstTail = 0.0;
    for (int i = -130'000; i <= 130'000; ++i)
    {
        const float x = static_cast<float>(i) * 1e-4f;
        const double exact = normalCdf(static_cast<double>(x));
        const double error = std::abs(pricing::normalCdfFloat(x) - exact);
        worst = std::max(worst, error);
        if (x < 0.0f && x > -6.0f)
        {
            worstTail = std::max(worstTail, error / exact);
        }
    }
    EXPECT_LT(worst, 2.5e-7);
    EXPECT_LT(worstTail, 1.5e-6);
}

TEST(Kernel, NormalCdfHoldsBeyondItsRange)
{
    EXPECT_EQ(pricing::normalCdfFloat(1.0e9f), 1.0f);
    EXPECT_LT(pricing::normalCdfFloat(-1.0e9f), 1.0e-37f);
    EXPECT_GE(pricing::normalCdfFloat(-1.0e9f), 0.0f);
}

} // namespace
} // namespace org::limitless::riskeron
