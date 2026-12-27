#pragma once

#include <cstdint>

#include "org/limitless/riskeron/Model.hpp"
#include "org/limitless/riskeron/Scenarios.hpp"

namespace org::limitless::riskeron {

struct SyntheticSize
{
    std::uint32_t underlyings = 10;
    std::uint32_t instruments = 500; // the first ones are the underlyings, the rest options on them and futures
    std::uint32_t accounts = 20;
    std::uint32_t positionsPerAccount = 50;
    std::uint32_t scenarios = 10'000;
    std::uint32_t futures = 0; // how many of the instruments, the last ones, are futures
};

struct SyntheticInputs
{
    Portfolio portfolio;
    Market market;
    ScenarioDefinition scenarios;
};

/** Made-up but plausible inputs for tests, benchmarks and demos. The same size and seed give the same inputs. */
[[nodiscard]] SyntheticInputs syntheticInputs(const SyntheticSize& size, std::uint64_t seed);

} // namespace org::limitless::riskeron
