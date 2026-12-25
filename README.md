<p align="center"><img src="doc/riskeron.jpg" width="600" alt="riskeron"/></p>

# riskeron

[![License](https://img.shields.io/badge/license-Apache--2.0-green)](LICENSE)

Portfolio risk for stocks and European options: every position is revalued under thousands of market scenarios, and each account
gets its 99 % value at risk, 97.5 % expected shortfall and Greeks. For equity books there are also historical
scenarios, stress tests, sector and factor exposures, and a pre-trade check. C++20, for Linux and macOS.

It runs on the CPU, or on the GPU of a Mac through Metal. A CUDA backend is planned and not here yet.

The library stands alone. With it comes a [risk server](#risk-server), which keeps the portfolio and the market from
the log of a [seqeron](https://github.com/FredrikJDahlberg/seqeron) cluster and publishes the risk to it.

## Use

```cmake
add_subdirectory(riskeron)
target_link_libraries(app PRIVATE riskeron::riskeron)
```

```cpp
#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"

using namespace org::limitless::riskeron;

const Market market{ { .spot = 100.0, .volatility = 0.25, .rate = 0.03 } };
const Portfolio portfolio{
    .accountCount = 1,
    .instruments = { { .type = InstrumentType::Underlying },
                     { .type = InstrumentType::Put, .strike = 95.0, .expiryYears = 0.25, .multiplier = 100.0 } },
    .positions = { { .account = 0, .instrument = 0, .quantity = 1'000 },
                   { .account = 0, .instrument = 1, .quantity = 10 } },
};
// One day: spot moves by volatility / sqrt(252), volatility by 5 % of itself.
const ScenarioSet scenarios({ .id = 1, .seed = 42, .count = 10'000, .shocks = { { 0.0157, 0.05 } } });

FastCpuBackend backend;
const RiskReport report = computeRisk(backend, portfolio, market, scenarios);
report.accounts[0].tail.valueAtRisk99;
```

`syntheticInputs()` makes up a portfolio, market and scenario definition of any size.

### How sure, and because of what

```cpp
const PnlMatrix pnl = computePnl(backend, portfolio, market, scenarios);
const RiskReport report = summarize(pnl, portfolio, market); // the figures of computeRisk()

// Where the value at risk would lie with endless scenarios, with a confidence of 95 %.
const LossInterval interval = valueAtRiskInterval(pnl.account(0)); // or bookPnl(pnl), for the book

// What each position adds to the account's expected shortfall; negative for a hedge.
const std::vector<double> shares = attributeShortfall(backend, portfolio, market, scenarios, pnl, 0);
```

The shares add up to the expected shortfall. Without the account at the end they are of the whole book's. The interval is
the error of sampling, not of the model. With fewer than 368 scenarios, such as a year of daily returns, it has no upper
bound. The [risk server](#risk-server) offers neither yet.

### Was it right?

A backtest replays history: the value at risk of each day, from what was known then, against what the portfolio made
until the next. Of the days, 1 % should have lost more.

```cpp
// The market of each day, of your own data. Here the scenarios are the moves of the 500 days before.
const std::vector<Market> history = ...;
const BacktestReport report = backtest(backend, portfolio, history, 500, [](const std::span<const Market> past) {
    return pastMoves(past.last(501));
});
report.book.breaches.size();     // to compare with expectedBreaches
report.book.probabilityOfAsMany; // of a right model; small if the risk is understated
report.book.zone;                // green, yellow or red, as the Basel committee has it
```

The portfolio is held as it is, and only the market moves: time decay and trading are left out. With figures of your own
for each day, `backtest(days)` judges those. It takes many days to tell: 250 of them have 2.5 breaches on average, and
none at all once in 12 times. The risk server does not offer it.

### Equities

A stock is an `InstrumentType::Underlying`. These work with any backend, for stocks and options together:

```cpp
// Value at risk from past returns instead of simulated ones: each underlying's days, one underlying after another.
const auto history = ScenarioSet::fromReturns(2, market.size(), dailyReturns);
computeRisk(backend, portfolio, market, history);

// A sector for every underlying, and its loadings on the factors; here beta alone.
const EquityClassification classes{ .sectorCount = 1, .sectors = { 0 }, .factorCount = 1, .loadings = { 1.2 } };
const EquityReport exposure = equityExposures(portfolio, market, classes);
exposure.accounts[0].gross; // also long, short, net, by sector and factor, and concentration

const std::vector tests{ uniformStress("crash", market.size(), { .spotReturn = -0.2, .volatilityFactor = 1.5 }),
                         factorStress("market -10 %", classes, std::vector{ -0.1 }) };
computeStress(backend, portfolio, market, tests).accounts.account(0)[0]; // profit in the crash

// What would buying 500 shares do to the account's risk?
PreTradeRisk preTrade(backend, portfolio, market, std::make_shared<ScenarioSet>(scenarios));
const TradeImpact impact = preTrade.check({ .account = 0, .instrument = 0, .quantity = 500 });
impact.after.valueAtRisk99 - impact.before.valueAtRisk99;
```

`PreTradeRisk` reports the risk and leaves it to the caller to compare it with a limit. It holds the prices it was made
with: make a new one when they have moved. With 10,000 scenarios a check takes about 0.06 ms for a stock and 0.7 ms for
an option, on one core of an Apple M1 Pro. The [risk server](#risk-server) answers such checks too; it does not offer
the other functions of this section yet.

## What it computes

- **Pricing:** Black-Scholes with a continuous dividend yield and one volatility per underlying (no smile).
- **Scenarios:** correlated, lognormal, instantaneous shocks to spot and volatility. Rates and time do not move. A
  scenario set is defined by its seed and parameters, not by its numbers.
- **Given scenarios:** past returns or stress tests, with every position revalued in full. The pre-trade check adds the
  order's profit in each scenario to the account's.
- **Equity exposure:** the money equivalent of what is held in each underlying, options by their delta, netted per
  underlying before it is added up.
- **Risk figures:** with 10,000 scenarios, the 100th largest loss and the mean of the 250 largest. Losses are positive.
- **Confidence interval:** of the value at risk, from the ranks that the binomial distribution gives: the 81st and the
  121st largest loss of 10,000.
- **Attribution:** a position's share of the expected shortfall is its mean loss in the scenarios that the shortfall is
  the mean of. Only those are revalued again.

The figures are estimates from a simple model, for study and engineering, and not for regulatory use.

## Backends

| Backend | Precision | Purpose |
| --- | --- | --- |
| `ReferenceBackend` | double, one thread | The answers the others are checked against |
| `FastCpuBackend` | float, vectorized, all cores | What a GPU has to beat |
| `MetalBackend` | float, on the GPU | macOS only |

The fast CPU backend gives the same result for any number of threads, and the Metal backend for any size of tile. The
value at risk and expected shortfall of both have to be within 0.01 % of the reference. Their last digits differ, so do
not compare results from two backends bit by bit.

`MetalBackend` is built by default on macOS with Clang, `-DRISKERON_METAL=OFF` leaves it out, and the library then needs
no Apple framework. Its shaders are compiled when it is constructed, so Xcode's Metal toolchain is not needed.

Median time of `computeRisk()` with 10,000 scenarios on an Apple M1 Pro (8 performance and 2 efficiency cores), not
counting the making of the scenario set, which can be reused:

| Instruments | Positions | Reference | Fast CPU, 1 thread | Fast CPU, all cores | Metal |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 100 | 1,000 | 64 ms | 5.0 ms | 2.3 ms | 2.0 ms |
| 1,000 | 5,000 | 612 ms | 42 ms | 13.3 ms | 8.8 ms |
| 10,000 | 20,000 | 5,370 ms | 290 ms | 55 ms | 19 ms |

About 5 ms of the last row is spent on the CPU after the revaluation, whichever backend did it.

The fast backend uses 8 floats at a time when built for AVX2, with `-DRISKERON_ARCH=x86-64-v3`, and 4 on ARM.

## Risk server

`risk_server` runs beside every member of a seqeron 0.20.0 cluster. Each replica follows the log; the leader's computes.

- **Inputs** are messages of [sbe-risk.xml](src/main/sbe/sbe-risk.xml): instruments, market data, a scenario set and
  fills.
- **Runs:** when inputs have changed and the interval that the scenario set names has passed, every replica notes a
  *cut*: the inputs so far and the cluster's time. The leader computes the newest cut on a thread of its own and
  publishes the run.
- **Queries** for an account or the book are answered from the last run completed before the query.
- **Trade checks** ask what a trade would do to an account's value at risk and expected shortfall. The leader answers
  with the prices of the newest cut that it has computed, which the reply names, and with every fill sequenced before
  the check. The instrument need not be held. The reply gives the figures; comparing them with a limit, and stopping the
  order, is up to whoever asked. Two checks at once do not count each other's trades: only fills change a position.
- **Failover:** a run counts once all of it is on the log, and then for every replica. A new leader computes the newest
  cut again if its run is missing, and answers the queries and trade checks that lack a reply. The leaders may have different backends.
- **Without a working GPU** the server uses the CPU, and the run says so.

`risk_feed` publishes a synthetic portfolio with moving prices, queries the book, checks trades, and prints what comes back.

```sh
cmake -B cmake-build-release -DCMAKE_BUILD_TYPE=Release -DRISKERON_BUILD_SERVER=ON   # CMake 3.30 or later, and Java
cmake --build cmake-build-release
```

This fetches seqeron and Aeron, and seqeron's build the SBE tool. With a seqeron 0.20.0 distribution, on one member:

```sh
SEQERON_NO_CONSUMERS=1 SEQERON_TOPOLOGY=deploy/topology.xml seqeron/bin/start-cluster.sh

seqeron/bin/start-client-proxy.sh -Dproxy.hostName=risk-server -Dproxy.sourceId=20 -Dproxy.clientId=24 \
    -Dproxy.snapshotDir=/tmp/risk-server
cmake-build-release/risk_server

seqeron/bin/start-client-proxy.sh -Dproxy.hostName=RISK-FEED-A -Dproxy.gatewayName=RISK-FEED-A -Dproxy.sourceId=21 \
    -Dproxy.clientId=25 -Dproxy.snapshotDir=/tmp/risk-feed-a
cmake-build-release/risk_feed
```

Each of the last four runs until it is stopped, so give each a terminal. The settings are environment variables, listed
at the top of [RiskServerMain.cpp](src/main/cpp/org/limitless/riskeron/server/RiskServerMain.cpp) and
[RiskFeedMain.cpp](src/main/cpp/org/limitless/riskeron/server/RiskFeedMain.cpp). Both programs exit with 70 when a
restart is what they need.

`src/test/scripts/cluster_test.py` runs three members with different backends, kills everything on the leader's node
twice, and checks that no cut has two completed runs, that every query and trade check is answered, and that the replicas always had the
same state.

## Build and test

```sh
cmake -B cmake-build-release -DCMAKE_BUILD_TYPE=Release
cmake --build cmake-build-release
ctest --test-dir cmake-build-release
./cmake-build-release/riskeron_benchmark
```

`-DRISKERON_SANITIZE=ON` adds the address and undefined behavior sanitizers. The comparison with QuantLib reads values
written beforehand by `tools/quantlib_reference.py`, so the tests do not need QuantLib.

## License

Copyright 2026 Fredrik Dahlberg

Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file except in compliance with
the License. You may obtain a copy of the License at

https://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software distributed under the License is distributed on
an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the License for the
specific language governing permissions and limitations under the License.

[NOTICE](NOTICE) records the copyright, and §4(d) of the License obliges anyone redistributing riskeron to carry it
forward.
