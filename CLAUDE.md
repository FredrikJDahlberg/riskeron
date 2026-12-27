# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository. See
[README.md](README.md) for what riskeron does and how to build it.

- The library (`riskeron`) and `riskeron_server_core` must not depend on seqeron or Aeron. Only `RiskServerMain.cpp`,
  `RiskFeedMain.cpp` and `Hosting.hpp` include it; they are built with `-DRISKERON_BUILD_SERVER=ON`.
- phixeron depends on riskeron, never the reverse.
- `ReferenceBackend` and `BlackScholes` are what everything else is checked against. Keep them plain, in double
  precision, and free of code shared with the other backends.
- `kernel/OptionKernel.hpp` is also compiled as Metal, and later as CUDA: no standard library, no branches, `float` only,
  and no name that Metal reserves (such as `kernel`).
  Measure accuracy (`KernelTest`, `BackendTest`) and check that `priceWholeBlock` is still vectorized after changing it
  (`-Rpass=loop-vectorize` with Clang).
- `metal/RiskKernels.metal` is embedded by `cmake/EmbedMetal.cmake` behind that header and compiled at run time, so its
  errors show only when a `MetalBackend` is made. The structs in it and in `MetalBackend.mm` must stay the same.
- `detail/PriceBlock.cpp` has the loop that `FastCpuBackend` and `ScenarioPricer` share. Their results have to be equal
  to the last digit.
- A future's value is always 0, so its profit cannot be taken from two values. Take it from its price and the return of
  the underlying (`ReferenceBackend`). Whatever compares values has to refuse futures, as `backtest` does.
- A backend prices the unshocked option with the function and processor that price the shocks, or no shock would not be
  exactly no P&L.
- New single-precision backends join the parameters of `SinglePrecisionBackend` in `BackendTest`.
- The coefficients in `normalCdfFloat` come from `tools/fit_normal_cdf.py`. Do not edit them by hand.
- Do not turn on `-ffast-math`. The fast backend's result must not depend on the number of threads.
- Test tolerances state where they come from. When one fails, find the cause before changing it.
- `src/test/resources/quantlib.csv` is written by `tools/quantlib_reference.py`. Never write it any other way.
- Benchmark only release builds, with nothing else running.

## Risk server

- `RiskState` is what all replicas hold alike. It may depend on nothing but the log: no clock, no node, no setting, no
  figure that was not sequenced, no order of a hash map. What the leader has sent or computed belongs in `RiskServer`.
- A new member of `RiskState` goes into `serialize()` and `deserialize()`, with a higher `RiskServer::SNAPSHOT_FORMAT`.
  Test it by going on from a restored state, not only by comparing bytes, which miss what neither side writes.
- The leader sends only what follows from `RiskState`, and forgets what it sent in `onLeadershipChanged`, because seqeron
  resends nothing for an application (its rule A-10).
- The state holds a trade check only until its reply is sequenced; the answer is the leader's, from its `TradeChecker`.
  That one lives for a term: a new leader computes a cut for the checks alone (`Cut::isForChecks`), never published, and
  only while no cut waits for its run.
- `Accounts` (limits, parents, statuses) is part of `RiskState` but not of `RiskInputs`: it changes no figure, so it makes
  no cut due. A trade check is decided by what it says when the leader replies.
- `OpenOrders` is part of `RiskState` too, and not of `RiskInputs`. An order is opened by the sequenced reply that accepts
  its check, not by the leader's decision. Until then the leader counts it itself (`RiskServer::updatedOrders`).
- An open order is only ever counted as a loss (`TradeChecker::worstOf`). Adding up orders as if all were filled would let
  one hide another; `EveryCombinationOfFillsKeepsTheLimits` checks it.
- `RiskState::canBeValued()` is a kept answer, so that a check does not look through every position. It is not in the
  snapshot. Whatever changes `RiskInputs` in a way that can affect it has to update it;
  `KnowsWhetherItsInputsCanBeValued` compares it with a fresh one.
- `TradeChecker` prices each instrument once (`unitOf`) and scales that for every quantity. Do not price a quantity
  directly anywhere: the last digits would differ, and a limit that is reached exactly would hold or not by chance.
- `TradeChecker` keeps the summed profits of the accounts under a limit. It has to be told of every fill (`onFill`), and
  of every definition of an account or an instrument (`forgetGroups`).
- The worker prepares a `TradeChecker` (`prepare`) from the cut and a copy of the accounts and orders. `RiskServer::adopt`
  makes up for what was sequenced since: fills, definitions of instruments and of accounts. Whatever else a group comes to
  depend on has to be made up for there too, also after a failover and a restore;
  `WhatChangesWhileTheWorkerComputesCounts` checks it.
- `ScenarioBook` is the first step of [docs/live-results.md](docs/live-results.md); the server does not use it yet. Its
  sums are whole numbers and have to stay exact: `EqualsABookMadeAnewAfterAnyChanges` compares them to the last digit.
  What an account holds itself and what it holds with those below it are two sums (`Holder::Kind`).
- A future's price is in `RiskInputs::futurePrices` and not in `ListedInstrument`, or every price would count as a
  definition. A future that becomes one of another underlying loses it, in `RiskState` and in `ScenarioBook` alike.
- Whatever changes `RiskInputs` goes through `RiskState::change()`, which copies them once a cut has them: the worker and
  the `TradeChecker` still read a cut's inputs after its run is complete.
- The log has messages of earlier versions. When a message gets a new field, give `Decoder::requiredBlockLength` its
  length from before, or old ones are skipped.
- After changing `sbe-risk.xml` run `tools/generate_codecs.sh` and commit the codecs. Do not name a field `offset`, which
  every generated codec has already.
- After changing the server run `src/test/scripts/cluster_test.py` too (under a minute). The seqeron jar must be of the
  release that `CMakeLists.txt` names.
