#ifndef RISKERON_OPTION_KERNEL_HPP
#define RISKERON_OPTION_KERNEL_HPP

/*
 * The single-precision pricing shared by the fast CPU backend and, later, the Metal and CUDA kernels. It must compile
 * as C++, Metal and CUDA alike, so it uses no standard library: each platform names its bit cast, floor and qualifier
 * here. It is branch-free, which lets a C++ compiler vectorize a loop over it.
 */

#if defined(__METAL_VERSION__)
#define RISKERON_KERNEL inline
#define RISKERON_AS_FLOAT(bits) as_type<float>(bits)
#define RISKERON_FLOOR(x) metal::floor(x)
#elif defined(__CUDACC__)
#define RISKERON_KERNEL __host__ __device__ inline
#define RISKERON_AS_FLOAT(bits) __builtin_bit_cast(float, bits)
#define RISKERON_FLOOR(x) floorf(x)
#else
#define RISKERON_KERNEL inline
#define RISKERON_AS_FLOAT(bits) __builtin_bit_cast(float, bits)
#define RISKERON_FLOOR(x) __builtin_floorf(x)
#endif

namespace org {
namespace limitless {
namespace riskeron {
namespace pricing {

/** exp(x) for -87 <= x <= 88, to about one unit in the last place. */
RISKERON_KERNEL float expFloat(const float x)
{
    const float n = RISKERON_FLOOR(x * 1.44269504f + 0.5f);
    // ln 2 in two parts, the first short enough that n times it is exact.
    const float r = (x - n * 0.693359375f) + n * 2.12194440e-4f;
    float p = 1.9841270e-4f;
    p = p * r + 1.3888889e-3f;
    p = p * r + 8.3333333e-3f;
    p = p * r + 4.1666667e-2f;
    p = p * r + 1.6666667e-1f;
    p = p * r + 0.5f;
    p = p * r + 1.0f;
    p = p * r + 1.0f;
    return p * RISKERON_AS_FLOAT(((int)n + 127) << 23);
}

/**
 * The cumulative standard normal distribution. The tail is exp(-x * x / 2) * t * p(t) with t = 1 / (1 + 0.21 |x|); the
 * coefficients come from tools/fit_normal_cdf.py. Beyond 13 standard deviations x counts as 13. The error is at most
 * 2.5e-7, nearly all of it rounding: the fit itself is good to 3e-8.
 */
RISKERON_KERNEL float normalCdfFloat(const float x)
{
    const float magnitude = x < 0.0f ? -x : x;
    const float a = magnitude < 13.0f ? magnitude : 13.0f;
    const float t = 1.0f / (1.0f + 0.21f * a);
    float p = -7.3086040567e-02f;
    p = p * t + 2.9075810534e-01f;
    p = p * t - 3.4562322243e-01f;
    p = p * t + 3.6776919596e-01f;
    p = p * t - 1.0728803965e-01f;
    p = p * t + 1.3092338048e-01f;
    p = p * t + 6.7529155520e-02f;
    p = p * t + 8.5322262828e-02f;
    p = p * t + 8.3695195660e-02f;
    const float tail = expFloat(-0.5f * a * a) * t * p;
    return x < 0.0f ? tail : 1.0f - tail;
}

/** What an option needs that does not change with the scenario. Amounts are in units of the strike. */
struct OptionTerms
{
    float spot;      // discounted by the dividend yield
    float strike;    // discounted by the rate
    float moneyness; // ln(spot / strike) of those two
    float deviation; // volatility * sqrt(time); may be 0, optionValue() sees to that
    float side;      // 1 to price as a call, -1 as a put: the one that is out of the money
    float forward;   // what put-call parity adds per unit of spot return: 1, -1 or 0
    float baseValue; // optionValue() without a shock
};

/**
 * Stands in for no time or no volatility, where the formula divides by zero. An option at the money is then worth 0.4
 * times this instead of nothing, so it is far below the rounding of a price.
 */
#define RISKERON_MINIMUM_DEVIATION 1.0e-8f

/** The value of the side that is out of the money, for a shocked spot and volatility. */
RISKERON_KERNEL float optionValue(const OptionTerms terms, const float spotLogReturn, const float spotReturn,
                                  const float volatilityFactor)
{
    const float shocked = terms.deviation * volatilityFactor;
    const float deviation = shocked > RISKERON_MINIMUM_DEVIATION ? shocked : RISKERON_MINIMUM_DEVIATION;
    const float d1 = (terms.moneyness + spotLogReturn) / deviation + 0.5f * deviation;
    const float d2 = d1 - deviation;
    const float spot = terms.spot + terms.spot * spotReturn;
    return terms.side * (spot * normalCdfFloat(terms.side * d1) - terms.strike * normalCdfFloat(terms.side * d2));
}

/**
 * The change in value under a shock, in units of the strike. An option in the money is priced as its opposite, out of
 * the money, plus a forward whose change is exact: the difference of two large prices would lose its last digits.
 */
RISKERON_KERNEL float optionPnl(const OptionTerms terms, const float spotLogReturn, const float spotReturn,
                                const float volatilityFactor)
{
    const float change = optionValue(terms, spotLogReturn, spotReturn, volatilityFactor) - terms.baseValue;
    return change + terms.forward * terms.spot * spotReturn;
}

} // namespace pricing
} // namespace riskeron
} // namespace limitless
} // namespace org

#endif // RISKERON_OPTION_KERNEL_HPP
