# Live results

A plan for keeping the risk up to date by what changes, instead of computing everything once per interval. The steps
marked below are built.

## Why

A run revalues every position, also when one price has moved. Trade checks used the prices of the last run, and had to
be prepared for anew with each. When the results are kept and only changed, the work follows what happens, and a check
can use prices of a moment ago.

## How

- **Results** are kept in every scenario: per instrument for one of it, and summed per account, per group of accounts under
  a limit, and for the book. What open orders could lose is summed apart.
- **A price** reprices the instruments of its underlying, together, and moves the sums by the difference. **A fill** or an
  order changes only its account and those above it.
- **Sums are whole numbers** of 0.000001 of the currency, so that taking out is as exact as putting in. No rounding builds
  up, and the order of changes does not matter.
- **Small moves are skipped:** below about 0.05 %, measured from the price last used and not from the last one received.
  Delta lies between 0 and 1, so an option is wrong by no more than about that share of the underlying's price in any
  scenario, however close its expiry. A change of volatility counts as the move of the price that can do as much.
- **Stocks and futures** move in proportion to their price and need no pricing, only another scale. A future has a price
  of its own, so a new spot does not touch it.
- **Options also age,** so they are repriced now and then without a new price.
- **The last price stays good** however old it is. Whether silence is normal follows from the market being open or closed,
  and from the feed being connected, not from the age of a price.
- **A run** stays a full computation. It has to value all options at one time, for which the kept results are no help:
  see [below](#runs).
- **It is not in the cluster's snapshot.** It follows from what is. Followers keep their own, so that a new leader has
  one at once.

## Steps

1. `ScenarioBook`: the kept results, without a limit for small moves. Its test makes a book anew after any changes and
   expects the same to the last digit. **Built.**
2. The limit for small moves, with stocks scaled and not priced. `refresh()` takes in what was left out. **Built.**
   Futures as a type of instrument, with a price of their own; the server has them already. **Built.**
3. Trade checks use it. The worker makes one, and the leader has it follow the log. Every 10 s a new one takes its
   place, because options age. **Built.**
4. Pricing on worker threads, with many options of one underlying shared out. They work out by how much each account's
   sums change, so that the log's thread only adds that, however many options there are. Fills and orders that come
   meanwhile count at the old prices, and are corrected for when the new ones are taken in. **Built.**
5. Queries read it, and followers keep one. **Built.** Runs do not: see [below](#runs).

## Runs

The plan was to make runs of the kept results too. Measured, that is slower, because every option has to be priced at
the run's time and then added up in whole numbers for everyone who has it. p50 in milliseconds, with 10,000 scenarios:

| | 1,000 instruments | 5,000 on one underlying |
|---|---|---|
| Full computation, Metal | 8.4 | 8.9 |
| Full computation, CPU with all cores | 12.3 | 26.6 |
| Kept results at a new time, one thread | 63.3 | 263.1 |
| The same shared by five threads, at best | 13 | 53 |

And a run that is computed on its own is something to check the kept results against.

## Measured

On an Apple M1 Pro with 10,000 scenarios, 1,000 instruments, and 50 accounts under one parent with about 95 positions
each, on one thread, in microseconds:

| Change | p50 | p99 | p99.9 |
|---|---|---|---|
| A fill | 15 | 22 | 61 |
| An order opened or closed | 18 | 27 | 36 |
| A price of a stock with 9 options, taken in at once | 661 | 1,340 | 1,406 |
| The same with a limit of 0.05 %, moves of up to 0.02 % | 0.3 | 836 | 1,235 |

With the limit such a price takes 30 on average, against 682. All options at a new time take 84 ms.

With five worker threads, a price that moves by 0.2 % holds up the log's thread for this long in all, and counts later:

| | Before | Log's thread | Until it counts |
|---|---|---|---|
| A stock with 9 options, p50 | 669 | 93 | 630 |
| p99 | 1,359 | 196 | 927 |
| 5,000 instruments on one underlying, p50 | 272,014 | 870 | 59,211 |
| p99 | 279,181 | 1,053 | 66,500 |
