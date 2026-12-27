#include "org/limitless/riskeron/server/RiskState.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <type_traits>

namespace org::limitless::riskeron::server {

namespace {

constexpr double NANOS_PER_YEAR = 365.0 * 24 * 3600 * 1e9;

bool isPositive(const double value)
{
    return std::isfinite(value) && value > 0.0;
}

bool isNotNegative(const double value)
{
    return std::isfinite(value) && value >= 0.0;
}

// Numbers as their bytes, lowest first, whatever the processor.
class Writer
{
  public:
    template<typename Number>
        requires std::is_arithmetic_v<Number>
    void put(const Number value)
    {
        if constexpr (std::is_same_v<Number, double>)
        {
            put(std::bit_cast<std::uint64_t>(value));
        }
        else
        {
            auto bits = static_cast<std::uint64_t>(value);
            for (std::size_t i = 0; i < sizeof(Number); ++i)
            {
                m_bytes.push_back(static_cast<std::uint8_t>(bits));
                bits >>= 8;
            }
        }
    }

    void put(const std::string& text)
    {
        putCount(text.size());
        m_bytes.insert(m_bytes.end(), text.begin(), text.end());
    }

    void put(const std::vector<double>& values)
    {
        putCount(values.size());
        for (const double value : values)
        {
            put(value);
        }
    }

    void put(const std::optional<double>& value)
    {
        put(value.has_value());
        if (value)
        {
            put(*value);
        }
    }

    void put(const AccountRisk& risk)
    {
        for (const double value : { risk.tail.valueAtRisk99, risk.tail.expectedShortfall975, risk.exposure.value,
                                    risk.exposure.delta, risk.exposure.gamma, risk.exposure.vega, risk.exposure.theta })
        {
            put(value);
        }
    }

    void putCount(const std::size_t count)
    {
        put(static_cast<std::uint32_t>(count));
    }

    std::vector<std::uint8_t> take()
    {
        return std::move(m_bytes);
    }

  private:
    std::vector<std::uint8_t> m_bytes;
};

class Reader
{
  public:
    explicit Reader(const std::span<const std::uint8_t> bytes) : m_bytes(bytes)
    {}

    template<typename Number>
    Number get()
    {
        if constexpr (std::is_same_v<Number, double>)
        {
            return std::bit_cast<double>(get<std::uint64_t>());
        }
        else
        {
            const auto source = take(sizeof(Number));
            std::uint64_t bits = 0;
            for (std::size_t i = 0; i < sizeof(Number); ++i)
            {
                bits |= std::uint64_t{ source[i] } << (8 * i);
            }
            return static_cast<Number>(bits);
        }
    }

    template<typename Number>
    void get(Number& value)
    {
        value = get<Number>();
    }

    std::string text()
    {
        const auto source = take(count(1));
        return { source.begin(), source.end() };
    }

    std::optional<double> optionalDouble()
    {
        return get<bool>() ? std::optional(get<double>()) : std::nullopt;
    }

    std::vector<double> doubles()
    {
        std::vector<double> values(count(sizeof(double)));
        for (double& value : values)
        {
            get(value);
        }
        return values;
    }

    AccountRisk risk()
    {
        AccountRisk risk;
        for (double* const value :
             { &risk.tail.valueAtRisk99, &risk.tail.expectedShortfall975, &risk.exposure.value, &risk.exposure.delta,
               &risk.exposure.gamma, &risk.exposure.vega, &risk.exposure.theta })
        {
            get(*value);
        }
        return risk;
    }

    // A number of elements, each of at least elementSize bytes, so that a bad one cannot ask for much memory.
    std::size_t count(const std::size_t elementSize)
    {
        const std::size_t count = get<std::uint32_t>();
        if (count > (m_bytes.size() - m_position) / elementSize)
        {
            throw std::runtime_error("bad snapshot: a count exceeds its size");
        }
        return count;
    }

    [[nodiscard]] bool atEnd() const
    {
        return m_position == m_bytes.size();
    }

  private:
    std::span<const std::uint8_t> take(const std::size_t length)
    {
        if (length > m_bytes.size() - m_position)
        {
            throw std::runtime_error("bad snapshot: too short");
        }
        const auto taken = m_bytes.subspan(m_position, length);
        m_position += length;
        return taken;
    }

    std::span<const std::uint8_t> m_bytes;
    std::size_t m_position = 0;
};

void write(Writer& out, const ScenarioParameters& parameters)
{
    out.put(parameters.definition.id);
    out.put(parameters.definition.seed);
    out.put(parameters.definition.count);
    out.put(parameters.runIntervalMs);
    out.putCount(parameters.underlyingIds.size());
    for (std::size_t i = 0; i < parameters.underlyingIds.size(); ++i)
    {
        out.put(parameters.underlyingIds[i]);
        out.put(parameters.definition.shocks[i].spot);
        out.put(parameters.definition.shocks[i].volatility);
    }
    out.put(parameters.definition.correlation);
}

ScenarioParameters readScenarios(Reader& in)
{
    ScenarioParameters parameters;
    in.get(parameters.definition.id);
    in.get(parameters.definition.seed);
    in.get(parameters.definition.count);
    in.get(parameters.runIntervalMs);
    for (std::size_t left = in.count(20); left > 0; --left)
    {
        parameters.underlyingIds.push_back(in.get<std::uint32_t>());
        ShockVolatility shock;
        in.get(shock.spot);
        in.get(shock.volatility);
        parameters.definition.shocks.push_back(shock);
    }
    parameters.definition.correlation = in.doubles();
    return parameters;
}

void write(Writer& out, const RiskInputs& inputs)
{
    out.putCount(inputs.instruments.size());
    for (const auto& [id, instrument] : inputs.instruments)
    {
        out.put(id);
        out.put(static_cast<std::uint8_t>(instrument.type));
        out.put(instrument.underlyingId);
        out.put(instrument.strike);
        out.put(instrument.multiplier);
        out.put(instrument.expiryNs);
    }
    out.putCount(inputs.market.size());
    for (const auto& [id, market] : inputs.market)
    {
        out.put(id);
        out.put(market.spot);
        out.put(market.volatility);
        out.put(market.rate);
        out.put(market.dividendYield);
    }
    out.putCount(inputs.futurePrices.size());
    for (const auto& [id, price] : inputs.futurePrices)
    {
        out.put(id);
        out.put(price);
    }
    out.putCount(inputs.positions.size());
    for (const auto& [key, quantity] : inputs.positions)
    {
        out.put(key.first);
        out.put(key.second);
        out.put(quantity);
    }
    out.put(inputs.scenarios != nullptr);
    if (inputs.scenarios != nullptr)
    {
        write(out, *inputs.scenarios);
    }
}

RiskInputs readInputs(Reader& in)
{
    RiskInputs inputs;
    for (std::size_t left = in.count(33); left > 0; --left)
    {
        const auto id = in.get<std::uint32_t>();
        ListedInstrument instrument;
        instrument.type = static_cast<InstrumentType>(in.get<std::uint8_t>());
        in.get(instrument.underlyingId);
        in.get(instrument.strike);
        in.get(instrument.multiplier);
        in.get(instrument.expiryNs);
        inputs.instruments.emplace_hint(inputs.instruments.end(), id, instrument);
    }
    for (std::size_t left = in.count(36); left > 0; --left)
    {
        const auto id = in.get<std::uint32_t>();
        UnderlyingMarket market;
        in.get(market.spot);
        in.get(market.volatility);
        in.get(market.rate);
        in.get(market.dividendYield);
        inputs.market.emplace_hint(inputs.market.end(), id, market);
    }
    for (std::size_t left = in.count(12); left > 0; --left)
    {
        const auto id = in.get<std::uint32_t>();
        inputs.futurePrices.emplace_hint(inputs.futurePrices.end(), id, in.get<double>());
    }
    for (std::size_t left = in.count(16); left > 0; --left)
    {
        const auto account = in.get<std::uint32_t>();
        const auto instrument = in.get<std::uint32_t>();
        inputs.positions.emplace_hint(inputs.positions.end(), std::pair(account, instrument), in.get<std::int64_t>());
    }
    if (!std::ranges::all_of(inputs.positions,
                             [&](const auto& position) { return inputs.instruments.contains(position.first.second); }))
    {
        throw std::runtime_error("bad snapshot: position");
    }
    if (!std::ranges::all_of(inputs.futurePrices, [&](const auto& entry) {
            const auto found = inputs.instruments.find(entry.first);
            return found != inputs.instruments.end() && found->second.type == InstrumentType::Future;
        }))
    {
        throw std::runtime_error("bad snapshot: future price");
    }
    if (in.get<bool>())
    {
        inputs.scenarios = std::make_shared<const ScenarioParameters>(readScenarios(in));
    }
    return inputs;
}

void write(Writer& out, const std::optional<RiskRun>& run)
{
    out.put(run.has_value());
    if (!run)
    {
        return;
    }
    out.put(run->cut);
    out.put(run->valuationTimeNs);
    out.put(run->scenarioSetId);
    out.put(run->modelVersion);
    out.put(run->backend);
    out.putCount(run->accounts.size());
    for (const auto& [id, risk] : run->accounts)
    {
        out.put(id);
        out.put(risk);
    }
    out.put(run->book.has_value());
    if (run->book)
    {
        out.put(*run->book);
    }
}

std::optional<RiskRun> readRun(Reader& in)
{
    if (!in.get<bool>())
    {
        return std::nullopt;
    }
    RiskRun run;
    in.get(run.cut);
    in.get(run.valuationTimeNs);
    in.get(run.scenarioSetId);
    in.get(run.modelVersion);
    run.backend = in.text();
    for (std::size_t left = in.count(60); left > 0; --left)
    {
        const auto id = in.get<std::uint32_t>();
        run.accounts.emplace_hint(run.accounts.end(), id, in.risk());
    }
    if (in.get<bool>())
    {
        run.book = in.risk();
    }
    return run;
}

void write(Writer& out, const RiskLimits& limits)
{
    out.put(limits.valueAtRisk99);
    out.put(limits.expectedShortfall975);
}

RiskLimits readLimits(Reader& in)
{
    RiskLimits limits;
    limits.valueAtRisk99 = in.optionalDouble();
    limits.expectedShortfall975 = in.optionalDouble();
    return limits;
}

void write(Writer& out, const Accounts& accounts)
{
    out.putCount(accounts.definitions().size());
    for (const auto& [id, definition] : accounts.definitions())
    {
        out.put(id);
        out.put(definition.parentId.has_value());
        out.put(definition.parentId.value_or(0));
        write(out, definition.limits);
    }
    write(out, accounts.bookLimits());
    out.putCount(accounts.statuses().size());
    for (const auto& [subject, status] : accounts.statuses())
    {
        out.put(subject.isBook);
        out.put(subject.accountId);
        out.put(static_cast<std::uint8_t>(status));
    }
}

Accounts readAccounts(Reader& in)
{
    Accounts accounts;
    std::vector<std::pair<std::uint32_t, AccountDefinition>> definitions;
    bool isUsable = true;
    for (std::size_t left = in.count(11); left > 0; --left)
    {
        const auto id = in.get<std::uint32_t>();
        const bool hasParent = in.get<bool>();
        const auto parentId = in.get<std::uint32_t>();
        const auto limits = readLimits(in);
        definitions.push_back({ id, { hasParent ? std::optional(parentId) : std::nullopt, limits } });
        isUsable = accounts.define(id, { {}, limits }) && isUsable;
    }
    // A parent has to be defined before it can be one, and here they are in the order of their ids.
    for (const auto& [id, definition] : definitions)
    {
        isUsable = accounts.define(id, definition) && isUsable;
    }
    isUsable = accounts.limitBook(readLimits(in)) && isUsable;
    for (std::size_t left = in.count(6); left > 0; --left)
    {
        const bool isBook = in.get<bool>();
        const auto id = in.get<std::uint32_t>();
        accounts.setStatus({ isBook, id }, static_cast<TradingStatus>(in.get<std::uint8_t>()));
    }
    if (!isUsable)
    {
        throw std::runtime_error("bad snapshot: accounts");
    }
    return accounts;
}

void write(Writer& out, const Markets& markets)
{
    out.putCount(markets.listings().size());
    for (const auto& [instrumentId, marketId] : markets.listings())
    {
        out.put(instrumentId);
        out.put(marketId);
    }
    out.putCount(markets.markets().size());
    for (const auto& [id, market] : markets.markets())
    {
        out.put(id);
        out.put(static_cast<std::uint8_t>(market.state));
        out.put(market.sinceNs.has_value());
        out.put(market.sinceNs.value_or(0));
        out.put(market.heardNs);
    }
    out.putCount(markets.parts().size());
    for (const auto& [part, state] : markets.parts())
    {
        out.put(part.first);
        out.put(part.second);
        out.put(static_cast<std::uint8_t>(state.state));
        out.put(state.sinceNs);
    }
}

MarketState readMarketState(Reader& in)
{
    const auto state = static_cast<MarketState>(in.get<std::uint8_t>());
    if (state > MarketState::Disconnected)
    {
        throw std::runtime_error("bad snapshot: market state");
    }
    return state;
}

Markets readMarkets(Reader& in)
{
    std::map<std::uint32_t, std::uint32_t> listings;
    for (std::size_t left = in.count(8); left > 0; --left)
    {
        const auto instrumentId = in.get<std::uint32_t>();
        listings.emplace_hint(listings.end(), instrumentId, in.get<std::uint32_t>());
    }
    std::map<std::uint32_t, Markets::Market> markets;
    for (std::size_t left = in.count(22); left > 0; --left)
    {
        const auto id = in.get<std::uint32_t>();
        Markets::Market market;
        market.state = readMarketState(in);
        const bool hasSince = in.get<bool>();
        const auto sinceNs = in.get<std::int64_t>();
        market.sinceNs = hasSince ? std::optional(sinceNs) : std::nullopt;
        in.get(market.heardNs);
        markets.emplace_hint(markets.end(), id, market);
    }
    std::map<Markets::Part, Markets::PartState> parts;
    for (std::size_t left = in.count(17); left > 0; --left)
    {
        const auto marketId = in.get<std::uint32_t>();
        const auto underlyingId = in.get<std::uint32_t>();
        const auto state = readMarketState(in);
        parts.emplace_hint(parts.end(), Markets::Part{ marketId, underlyingId },
                           Markets::PartState{ state, in.get<std::int64_t>() });
    }
    return Markets::of(std::move(listings), std::move(markets), std::move(parts));
}

} // namespace

bool RiskInputs::canBeValued() const
{
    if (scenarios == nullptr)
    {
        return false;
    }
    const std::set<std::uint32_t> shocked(scenarios->underlyingIds.begin(), scenarios->underlyingIds.end());
    // The model has a market for every underlying of the set, held or not.
    if (!std::ranges::all_of(shocked, [&](const std::uint32_t id) { return market.contains(id); }))
    {
        return false;
    }
    return std::ranges::all_of(positions, [&](const auto& position) {
        const std::uint32_t instrumentId = position.first.second;
        return shocked.contains(instruments.at(instrumentId).underlyingId) && hasPrice(instrumentId);
    });
}

bool RiskInputs::hasShock(const std::uint32_t instrumentId) const
{
    return scenarios != nullptr &&
           std::ranges::count(scenarios->underlyingIds, instruments.at(instrumentId).underlyingId) != 0;
}

bool RiskInputs::hasPrice(const std::uint32_t instrumentId) const
{
    return instruments.at(instrumentId).type != InstrumentType::Future || futurePrices.contains(instrumentId);
}

Instrument instrumentOf(const ListedInstrument& listed, const std::uint32_t underlying,
                        const std::int64_t valuationTimeNs, const double futurePrice)
{
    // Subtracted as doubles, because two times of the log can be further apart than an int64 holds.
    const double years = (static_cast<double>(listed.expiryNs) - static_cast<double>(valuationTimeNs)) / NANOS_PER_YEAR;
    return { .type = listed.type,
             .underlying = underlying,
             .strike = listed.strike,
             .expiryYears = years,
             .multiplier = listed.multiplier,
             .price = futurePrice };
}

Instrument instrumentOf(const RiskInputs& inputs, const std::uint32_t instrumentId, const std::uint32_t underlying,
                        const std::int64_t valuationTimeNs)
{
    const auto price = inputs.futurePrices.find(instrumentId);
    return instrumentOf(inputs.instruments.at(instrumentId), underlying, valuationTimeNs,
                        price != inputs.futurePrices.end() ? price->second : 0.0);
}

RiskModel modelOf(const RiskInputs& inputs, const std::int64_t valuationTimeNs)
{
    RiskModel model;
    std::map<std::uint32_t, std::uint32_t> underlyingIndex;
    for (const std::uint32_t id : inputs.scenarios->underlyingIds)
    {
        underlyingIndex.emplace(id, static_cast<std::uint32_t>(model.market.size()));
        model.market.push_back(inputs.market.at(id));
    }
    std::map<std::uint32_t, std::uint32_t> instrumentIndex;
    for (const auto& [key, quantity] : inputs.positions)
    {
        const auto [accountId, instrumentId] = key;
        if (model.accountIds.empty() || model.accountIds.back() != accountId)
        {
            model.accountIds.push_back(accountId);
        }
        if (quantity == 0)
        {
            continue;
        }
        const auto next = static_cast<std::uint32_t>(model.portfolio.instruments.size());
        const auto [found, isNew] = instrumentIndex.emplace(instrumentId, next);
        if (isNew)
        {
            const auto underlyingId = inputs.instruments.at(instrumentId).underlyingId;
            model.portfolio.instruments.push_back(
                instrumentOf(inputs, instrumentId, underlyingIndex.at(underlyingId), valuationTimeNs));
        }
        model.portfolio.positions.push_back(
            { static_cast<std::uint32_t>(model.accountIds.size() - 1), found->second, quantity });
    }
    model.portfolio.accountCount = static_cast<std::uint32_t>(model.accountIds.size());
    return model;
}

RiskState::RiskState() : m_inputs(std::make_shared<RiskInputs>())
{}

RiskInputs& RiskState::change(const std::int64_t seqNo)
{
    if (m_isInCut)
    {
        m_inputs = std::make_shared<RiskInputs>(*m_inputs);
        m_isInCut = false;
    }
    m_lastInputSeqNo = seqNo;
    return *m_inputs;
}

void RiskState::install(const std::int64_t seqNo, ScenarioParameters parameters)
{
    auto& inputs = change(seqNo);
    inputs.scenarios = std::make_shared<const ScenarioParameters>(std::move(parameters));
    m_canBeValued = inputs.canBeValued();
}

bool RiskState::onInstrument(const std::int64_t seqNo, const std::uint32_t instrumentId,
                             const ListedInstrument& instrument, const std::optional<std::uint32_t> marketId)
{
    if (instrument.type > InstrumentType::Future || !isPositive(instrument.multiplier) ||
        (isOption(instrument.type) && !isPositive(instrument.strike)))
    {
        return false;
    }
    auto& inputs = change(seqNo);
    const auto [entry, isNew] = inputs.instruments.try_emplace(instrumentId, instrument);
    // Nobody holds a new one yet.
    const bool isAnother =
        !isNew && (entry->second.underlyingId != instrument.underlyingId || entry->second.type != instrument.type);
    entry->second = instrument;
    if (isAnother)
    {
        inputs.futurePrices.erase(instrumentId); // it was of what it is no longer
        m_canBeValued = inputs.canBeValued();
    }
    const bool isElsewhere = isAnother || m_markets.marketOf(instrumentId) != marketId;
    m_markets.list(instrumentId, marketId);
    if (!isNew && isElsewhere)
    {
        countHeld();
    }
    return true;
}

bool RiskState::onMarket(const std::int64_t seqNo, const std::uint32_t underlyingId, const UnderlyingMarket& market)
{
    if (!isPositive(market.spot) || !isNotNegative(market.volatility) || !std::isfinite(market.rate) ||
        !std::isfinite(market.dividendYield))
    {
        return false;
    }
    auto& inputs = change(seqNo);
    const bool isNew = inputs.market.insert_or_assign(underlyingId, market).second;
    if (isNew && !m_canBeValued)
    {
        m_canBeValued = inputs.canBeValued();
    }
    return true;
}

bool RiskState::onFuturePrice(const std::int64_t seqNo, const std::uint32_t instrumentId, const double price)
{
    const auto listed = m_inputs->instruments.find(instrumentId);
    if (listed == m_inputs->instruments.end() || listed->second.type != InstrumentType::Future || !isPositive(price))
    {
        return false;
    }
    auto& inputs = change(seqNo);
    const bool isNew = inputs.futurePrices.insert_or_assign(instrumentId, price).second;
    if (isNew && !m_canBeValued)
    {
        m_canBeValued = inputs.canBeValued();
    }
    return true;
}

bool RiskState::onFill(const std::int64_t seqNo, const std::uint32_t accountId, const std::uint32_t instrumentId,
                       const std::int64_t quantity, const std::optional<std::uint64_t> orderId)
{
    if (!m_inputs->instruments.contains(instrumentId))
    {
        return false;
    }
    const auto held = m_inputs->positions.find({ accountId, instrumentId });
    const std::int64_t before = held == m_inputs->positions.end() ? 0 : held->second;
    using Limits = std::numeric_limits<std::int64_t>;
    if (quantity > 0 ? before > Limits::max() - quantity : before < Limits::min() - quantity)
    {
        return false;
    }
    auto& inputs = change(seqNo);
    const bool isNew = inputs.positions.insert_or_assign({ accountId, instrumentId }, before + quantity).second;
    // One more position cannot make up for what others lack.
    if (isNew && m_canBeValued)
    {
        m_canBeValued = inputs.canBeValued(instrumentId);
    }
    const bool isHeld = before + quantity != 0;
    if (const auto part = partOf(instrumentId); isHeld && before == 0)
    {
        ++m_heldIn[part];
    }
    else if (!isHeld && before != 0 && --m_heldIn.at(part) == 0)
    {
        m_heldIn.erase(part);
    }
    if (orderId)
    {
        m_orders.fill(*orderId, { accountId, instrumentId, quantity });
    }
    return true;
}

bool RiskState::onScenarioSet(const std::int64_t seqNo, ScenarioParameters parameters,
                              const std::uint32_t correlationCount)
{
    const std::size_t factors = 2 * parameters.underlyingIds.size();
    const std::set<std::uint32_t> distinct(parameters.underlyingIds.begin(), parameters.underlyingIds.end());
    const auto& definition = parameters.definition;
    if (factors == 0 || distinct.size() != parameters.underlyingIds.size() ||
        definition.shocks.size() != parameters.underlyingIds.size() || !definition.correlation.empty() ||
        definition.count == 0 || definition.count > MAX_SCENARIOS ||
        (correlationCount != 0 && correlationCount != factors * (factors - 1) / 2) ||
        !std::ranges::all_of(definition.shocks, [](const ShockVolatility& shock) {
            return isNotNegative(shock.spot) && isNotNegative(shock.volatility);
        }))
    {
        return false;
    }
    m_incoming.reset();
    if (correlationCount == 0)
    {
        install(seqNo, std::move(parameters));
    }
    else
    {
        m_incoming = IncomingScenarios{ std::move(parameters), correlationCount, {} };
    }
    return true;
}

bool RiskState::onCorrelations(const std::int64_t seqNo, const std::uint32_t setId, const std::uint32_t offset,
                               const std::span<const double> values)
{
    if (!m_incoming || m_incoming->parameters.definition.id != setId || m_incoming->correlations.size() != offset ||
        values.size() > m_incoming->expected - offset ||
        !std::ranges::all_of(values, [](const double value) { return std::abs(value) <= 1.0; }))
    {
        return false;
    }
    auto& correlations = m_incoming->correlations;
    correlations.insert(correlations.end(), values.begin(), values.end());
    if (correlations.size() == m_incoming->expected)
    {
        auto parameters = std::move(m_incoming->parameters);
        const std::size_t factors = 2 * parameters.underlyingIds.size();
        auto& matrix = parameters.definition.correlation;
        matrix.assign(factors * factors, 1.0);
        auto next = correlations.begin();
        for (std::size_t row = 1; row < factors; ++row)
        {
            for (std::size_t column = 0; column < row; ++column)
            {
                matrix[row * factors + column] = matrix[column * factors + row] = *next++;
            }
        }
        m_incoming.reset();
        install(seqNo, std::move(parameters));
    }
    return true;
}

bool RiskState::onAccount(const std::uint32_t accountId, const AccountDefinition& definition)
{
    return m_accounts.define(accountId, definition);
}

bool RiskState::onBookLimits(const RiskLimits& limits)
{
    return m_accounts.limitBook(limits);
}

void RiskState::onStatus(const RiskSubject& subject, const TradingStatus status)
{
    m_accounts.setStatus(subject, status);
}

void RiskState::onMarketState(const std::uint32_t marketId, const std::optional<std::uint32_t> underlyingId,
                              const MarketState state, const std::int64_t sinceNs, const std::int64_t clusterTimeNs)
{
    if (underlyingId)
    {
        m_markets.setState({ marketId, *underlyingId }, state, sinceNs, clusterTimeNs);
    }
    else
    {
        m_markets.setState(marketId, state, sinceNs, clusterTimeNs);
    }
}

void RiskState::onPriceFrom(const std::uint32_t marketId, const std::int64_t clusterTimeNs)
{
    m_markets.hear(marketId, clusterTimeNs);
}

MarketStatus RiskState::marketOf(const std::uint32_t instrumentId) const
{
    const auto listed = m_inputs->instruments.find(instrumentId);
    return listed != m_inputs->instruments.end() ? m_markets.statusOf(instrumentId, listed->second.underlyingId)
                                                 : MarketStatus{};
}

std::optional<Markets::Part> RiskState::partOf(const std::uint32_t instrumentId) const
{
    const auto marketId = m_markets.marketOf(instrumentId);
    return marketId ? std::optional(Markets::Part{ *marketId, m_inputs->instruments.at(instrumentId).underlyingId })
                    : std::nullopt;
}

void RiskState::countHeld()
{
    m_heldIn.clear();
    for (const auto& [key, quantity] : m_inputs->positions)
    {
        if (quantity != 0)
        {
            ++m_heldIn[partOf(key.second)];
        }
    }
}

MarketStatus RiskState::marketOf(const RiskSubject& subject) const
{
    std::optional<MarketStatus> least;
    const auto add = [&](const std::optional<Markets::Part>& part) {
        const auto status = part ? m_markets.statusOf(*part) : MarketStatus{};
        if (!least)
        {
            least = status;
            return;
        }
        if (status.state > least->state)
        {
            least->state = status.state;
            least->sinceNs = status.sinceNs;
        }
        // Nothing is less than any time: one that was never heard.
        least->heardNs = std::min(least->heardNs, status.heardNs);
    };
    if (subject.isBook)
    {
        for (const auto& [part, count] : m_heldIn)
        {
            add(part);
        }
        return least.value_or(MarketStatus{});
    }
    const auto& positions = m_inputs->positions;
    for (auto held = positions.lower_bound({ subject.accountId, 0 });
         held != positions.end() && held->first.first == subject.accountId; ++held)
    {
        if (held->second != 0)
        {
            add(partOf(held->first.second));
        }
    }
    return least.value_or(MarketStatus{});
}

void RiskState::onTime(const std::int64_t clusterTimeNs)
{
    if (m_lastInputSeqNo <= m_cut.seqNo || m_inputs->positions.empty() || !m_canBeValued ||
        clusterTimeNs - m_cut.valuationTimeNs < std::int64_t{ m_inputs->scenarios->runIntervalMs } * 1'000'000)
    {
        return;
    }
    m_cut = { m_lastInputSeqNo, clusterTimeNs, m_inputs, false };
    m_isInCut = true;
}

bool RiskState::onRunStarted(RiskRun run)
{
    m_openRun.reset();
    if (run.cut <= m_completedCut)
    {
        return false;
    }
    run.accounts.clear();
    run.book.reset();
    m_openRun = std::move(run);
    return true;
}

bool RiskState::onResult(const std::int64_t cut, const RiskSubject& subject, const AccountRisk& risk)
{
    if (!m_openRun || m_openRun->cut != cut)
    {
        return false;
    }
    if (subject.isBook)
    {
        m_openRun->book = risk;
    }
    else
    {
        m_openRun->accounts.insert_or_assign(subject.accountId, risk);
    }
    return true;
}

bool RiskState::onRunCompleted(const std::int64_t cut, const std::uint32_t resultCount, const bool failed)
{
    if (!m_openRun || m_openRun->cut != cut)
    {
        return false;
    }
    auto run = std::move(*m_openRun);
    m_openRun.reset();
    if (!failed && (run.resultCount() != resultCount || !run.book))
    {
        return false;
    }
    m_completedCut = cut;
    if (m_cut.seqNo <= cut)
    {
        m_cut.inputs.reset();
    }
    if (!failed)
    {
        m_lastRun = std::move(run);
    }
    return !failed;
}

void RiskState::onQuery(const std::int64_t seqNo, const Requester& requester, const std::uint64_t correlationId,
                        const RiskSubject& subject)
{
    AnsweredQuery query{ .requester = requester, .correlationId = correlationId, .subject = subject, .risk = {} };
    if (m_lastRun)
    {
        const AccountRisk* risk = nullptr;
        if (subject.isBook)
        {
            risk = &*m_lastRun->book;
        }
        else if (const auto found = m_lastRun->accounts.find(subject.accountId); found != m_lastRun->accounts.end())
        {
            risk = &found->second;
        }
        query.status = risk != nullptr ? AnsweredQuery::Status::Ok : AnsweredQuery::Status::UnknownAccount;
        if (risk != nullptr)
        {
            query.cut = m_lastRun->cut;
            query.valuationTimeNs = m_lastRun->valuationTimeNs;
            query.risk = *risk;
        }
    }
    m_openQueries.insert_or_assign(seqNo, query);
}

void RiskState::onReply(const std::int64_t querySeqNo)
{
    m_openQueries.erase(querySeqNo);
}

void RiskState::onCheck(const std::int64_t seqNo, const TradeCheck& check)
{
    m_openChecks.insert_or_assign(seqNo, check);
}

void RiskState::onCheckReply(const std::int64_t checkSeqNo, const bool accepted)
{
    const auto found = m_openChecks.find(checkSeqNo);
    if (found == m_openChecks.end())
    {
        return;
    }
    const auto& check = found->second;
    if (accepted && check.orderId)
    {
        m_orders.open(*check.orderId, { check.accountId, check.instrumentId, check.quantity });
    }
    m_openChecks.erase(found);
}

void RiskState::onOrderClosed(const std::uint64_t orderId)
{
    m_orders.close(orderId);
    for (auto& [seqNo, check] : m_openChecks)
    {
        if (check.orderId == orderId)
        {
            check.orderId.reset();
        }
    }
}

Cut RiskState::cutForChecks(const std::int64_t valuationTimeNs) const
{
    // A copy, because another thread reads it while change() goes on writing.
    return { m_lastInputSeqNo, valuationTimeNs, std::make_shared<const RiskInputs>(*m_inputs), true };
}

std::vector<std::uint8_t> RiskState::serialize() const
{
    Writer out;
    write(out, *m_inputs);
    out.put(m_incoming.has_value());
    if (m_incoming)
    {
        write(out, m_incoming->parameters);
        out.put(m_incoming->expected);
        out.put(m_incoming->correlations);
    }
    out.put(m_lastInputSeqNo);
    out.put(m_cut.seqNo);
    out.put(m_cut.valuationTimeNs);
    // 0: the cut has its run. 1: its inputs are the present ones. 2: they follow.
    const std::uint8_t cutInputs = m_cut.inputs == nullptr ? 0 : (m_cut.inputs == m_inputs ? 1 : 2);
    out.put(cutInputs);
    if (cutInputs == 2)
    {
        write(out, *m_cut.inputs);
    }
    out.put(m_completedCut);
    write(out, m_openRun);
    write(out, m_lastRun);
    out.putCount(m_openQueries.size());
    for (const auto& [seqNo, query] : m_openQueries)
    {
        out.put(seqNo);
        out.put(query.requester.sourceId);
        out.put(query.requester.connectionId);
        out.put(query.requester.groupMask);
        out.put(query.correlationId);
        out.put(query.subject.isBook);
        out.put(query.subject.accountId);
        out.put(static_cast<std::uint8_t>(query.status));
        out.put(query.cut);
        out.put(query.valuationTimeNs);
        out.put(query.risk);
    }
    out.putCount(m_openChecks.size());
    for (const auto& [seqNo, check] : m_openChecks)
    {
        out.put(seqNo);
        out.put(check.requester.sourceId);
        out.put(check.requester.connectionId);
        out.put(check.requester.groupMask);
        out.put(check.correlationId);
        out.put(check.accountId);
        out.put(check.instrumentId);
        out.put(check.quantity);
        out.put(check.orderId.has_value());
        out.put(check.orderId.value_or(0));
    }
    write(out, m_accounts);
    out.putCount(m_orders.orders().size());
    for (const auto& [id, order] : m_orders.orders())
    {
        out.put(id);
        out.put(order.accountId);
        out.put(order.instrumentId);
        out.put(order.quantity);
    }
    write(out, m_markets);
    return out.take();
}

RiskState RiskState::deserialize(const std::span<const std::uint8_t> bytes)
{
    Reader in(bytes);
    RiskState state;
    *state.m_inputs = readInputs(in);
    state.m_canBeValued = state.m_inputs->canBeValued();
    if (in.get<bool>())
    {
        IncomingScenarios incoming;
        incoming.parameters = readScenarios(in);
        in.get(incoming.expected);
        incoming.correlations = in.doubles();
        state.m_incoming = std::move(incoming);
    }
    in.get(state.m_lastInputSeqNo);
    in.get(state.m_cut.seqNo);
    in.get(state.m_cut.valuationTimeNs);
    switch (in.get<std::uint8_t>())
    {
        case 0:
            break;
        case 1:
            state.m_cut.inputs = state.m_inputs;
            state.m_isInCut = true;
            break;
        case 2:
            state.m_cut.inputs = std::make_shared<const RiskInputs>(readInputs(in));
            break;
        default:
            throw std::runtime_error("bad snapshot: cut");
    }
    in.get(state.m_completedCut);
    state.m_openRun = readRun(in);
    state.m_lastRun = readRun(in);
    for (std::size_t left = in.count(100); left > 0; --left)
    {
        const auto seqNo = in.get<std::int64_t>();
        AnsweredQuery query;
        in.get(query.requester.sourceId);
        in.get(query.requester.connectionId);
        in.get(query.requester.groupMask);
        in.get(query.correlationId);
        in.get(query.subject.isBook);
        in.get(query.subject.accountId);
        query.status = static_cast<AnsweredQuery::Status>(in.get<std::uint8_t>());
        in.get(query.cut);
        in.get(query.valuationTimeNs);
        query.risk = in.risk();
        state.m_openQueries.emplace_hint(state.m_openQueries.end(), seqNo, query);
    }
    for (std::size_t left = in.count(51); left > 0; --left)
    {
        const auto seqNo = in.get<std::int64_t>();
        TradeCheck check;
        in.get(check.requester.sourceId);
        in.get(check.requester.connectionId);
        in.get(check.requester.groupMask);
        in.get(check.correlationId);
        in.get(check.accountId);
        in.get(check.instrumentId);
        in.get(check.quantity);
        const bool isOrder = in.get<bool>();
        const auto orderId = in.get<std::uint64_t>();
        check.orderId = isOrder ? std::optional(orderId) : std::nullopt;
        state.m_openChecks.emplace_hint(state.m_openChecks.end(), seqNo, check);
    }
    state.m_accounts = readAccounts(in);
    for (std::size_t left = in.count(24); left > 0; --left)
    {
        const auto id = in.get<std::uint64_t>();
        OpenOrder order;
        in.get(order.accountId);
        in.get(order.instrumentId);
        in.get(order.quantity);
        if (!state.m_orders.open(id, order))
        {
            throw std::runtime_error("bad snapshot: orders");
        }
    }
    state.m_markets = readMarkets(in);
    state.countHeld();
    if (!in.atEnd())
    {
        throw std::runtime_error("bad snapshot: too long");
    }
    return state;
}

} // namespace org::limitless::riskeron::server
