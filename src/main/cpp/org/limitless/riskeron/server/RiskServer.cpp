#include "org/limitless/riskeron/server/RiskServer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "org/limitless/riskeron/server/Codec.hpp"

namespace org::limitless::riskeron::server {

namespace {

InstrumentType typeOf(const sbe::InstrumentKind::Value kind)
{
    switch (kind)
    {
        case sbe::InstrumentKind::UNDERLYING:
            return InstrumentType::Underlying;
        case sbe::InstrumentKind::CALL:
            return InstrumentType::Call;
        case sbe::InstrumentKind::PUT:
            return InstrumentType::Put;
        case sbe::InstrumentKind::FUTURE:
            return InstrumentType::Future;
        default:
            throw std::runtime_error("no instrument kind");
    }
}

RiskSubject subjectOf(const sbe::Scope::Value scope, const std::uint32_t accountId)
{
    switch (scope)
    {
        case sbe::Scope::ACCOUNT:
            return { false, accountId };
        case sbe::Scope::BOOK:
            return { true, 0 };
        default:
            throw std::runtime_error("no scope");
    }
}

sbe::Scope::Value scopeOf(const RiskSubject& subject)
{
    return subject.isBook ? sbe::Scope::BOOK : sbe::Scope::ACCOUNT;
}

sbe::QueryStatus::Value statusOf(const AnsweredQuery::Status status)
{
    switch (status)
    {
        case AnsweredQuery::Status::Ok:
            return sbe::QueryStatus::OK;
        case AnsweredQuery::Status::NoResult:
            return sbe::QueryStatus::NO_RESULT;
        case AnsweredQuery::Status::UnknownAccount:
            break;
    }
    return sbe::QueryStatus::UNKNOWN_ACCOUNT;
}

sbe::CheckStatus::Value statusOf(const CheckAnswer::Status status)
{
    switch (status)
    {
        case CheckAnswer::Status::Ok:
            return sbe::CheckStatus::OK;
        case CheckAnswer::Status::NoResult:
            return sbe::CheckStatus::NO_RESULT;
        case CheckAnswer::Status::UnknownInstrument:
            return sbe::CheckStatus::UNKNOWN_INSTRUMENT;
        case CheckAnswer::Status::NoPrice:
            return sbe::CheckStatus::NO_PRICE;
        case CheckAnswer::Status::NoShock:
            break;
    }
    return sbe::CheckStatus::NO_SHOCK;
}

TradingStatus statusOf(const sbe::AccountStatus::Value status)
{
    switch (status)
    {
        case sbe::AccountStatus::ACTIVE:
            return TradingStatus::Active;
        case sbe::AccountStatus::CLOSING_ONLY:
            return TradingStatus::ClosingOnly;
        case sbe::AccountStatus::BLOCKED:
            return TradingStatus::Blocked;
        default:
            throw std::runtime_error("no account status");
    }
}

MarketState stateOf(const sbe::MarketState::Value state)
{
    switch (state)
    {
        case sbe::MarketState::OPEN:
            return MarketState::Open;
        case sbe::MarketState::HALTED:
            return MarketState::Halted;
        case sbe::MarketState::CLOSED:
            return MarketState::Closed;
        case sbe::MarketState::DISCONNECTED:
            return MarketState::Disconnected;
        default:
            throw std::runtime_error("no market state");
    }
}

sbe::MarketState::Value codeOf(const MarketState state)
{
    switch (state)
    {
        case MarketState::Open:
            return sbe::MarketState::OPEN;
        case MarketState::Unknown:
            break;
        case MarketState::Halted:
            return sbe::MarketState::HALTED;
        case MarketState::Closed:
            return sbe::MarketState::CLOSED;
        case MarketState::Disconnected:
            return sbe::MarketState::DISCONNECTED;
    }
    return sbe::MarketState::UNKNOWN;
}

sbe::CheckDecision::Value codeOf(const Decision::Verdict verdict)
{
    switch (verdict)
    {
        case Decision::Verdict::Accepted:
            return sbe::CheckDecision::ACCEPTED;
        case Decision::Verdict::NoFigures:
            break;
        case Decision::Verdict::UnknownAccount:
            return sbe::CheckDecision::UNKNOWN_ACCOUNT;
        case Decision::Verdict::Blocked:
            return sbe::CheckDecision::ACCOUNT_BLOCKED;
        case Decision::Verdict::ClosingOnly:
            return sbe::CheckDecision::ACCOUNT_CLOSING_ONLY;
        case Decision::Verdict::ValueAtRiskLimit:
            return sbe::CheckDecision::VALUE_AT_RISK_LIMIT;
        case Decision::Verdict::ExpectedShortfallLimit:
            return sbe::CheckDecision::EXPECTED_SHORTFALL_LIMIT;
        case Decision::Verdict::DuplicateOrder:
            return sbe::CheckDecision::DUPLICATE_ORDER;
    }
    return sbe::CheckDecision::NO_FIGURES;
}

template<typename Message>
std::optional<std::uint64_t> orderIdOf(Message& message)
{
    const std::uint64_t id = message.orderId();
    return id != Message::orderIdNullValue() ? std::optional(id) : std::nullopt;
}

template<typename Message>
std::optional<std::uint32_t> marketIdOf(Message& message)
{
    const std::uint32_t id = message.marketId();
    return id != Message::marketIdNullValue() ? std::optional(id) : std::nullopt;
}

// The null of an optional double is not a number.
std::optional<double> limitOf(const double value)
{
    return std::isnan(value) ? std::nullopt : std::optional(value);
}

template<typename Message>
void putExposure(Message& message, const Exposure& exposure)
{
    message.value(exposure.value).delta(exposure.delta).gamma(exposure.gamma).vega(exposure.vega).theta(exposure.theta);
}

template<typename Message>
void putRisk(Message& message, const AccountRisk& risk)
{
    message.valueAtRisk99(risk.tail.valueAtRisk99).expectedShortfall975(risk.tail.expectedShortfall975);
    putExposure(message, risk.exposure);
}

std::vector<char> resultMessage(const std::int64_t cut, const RiskSubject& subject, const AccountRisk& risk)
{
    return encoded<sbe::RiskResult>([&](sbe::RiskResult& message) {
        message.cut(cut).accountId(subject.accountId).scope(scopeOf(subject));
        putRisk(message, risk);
    });
}

} // namespace

RiskServer::RiskServer(const std::int32_t sourceId, Worker& worker, Executor& pricing, LogPublisher& publisher) :
  m_sourceId(sourceId),
  m_worker(worker),
  m_pricing(pricing),
  m_publisher(publisher)
{}

void RiskServer::onMessage(const LogMessage& message)
{
    bool applied = false;
    try
    {
        applied = apply(message);
    }
    catch (const std::runtime_error&)
    {
        // Malformed: the codecs say so before anything was changed.
    }
    if (!applied)
    {
        ++m_skipped;
    }
}

bool RiskServer::apply(const LogMessage& message)
{
    const std::int64_t seqNo = message.clusterSeqNo;
    const Decoder decoder(message.bytes);
    const bool isOwn = message.sourceId == m_sourceId;
    switch (decoder.templateId())
    {
        case sbe::InstrumentDefinition::sbeTemplateId(): {
            auto body = decoder.decode<sbe::InstrumentDefinition>();
            const std::uint32_t id = body.instrumentId();
            const ListedInstrument listed{ typeOf(body.kind()), body.underlyingId(), body.strike(), body.multiplier(),
                                           body.expiryNs() };
            if (!m_state.onInstrument(seqNo, id, listed, marketIdOf(body)))
            {
                return false;
            }
            updateBook([&](ScenarioBook& book) { book.setInstrument(id, listed); });
            return true;
        }
        case sbe::MarketData::sbeTemplateId(): {
            auto body = decoder.decode<sbe::MarketData>();
            const std::uint32_t id = body.underlyingId();
            const UnderlyingMarket market{ body.spot(), body.volatility(), body.rate(), body.dividendYield() };
            if (!m_state.onMarket(seqNo, id, market))
            {
                return false;
            }
            if (const auto marketId = marketIdOf(body))
            {
                m_state.onPriceFrom(*marketId, message.clusterTimeNs);
            }
            updateBook([&](ScenarioBook& book) { book.setMarket(id, market, seqNo); });
            return true;
        }
        case sbe::FuturePrice::sbeTemplateId(): {
            auto body = decoder.decode<sbe::FuturePrice>();
            const std::uint32_t id = body.instrumentId();
            const double price = body.price();
            if (!m_state.onFuturePrice(seqNo, id, price))
            {
                return false;
            }
            if (const auto marketId = m_state.markets().marketOf(id))
            {
                m_state.onPriceFrom(*marketId, message.clusterTimeNs);
            }
            updateBook([&](ScenarioBook& book) { book.setFuturePrice(id, price); });
            return true;
        }
        case sbe::MarketStateChange::sbeTemplateId(): {
            auto body = decoder.decode<sbe::MarketStateChange>();
            const std::uint32_t underlyingId = body.underlyingId();
            m_state.onMarketState(body.marketId(),
                                  underlyingId != sbe::MarketStateChange::underlyingIdNullValue()
                                      ? std::optional(underlyingId)
                                      : std::nullopt,
                                  stateOf(body.state()), body.eventTimeNs(), message.clusterTimeNs);
            return true;
        }
        case sbe::ScenarioSet::sbeTemplateId(): {
            auto body = decoder.decode<sbe::ScenarioSet>();
            ScenarioParameters parameters;
            parameters.definition.id = body.setId();
            parameters.definition.seed = body.seed();
            parameters.definition.count = body.scenarioCount();
            parameters.runIntervalMs = body.runIntervalMs();
            const std::uint32_t correlationCount = body.correlationCount();
            auto& shocks = checked(body.shocks());
            while (shocks.hasNext())
            {
                shocks.next();
                parameters.underlyingIds.push_back(shocks.underlyingId());
                parameters.definition.shocks.push_back({ shocks.spot(), shocks.volatility() });
            }
            const bool applied = m_state.onScenarioSet(seqNo, std::move(parameters), correlationCount);
            forgetBookOfOtherScenarios();
            return applied;
        }
        case sbe::ScenarioCorrelation::sbeTemplateId(): {
            auto body = decoder.decode<sbe::ScenarioCorrelation>();
            const std::uint32_t setId = body.setId();
            const std::uint32_t offset = body.firstIndex();
            std::vector<double> correlations;
            auto& values = checked(body.values());
            while (values.hasNext())
            {
                correlations.push_back(values.next().correlation());
            }
            const bool applied = m_state.onCorrelations(seqNo, setId, offset, correlations);
            forgetBookOfOtherScenarios();
            return applied;
        }
        case sbe::Fill::sbeTemplateId(): {
            auto body = decoder.decode<sbe::Fill>();
            if (!m_state.onFill(seqNo, body.accountId(), body.instrumentId(), body.quantity(), orderIdOf(body)))
            {
                return false;
            }
            const std::pair key{ body.accountId(), body.instrumentId() };
            updateBook([&](ScenarioBook& book) {
                book.setPosition(key.first, key.second, m_state.inputs().positions.at(key));
            });
            updateBookOrders(key.first, key.second);
            return true;
        }
        case sbe::AccountDefinition::sbeTemplateId(): {
            auto body = decoder.decode<sbe::AccountDefinition>();
            const auto subject = subjectOf(body.scope(), body.accountId());
            const RiskLimits limits{ limitOf(body.valueAtRisk99Limit()), limitOf(body.expectedShortfall975Limit()) };
            const auto parentId = body.parentId() != sbe::AccountDefinition::parentIdNullValue()
                                      ? std::optional(body.parentId())
                                      : std::nullopt;
            const bool applied = subject.isBook ? m_state.onBookLimits(limits)
                                                : m_state.onAccount(subject.accountId, { parentId, limits });
            m_accountsNow.reset();
            updateBook([&](ScenarioBook& book) { book.setAccounts(m_state.accounts()); });
            return applied;
        }
        case sbe::AccountStatusChange::sbeTemplateId(): {
            auto body = decoder.decode<sbe::AccountStatusChange>();
            m_state.onStatus(subjectOf(body.scope(), body.accountId()), statusOf(body.status()));
            return true;
        }
        case sbe::RiskRunStarted::sbeTemplateId(): {
            auto body = decoder.decode<sbe::RiskRunStarted>();
            return isOwn && m_state.onRunStarted({ .cut = body.cut(),
                                                   .valuationTimeNs = body.valuationTimeNs(),
                                                   .scenarioSetId = body.scenarioSetId(),
                                                   .modelVersion = body.modelVersion(),
                                                   .backend = body.getBackendAsString(),
                                                   .accounts = {},
                                                   .book = {} });
        }
        case sbe::RiskResult::sbeTemplateId(): {
            auto body = decoder.decode<sbe::RiskResult>();
            const AccountRisk risk{ { body.valueAtRisk99(), body.expectedShortfall975() },
                                    { body.value(), body.delta(), body.gamma(), body.vega(), body.theta() } };
            return isOwn && m_state.onResult(body.cut(), subjectOf(body.scope(), body.accountId()), risk);
        }
        case sbe::RiskRunCompleted::sbeTemplateId(): {
            auto body = decoder.decode<sbe::RiskRunCompleted>();
            const bool failed = body.status() != sbe::RunStatus::COMPLETED;
            return isOwn && (m_state.onRunCompleted(body.cut(), body.resultCount(), failed) || failed);
        }
        case sbe::RiskQuery::sbeTemplateId(): {
            auto body = decoder.decode<sbe::RiskQuery>();
            m_state.onQuery(seqNo, { message.sourceId, message.connectionId, message.groupMask }, body.correlationId(),
                            subjectOf(body.scope(), body.accountId()));
            return true;
        }
        case sbe::RiskQueryReply::sbeTemplateId():
            // Under the requester's sourceId, so there is no telling whose it is.
            m_state.onReply(decoder.decode<sbe::RiskQueryReply>().querySeqNo());
            return true;
        case sbe::TradeCheck::sbeTemplateId(): {
            auto body = decoder.decode<sbe::TradeCheck>();
            m_state.onCheck(seqNo, { { message.sourceId, message.connectionId, message.groupMask },
                                     body.correlationId(),
                                     body.accountId(),
                                     body.instrumentId(),
                                     body.quantity(),
                                     orderIdOf(body) });
            return true;
        }
        case sbe::TradeCheckReply::sbeTemplateId(): {
            auto body = decoder.decode<sbe::TradeCheckReply>();
            const auto found = m_state.openChecks().find(body.checkSeqNo());
            if (found == m_state.openChecks().end())
            {
                return true;
            }
            const TradeCheck check = found->second;
            m_state.onCheckReply(body.checkSeqNo(), body.decision() == sbe::CheckDecision::ACCEPTED);
            updateBookOrders(check.accountId, check.instrumentId);
            return true;
        }
        case sbe::OrderClosed::sbeTemplateId(): {
            const std::uint64_t orderId = decoder.decode<sbe::OrderClosed>().orderId();
            // It may be one whose acceptance is not on the log yet.
            std::vector<OpenOrder> closed;
            for (const OpenOrders* const orders : { &m_state.orders(), &acceptedOrders() })
            {
                if (const auto found = orders->orders().find(orderId); found != orders->orders().end())
                {
                    closed.push_back(found->second);
                }
            }
            m_state.onOrderClosed(orderId);
            for (const auto& order : closed)
            {
                updateBookOrders(order.accountId, order.instrumentId);
            }
            return true;
        }
        default:
            return true; // of a later version
    }
}

template<typename Change>
void RiskServer::updateBook(Change&& change)
{
    if (m_book == nullptr)
    {
        return;
    }
    try
    {
        change(*m_book);
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "# the live figures are made anew: %s\n", error.what());
        m_book.reset();
        m_nextBookNs = m_clusterTimeNs + BOOK_AGE_NS;
    }
}

void RiskServer::updateBookOrders(const std::uint32_t accountId, const std::uint32_t instrumentId)
{
    updateBook([&](ScenarioBook& book) {
        book.setOpenOrders(accountId, instrumentId, openQuantityOf(accountId, instrumentId));
    });
}

CheckContext RiskServer::contextOfChecks()
{
    if (m_accountsNow == nullptr)
    {
        m_accountsNow = std::make_shared<const Accounts>(m_state.accounts());
    }
    CheckContext context{ m_accountsNow, m_state.orders().quantities() };
    for (const auto& [key, quantity] : acceptedOrders().quantities())
    {
        auto& open = context.open[key];
        open = open + quantity;
    }
    return context;
}

void RiskServer::forgetBookOfOtherScenarios()
{
    if (m_bookScenarios != m_state.inputs().scenarios)
    {
        m_book.reset();
    }
}

bool RiskServer::needsBook() const
{
    return m_book == nullptr || m_clusterTimeNs - m_book->valuationTimeNs() >= BOOK_AGE_NS;
}

void RiskServer::askForBook()
{
    m_worker.submit(m_state.cutForChecks(m_clusterTimeNs), contextOfChecks(), m_term);
    m_isBookDue = true;
}

void RiskServer::adopt(RunOutput& output)
{
    if (output.scenarios != m_state.inputs().scenarios)
    {
        return; // too late: they were replaced in the meantime
    }
    if (m_book != nullptr)
    {
        // To free it takes a while.
        m_pricing.submit([old = std::shared_ptr<ScenarioBook>(std::move(m_book))]() mutable {
            old.reset();
            return false;
        });
    }
    m_book = std::move(output.book);
    m_bookScenarios = output.scenarios;
    // Whatever was sequenced since the cut was given to the worker.
    updateBook([&](ScenarioBook& book) {
        const auto context = contextOfChecks();
        book.priceOn(m_pricing);
        book.follow(m_state.inputs(), *context.accounts, context.open, output.cut + 1);
    });
}

void RiskServer::onTime(const std::int64_t clusterTimeNs)
{
    m_clusterTimeNs = clusterTimeNs;
    m_state.onTime(clusterTimeNs);
}

void RiskServer::onLeadershipChanged(const bool leading)
{
    // What the last leader had accepted without its reply on the log is for the next one to decide anew.
    const auto forgotten = acceptedOrders().orders();
    m_accepted.clear();
    for (const auto& [id, order] : forgotten)
    {
        updateBookOrders(order.accountId, order.instrumentId);
    }
    m_leading = leading;
    ++m_term;
    m_submittedCut = NOTHING;
    m_repliedQuery = NOTHING;
    m_repliedCheck = NOTHING;
    m_bookFailed = false;
    m_outbox.clear();
    m_sent = 0;
}

void RiskServer::onCaughtUp()
{
    m_isCaughtUp = true;
}

int RiskServer::keepBook()
{
    // A leader's cut comes first: the worker keeps only the newest result, and the run must not be lost.
    const bool isWorkerFree = !m_leading || m_state.pendingCut() == nullptr;
    if (!(m_isCaughtUp || m_leading) || !isWorkerFree || m_isBookDue || !needsBook() ||
        m_state.inputs().scenarios == nullptr || m_clusterTimeNs == 0 || m_clusterTimeNs < m_nextBookNs)
    {
        return 0;
    }
    askForBook(); // if there is an old one, it serves until then
    return 1;
}

int RiskServer::doWork()
{
    int work = 0;
    if (const Cut* const cut = m_state.pendingCut(); m_leading && cut != nullptr && cut->seqNo > m_submittedCut)
    {
        m_worker.submit(*cut, needsBook() ? contextOfChecks() : CheckContext{}, m_term);
        m_submittedCut = cut->seqNo;
        ++work;
    }
    work += keepBook();

    if (m_sent == m_outbox.size())
    {
        m_outbox.clear();
        m_sent = 0;
        if (auto output = m_worker.poll())
        {
            const bool hasFailed = !output->failure.empty();
            if (output->book != nullptr || output->isForChecks || hasFailed)
            {
                // A later cut takes the place of one for checks, and brings the book in its stead.
                m_isBookDue = false;
            }
            if (output->book != nullptr)
            {
                adopt(*output); // whoever led when it was asked for
            }
            if (!output->isForChecks)
            {
                if (output->term == m_term)
                {
                    encode(*output);
                }
            }
            else if (hasFailed)
            {
                m_bookFailed = true;
                m_nextBookNs = m_clusterTimeNs + BOOK_AGE_NS;
            }
            ++work;
        }
    }
    while (m_sent < m_outbox.size() && m_publisher.publish(m_outbox[m_sent]))
    {
        ++m_sent;
        ++work;
    }
    if (m_leading)
    {
        work += answerCheck() + answerQuery();
    }
    // Prices come after the check, which need not wait for them, and one underlying at a time, for the sake of the log.
    updateBook([&](ScenarioBook& book) { work += book.takeIn() ? 1 : 0; });
    return work;
}

std::int64_t RiskServer::cutOfBook() const
{
    const std::int64_t last = m_state.lastInputSeqNo();
    return std::min(last, m_book->oldestDue().value_or(last + 1) - 1);
}

// From the live figures. Without them, or if they lack something, from the last run, as the state has noted it.
int RiskServer::answerQuery()
{
    const auto next = m_state.openQueries().upper_bound(m_repliedQuery);
    if (next == m_state.openQueries().end())
    {
        return 0;
    }
    const std::int64_t seqNo = next->first;
    AnsweredQuery query = next->second;
    const auto& subject = query.subject;
    const auto& positions = m_state.inputs().positions;
    const auto first = subject.isBook ? positions.begin() : positions.lower_bound({ subject.accountId, 0 });
    if (first != positions.end() && (subject.isBook || first->first.first == subject.accountId))
    {
        updateBook([&](ScenarioBook& book) {
            const Holder holder = subject.isBook ? Holder{} : Holder{ Holder::Kind::Account, subject.accountId };
            if (const auto risk = book.riskOf(holder))
            {
                query.status = AnsweredQuery::Status::Ok;
                query.cut = cutOfBook();
                query.valuationTimeNs = book.valuationTimeNs();
                query.risk = *risk;
            }
        });
    }
    const auto market = m_state.marketOf(subject);
    const auto message = encoded<sbe::RiskQueryReply>([&](sbe::RiskQueryReply& reply) {
        reply.querySeqNo(seqNo)
            .correlationId(query.correlationId)
            .cut(query.cut)
            .valuationTimeNs(query.valuationTimeNs)
            .accountId(subject.accountId)
            .scope(scopeOf(subject))
            .status(statusOf(query.status))
            .marketState(codeOf(market.state))
            .marketHeardNs(market.heardNs.value_or(sbe::RiskQueryReply::marketHeardNsNullValue()));
        putRisk(reply, query.risk);
    });
    if (!m_publisher.reply(query.requester, message))
    {
        return 0;
    }
    m_repliedQuery = seqNo;
    return 1;
}

// One at a time: pricing an option in many scenarios takes a while, and the log has to be served.
int RiskServer::answerCheck()
{
    const auto next = m_state.openChecks().upper_bound(m_repliedCheck);
    if (next == m_state.openChecks().end())
    {
        return 0;
    }
    const auto& [seqNo, check] = *next;
    const auto answer = answerTo(check);
    if (!answer)
    {
        return 0;
    }
    const auto market = m_state.marketOf(check.instrumentId);
    const auto message = encoded<sbe::TradeCheckReply>([&](sbe::TradeCheckReply& reply) {
        reply.checkSeqNo(seqNo)
            .correlationId(check.correlationId)
            .cut(answer->cut)
            .valuationTimeNs(answer->valuationTimeNs)
            .quantity(check.quantity)
            .valueAtRisk99Before(answer->impact.before.valueAtRisk99)
            .expectedShortfall975Before(answer->impact.before.expectedShortfall975)
            .valueAtRisk99After(answer->impact.after.valueAtRisk99)
            .expectedShortfall975After(answer->impact.after.expectedShortfall975)
            .accountId(check.accountId)
            .instrumentId(check.instrumentId)
            .status(statusOf(answer->status));
        const auto& decision = answer->decision;
        reply.decision(codeOf(decision.verdict))
            .decidingScope(scopeOf(decision.subject))
            .decidingAccountId(decision.subject.accountId)
            .decidingRisk(decision.breach ? decision.breach->risk : sbe::TradeCheckReply::decidingRiskNullValue())
            .decidingLimit(decision.breach ? decision.breach->limit : sbe::TradeCheckReply::decidingLimitNullValue());
        reply.marketState(codeOf(market.state))
            .marketStateSinceNs(market.sinceNs.value_or(sbe::TradeCheckReply::marketStateSinceNsNullValue()))
            .marketHeardNs(market.heardNs.value_or(sbe::TradeCheckReply::marketHeardNsNullValue()));
        putExposure(reply, answer->impact.trade);
    });
    if (!m_publisher.reply(check.requester, message))
    {
        return 0;
    }
    m_repliedCheck = seqNo;
    m_bookFailed = false;
    if (check.orderId && answer->decision.verdict == Decision::Verdict::Accepted)
    {
        m_accepted.insert(seqNo);
        updateBookOrders(check.accountId, check.instrumentId);
    }
    return 1;
}

std::optional<CheckAnswer> RiskServer::answerTo(const TradeCheck& check)
{
    const auto open = openQuantityOf(check.accountId, check.instrumentId);
    // First, so that a block needs neither figures nor the time to compute them.
    const auto& positions = m_state.inputs().positions;
    const auto held = positions.find({ check.accountId, check.instrumentId });
    if (const auto forbidden = m_state.accounts().forbidden(check.accountId, held != positions.end() ? held->second : 0,
                                                            open, check.quantity))
    {
        return CheckAnswer{ .status = CheckAnswer::Status::NoResult, .impact = {}, .decision = *forbidden };
    }
    const auto reject = [&](const Decision::Verdict verdict) {
        return CheckAnswer{ .status = CheckAnswer::Status::NoResult,
                            .impact = {},
                            .decision = { verdict, { false, check.accountId }, {} } };
    };
    if (check.orderId && (m_state.orders().contains(*check.orderId) || acceptedOrders().contains(*check.orderId)))
    {
        return reject(Decision::Verdict::DuplicateOrder);
    }
    if (check.orderId && !open.hasRoomFor(check.quantity))
    {
        return reject(Decision::Verdict::NoFigures); // it could not be kept track of
    }
    auto answer = figuresOf(check);
    if (answer && !m_state.accounts().isDefined(check.accountId))
    {
        answer->decision = { Decision::Verdict::UnknownAccount, { false, check.accountId }, {} };
    }
    else if (answer && answer->status != CheckAnswer::Status::Ok)
    {
        answer->decision = { Decision::Verdict::NoFigures, { false, check.accountId }, {} };
    }
    return answer;
}

std::optional<CheckAnswer> RiskServer::figuresOf(const TradeCheck& check)
{
    const auto without = [](const CheckAnswer::Status status) {
        return CheckAnswer{ .status = status, .impact = {}, .decision = {} };
    };
    const auto& inputs = m_state.inputs();
    if (inputs.scenarios == nullptr)
    {
        return without(CheckAnswer::Status::NoResult);
    }
    if (!inputs.instruments.contains(check.instrumentId))
    {
        return without(CheckAnswer::Status::UnknownInstrument);
    }
    if (!inputs.hasShock(check.instrumentId))
    {
        return without(CheckAnswer::Status::NoShock);
    }
    if (!inputs.hasPrice(check.instrumentId))
    {
        return without(CheckAnswer::Status::NoPrice);
    }
    if (m_book != nullptr)
    {
        try
        {
            const auto checked = m_book->check(check.accountId, check.instrumentId, check.quantity);
            if (!checked)
            {
                return without(CheckAnswer::Status::NoResult);
            }
            return CheckAnswer{ CheckAnswer::Status::Ok, cutOfBook(), m_book->valuationTimeNs(), checked->impact,
                                decisionOf(check.accountId, checked->levels) };
        }
        catch (const std::exception& error)
        {
            // Let out, it would end this leader, and then the next one, which has the same check to answer.
            std::fprintf(stderr, "# trade check failed: %s\n", error.what());
            m_book.reset();
            return without(CheckAnswer::Status::NoResult);
        }
    }
    if (m_bookFailed)
    {
        return without(CheckAnswer::Status::NoResult);
    }
    // Never while a cut waits for its run: the worker keeps only the newest result, and the run must not be lost.
    if (!m_isBookDue && m_state.pendingCut() == nullptr && m_clusterTimeNs != 0)
    {
        askForBook();
    }
    return std::nullopt;
}

// If the lead is lost, so are their replies, and the next leader decides anew.
const OpenOrders& RiskServer::acceptedOrders()
{
    const auto& checks = m_state.openChecks();
    std::erase_if(m_accepted, [&](const std::int64_t seqNo) { return !checks.contains(seqNo); });
    m_acceptedOrders = {};
    for (const std::int64_t seqNo : m_accepted)
    {
        // Without an id it was closed in the meantime.
        if (const auto& check = checks.at(seqNo); check.orderId)
        {
            m_acceptedOrders.open(*check.orderId, { check.accountId, check.instrumentId, check.quantity });
        }
    }
    return m_acceptedOrders;
}

OpenQuantity RiskServer::openQuantityOf(const std::uint32_t accountId, const std::uint32_t instrumentId)
{
    return m_state.orders().quantityOf(accountId, instrumentId) + acceptedOrders().quantityOf(accountId, instrumentId);
}

void RiskServer::encode(const RunOutput& output)
{
    const bool failed = !output.failure.empty();
    if (failed)
    {
        std::fprintf(stderr, "# cut %lld cannot be computed: %s\n", static_cast<long long>(output.cut),
                     output.failure.c_str());
    }
    m_outbox.push_back(encoded<sbe::RiskRunStarted>([&](sbe::RiskRunStarted& message) {
        message.cut(output.cut)
            .valuationTimeNs(output.valuationTimeNs)
            .scenarioSetId(output.scenarioSetId)
            .modelVersion(MODEL_VERSION)
            .putBackend(std::string_view(output.report.backend).substr(0, sbe::RiskRunStarted::backendLength()));
    }));
    std::uint32_t resultCount = 0;
    if (!failed)
    {
        for (std::size_t i = 0; i < output.accountIds.size(); ++i)
        {
            m_outbox.push_back(resultMessage(output.cut, { false, output.accountIds[i] }, output.report.accounts[i]));
        }
        m_outbox.push_back(resultMessage(output.cut, { true, 0 }, output.report.book));
        resultCount = static_cast<std::uint32_t>(output.accountIds.size() + 1);
    }
    m_outbox.push_back(encoded<sbe::RiskRunCompleted>([&](sbe::RiskRunCompleted& message) {
        message.cut(output.cut)
            .resultCount(resultCount)
            .status(failed ? sbe::RunStatus::FAILED : sbe::RunStatus::COMPLETED);
    }));
}

std::int32_t RiskServer::onSnapshot(const std::span<std::uint8_t> buffer, const std::int32_t recordIndex)
{
    // The first record starts with the length of the whole, which tells a restore when it has everything.
    if (recordIndex == 0)
    {
        const auto state = m_state.serialize();
        const auto length = static_cast<std::uint64_t>(state.size());
        m_snapshot.clear();
        for (std::size_t i = 0; i < sizeof length; ++i)
        {
            m_snapshot.push_back(static_cast<std::uint8_t>(length >> (8 * i)));
        }
        m_snapshot.insert(m_snapshot.end(), state.begin(), state.end());
    }
    const std::size_t offset = static_cast<std::size_t>(recordIndex) * buffer.size();
    if (offset >= m_snapshot.size())
    {
        m_snapshot = {};
        return 0;
    }
    const std::size_t length = std::min(buffer.size(), m_snapshot.size() - offset);
    std::memcpy(buffer.data(), m_snapshot.data() + offset, length);
    return static_cast<std::int32_t>(length);
}

void RiskServer::onRestore(const std::span<const std::uint8_t> record, const std::int32_t recordIndex)
{
    if (recordIndex == 0)
    {
        m_snapshot.clear();
        m_state = RiskState();
        m_book.reset();
    }
    m_snapshot.insert(m_snapshot.end(), record.begin(), record.end());
    std::uint64_t length = 0;
    if (m_snapshot.size() < sizeof length)
    {
        return;
    }
    for (std::size_t i = 0; i < sizeof length; ++i)
    {
        length |= std::uint64_t{ m_snapshot[i] } << (8 * i);
    }
    if (m_snapshot.size() - sizeof length >= length)
    {
        m_state = RiskState::deserialize(std::span(m_snapshot).subspan(sizeof length));
        m_snapshot = {};
        m_accountsNow.reset();
        m_book.reset();
    }
}

} // namespace org::limitless::riskeron::server
