#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/PreTradeRisk.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"
#if defined(RISKERON_METAL)
#include "org/limitless/riskeron/MetalBackend.hpp"
#endif

using namespace org::limitless::riskeron;

namespace {

struct Timing
{
    double pnl;
    double total;
};

double millisSince(const std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// The medians of a number of runs: of the revaluation alone, and of the whole report.
Timing measure(Backend& backend, const SyntheticInputs& inputs, const ScenarioSet& scenarios, const int runs)
{
    std::vector<double> pnl;
    std::vector<double> total;
    for (int run = 0; run < runs; ++run)
    {
        auto start = std::chrono::steady_clock::now();
        const auto matrix = backend.computePnl(inputs.portfolio, inputs.market, scenarios);
        pnl.push_back(millisSince(start));
        start = std::chrono::steady_clock::now();
        const auto report = computeRisk(backend, inputs.portfolio, inputs.market, scenarios);
        total.push_back(millisSince(start));
    }
    std::ranges::sort(pnl);
    std::ranges::sort(total);
    return { pnl[pnl.size() / 2], total[total.size() / 2] };
}

} // namespace

int main()
{
    std::printf("%11s %9s %9s  %-15s %10s %10s %14s\n", "instruments", "scenarios", "positions", "backend", "pnl ms",
                "report ms", "Mprices/s");
    for (const auto& size :
         { SyntheticSize{ 10, 100, 20, 50, 10'000 }, SyntheticSize{ 50, 1'000, 100, 50, 10'000 },
           SyntheticSize{ 50, 10'000, 100, 200, 10'000 }, SyntheticSize{ 50, 10'000, 100, 200, 100'000 } })
    {
        const auto inputs = syntheticInputs(size, 1);
        const ScenarioSet scenarios(inputs.scenarios);
        std::vector<bool> held(size.instruments);
        for (const auto& position : inputs.portfolio.positions)
        {
            held[position.instrument] = true;
        }
        const auto priced = static_cast<double>(std::ranges::count(held, true)) * size.scenarios;
        const auto show = [&](const char* name, Backend& backend, const int runs) {
            const auto timing = measure(backend, inputs, scenarios, runs);
            std::printf("%11u %9u %9zu  %-15s %10.2f %10.2f %14.0f\n", size.instruments, size.scenarios,
                        inputs.portfolio.positions.size(), name, timing.pnl, timing.total, priced / timing.pnl / 1e3);
            std::fflush(stdout);
        };
        ReferenceBackend reference;
        FastCpuBackend single(1);
        FastCpuBackend parallel;
        // The largest size takes the slow ones too long.
        if (size.scenarios <= 10'000)
        {
            show("reference", reference, 1);
            show("fast, 1 thread", single, 5);
        }
        show("fast, all", parallel, 15);
#if defined(RISKERON_METAL)
        if (MetalBackend::isAvailable())
        {
            MetalBackend metal;
            show("metal", metal, 15);
        }
#endif
    }

    const auto inputs = syntheticInputs({ 50, 1'000, 100, 50, 10'000 }, 1);
    FastCpuBackend backend;
    const PreTradeRisk risk(backend, inputs.portfolio, inputs.market, std::make_shared<ScenarioSet>(inputs.scenarios));
    // The first 50 instruments are the stocks.
    for (const auto& [name, instrument] : { std::pair{ "stock", 0u }, std::pair{ "option", 100u } })
    {
        std::vector<double> times;
        for (std::uint32_t run = 0; run < 1'000; ++run)
        {
            const auto start = std::chrono::steady_clock::now();
            static_cast<void>(risk.check({ run % 100, instrument, 100 }));
            times.push_back(1e3 * millisSince(start));
        }
        std::ranges::sort(times);
        std::printf("pre-trade check, %-6s 10000 scenarios: median %.0f us, p99 %.0f us\n", name, times[500],
                    times[990]);
    }
}
