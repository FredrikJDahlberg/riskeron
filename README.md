<p align="center"><img src="doc/riskeron.jpg" width="600" alt="riskeron"/></p>

# riskeron

[![License](https://img.shields.io/badge/license-Apache--2.0-green)](LICENSE)

Portfolio risk for stocks, futures and European options: every position is revalued under thousands of market scenarios,
and each account gets its 99 % value at risk, 97.5 % expected shortfall and Greeks. For equity books there are also historical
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

`PreTradeRisk` reports the risk of one account; `breachOf()` compares it with a limit. It holds the prices it was made
with: make a new one when they have moved. With 10,000 scenarios a check takes about 0.04 ms for a stock and 0.7 ms for
an option, on one core of an Apple M1 Pro. The [risk server](#risk-server) answers such checks too; it does not offer
the other functions of this section yet.

### Futures

A future on a stock or an index has a price of its own, a multiplier and an expiry:

```cpp
const Instrument future{ .type = InstrumentType::Future, .underlying = 0, .expiryYears = 0.1, .multiplier = 100.0,
                         .price = 2'010.0 };
```

It is worth nothing, because its gains are paid out every day, but it has risk and delta: its price moves by the same
share as the underlying's. After its expiry it has neither. The backtest refuses futures, because its history has only
the prices of underlyings.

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

`risk_server` runs beside every member of a seqeron 0.20.0 cluster. Each replica follows the log; the leader's
computes runs and answers.

- **Inputs** are messages of [sbe-risk.xml](src/main/sbe/sbe-risk.xml): instruments, market data, prices of
  futures, a scenario set and fills. While a future that has had no `FuturePrice` is held, there are no runs, as with
  an underlying that has had no market data. A check of such a future is rejected with `NO_PRICE`.
- **Runs:** when inputs have changed and the interval that the scenario set names has passed, every replica notes a
  *cut*: the inputs so far and the cluster's time. The leader computes the newest cut on a thread of its own and
  publishes the run.
- **Live figures:** beside the runs, every replica keeps the figures of all accounts up to date with each message, so
  that a new leader has them at once. Moves of a price of less than 0.05 % are left out until they add up to that, and
  options are valued at a time about 10 s old at most. They are not replicated, and each reply names its time and up to
  which message it has every price.
- **Queries** for an account or the book are answered from the live figures. If those lack something, such as the price
  of a future that the account holds, the answer is of the last run completed before the query, which its `cut` tells.
- **Trade checks** ask what a trade would do to an account's value at risk and expected shortfall. They are answered
  from the live figures too, with every fill and definition sequenced before the check, and with prices that are usually
  a millisecond old at most. The instrument need not be held. If something held cannot be valued, only checks that
  depend on it lack figures. After a change of the scenario set, checks wait until the leader has made its figures. The
  reply gives the figures and a *decision* by the account's [limits and status](#accounts-and-limits); stopping the
  order is up to whoever asked. A check can also [open an order](#open-orders), which later checks then count.
- **Failover:** a run counts once all of it is on the log, and then for every replica. A new leader computes the newest
  cut again if its run is missing, and answers the queries and trade checks that lack a reply. The leaders may have different backends.
- **Without a working GPU** the server uses the CPU, and the run says so.

### Accounts and limits

- **`AccountDefinition`** gives an account its limits of value at risk and expected shortfall, and the account above it,
  such as a customer's or a desk's. An account's limit is of itself and everything below it together, so that one position
  can hedge another. The book can have limits too.
- **`AccountStatusChange`** makes an account and everything below it, or the whole book, `ACTIVE`, `CLOSING_ONLY` (only
  trades that bring a position closer to zero) or `BLOCKED`. It is apart from the definition, so that no change of a
  limit lifts a block. A block is answered at once, without figures.
- **A trade is rejected** if it takes a figure over a limit, or further over it, at any level. One that lowers the risk is
  allowed over the limit too. The reply names the account whose limit or status it was, or the book.
- **An account that is not defined** may not trade: its checks are rejected, though they have figures. Define accounts
  before relying on the decision.
- **Fills always count**, whatever the limits and statuses say. Those are for trade checks alone: a run or a query does
  not tell whether an account is over its limit, or give the figures of accounts together.

In the library, `breachOf()` in `RiskLimits.hpp` is the rule by which a limit is broken.

### How long a check takes

In the server, without the way through the log, with 10,000 scenarios, 50 accounts, about 4,800 positions, options on
100 stocks and limits on the account and its parent, in microseconds on an Apple M1 Pro:

| | No open orders: p50 | p99 | p99.9 | 500 open orders: p50 | p99 | p99.9 |
|---|---|---|---|---|---|---|
| A check, after a new price and a fill | 102 | 118 | 128 | 145 | 164 | 177 |
| A check that opens an order | 109 | 164 | 166 | 113 | 179 | 181 |
| The first check after a run | 81 | 128 | 130 | 90 | 184 | 189 |

Without open orders, a query of an account takes 38/64/122 (p50/p99/p99.9) and one of the book 44/70/96. The first check
that a new leader answers takes 60/91/102.

The figures are kept up to date as the log comes in. New prices are worked out by half of the processor's threads,
several underlyings at a time and the options of one shared out. A check does not wait for that: it uses the prices that
are ready, and `cut` in its reply says up to which message all are in. If an underlying gets several prices meanwhile,
only the newest counts. With a price that moves by 0.2 %, and without open orders:

| | 9 options on the stock: p50 | p99 | p99.9 | 5,000 instruments on one underlying: p50 | p99 | p99.9 |
|---|---|---|---|---|---|---|
| From the price until it counts | 630 | 927 | 1,039 | 59,211 | 66,500 | 66,620 |
| Of that on the log's thread, when it arrives | 6 | 12 | 16 | 617 | 716 | 841 |
| and when it is ready | 87 | 184 | 232 | 253 | 337 | 352 |

Other work on the log's thread:

| | No open orders: p50 | p99 | p99.9 | 500 open orders: p50 | p99 | p99.9 |
|---|---|---|---|---|---|---|
| A fill | 16 | 21 | 60 | 16 | 19 | 23 |
| Taking over a run | 31 | 860 | 870 | 30 | 1,278 | 1,281 |

The first price of an underlying that is held already, and those of futures, are taken in at once. Every 10 s or so the
worker makes the figures anew at the present time, which delays a run that comes meanwhile by about 0.1 s. Trades are
priced in single precision, as `FastCpuBackend` does, whichever backend the leader has.

### Markets

The server has no connection to a market. The client system that has one, such as an order management system with a
gateway, sends a `MarketStateChange` when a market opens, closes or is halted, or when its gateway loses the market.

- **What it does:** the replies to trade checks and queries say what is known of the market. It changes no figure and
  rejects nothing: whether an order may be changed on a closed market is for the client system to decide.
- **`DISCONNECTED`** is not `CLOSED`: the market may be trading while the prices here stand still. A market of which
  nobody has said anything is `UNKNOWN`.
- **Where an instrument is traded** is the `marketId` of its definition. An option can be on another market than its
  stock.
- **A halt of one underlying** is a `MarketStateChange` with its `underlyingId`, for what is traded on it on that
  market. It holds until it is taken back with `OPEN`, also when the market closes and opens meanwhile. Halt it on each
  market where that applies.
- **If the client system stops,** nobody says `DISCONNECTED`. So `marketHeardNs` in the replies tells when the last
  price or state came from the market. For this, `MarketData` names the market that its price is from. On a quiet market
  the same state can be sent again now and then.
- **A query** gets the least open state of all that the account or the book holds, and the time of the market that was
  not heard for the longest.
- **One sender for each market:** the newest message counts. With two gateways to one market, combine what they say
  before sending it.

### Open orders

- **To open an order** give its `TradeCheck` an `orderId` that no other open order has, whoever sent it. If the reply is
  `ACCEPTED`, the order counts against the limits of its account, of those above it and of the book. Two checks at the
  same time do not find the same room. A check without an `orderId` is a question and takes no room.
- **An order ends** when it is filled, by `Fill` messages with its `orderId`, or by `OrderClosed` when it is canceled,
  refused or expires. Orders do not expire here and blocking an account does not close them, so whoever sends orders has
  to close every one that is not filled, also after a crash. To change an order, close it and check the new one.
- **Orders are counted at their worst:** in every scenario, all those that would lose by being filled. One that would gain
  is not counted, because it may never be filled. So an open sale gives no room to buy. As long as what is held is within
  a limit, it stays there whichever of the accepted orders are filled, at the prices of the check. Of parts of orders this
  is certain for the expected shortfall only.
- **Over a limit** an account may trade back if it is what it holds that is over it. If it is only the orders, close some.
- **`CLOSING_ONLY`** counts the open orders too, so that two of them cannot close the same position.

`risk_feed` publishes a synthetic portfolio with moving prices, queries the book, opens and closes orders, and prints what
comes back.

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
