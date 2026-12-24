#include "org/limitless/riskeron/server/RiskServer.hpp"

#include <algorithm>
#include <array>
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
        case CheckAnswer::Status::NoShock:
            break;
    }
    return sbe::CheckStatus::NO_SHOCK;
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

RiskServer::RiskServer(const std::int32_t sourceId, Worker& worker, LogPublisher& publisher) :
  m_sourceId(sourceId),
  m_worker(worker),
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
            return m_state.onInstrument(
                seqNo, body.instrumentId(),
                { typeOf(body.kind()), body.underlyingId(), body.strike(), body.multiplier(), body.expiryNs() });
        }
        case sbe::MarketData::sbeTemplateId(): {
            auto body = decoder.decode<sbe::MarketData>();
            return m_state.onMarket(seqNo, body.underlyingId(),
                                    { body.spot(), body.volatility(), body.rate(), body.dividendYield() });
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
            return m_state.onScenarioSet(seqNo, std::move(parameters), correlationCount);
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
            return m_state.onCorrelations(seqNo, setId, offset, correlations);
        }
        case sbe::Fill::sbeTemplateId(): {
            auto body = decoder.decode<sbe::Fill>();
            return m_state.onFill(seqNo, body.accountId(), body.instrumentId(), body.quantity());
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
                                     body.quantity() });
            return true;
        }
        case sbe::TradeCheckReply::sbeTemplateId():
            m_state.onCheckReply(decoder.decode<sbe::TradeCheckReply>().checkSeqNo());
            return true;
        default:
            return true; // of a later version
    }
}

void RiskServer::onTime(const std::int64_t clusterTimeNs)
{
    m_clusterTimeNs = clusterTimeNs;
    m_state.onTime(clusterTimeNs);
}

void RiskServer::onLeadershipChanged(const bool leading)
{
    m_leading = leading;
    ++m_term;
    m_submittedCut = NOTHING;
    m_repliedQuery = NOTHING;
    m_repliedCheck = NOTHING;
    m_checker.reset();
    m_isCheckerNew = false;
    m_isCheckerDue = false;
    m_checkerFailed = false;
    m_outbox.clear();
    m_sent = 0;
}

int RiskServer::doWork()
{
    if (!m_leading)
    {
        return 0;
    }
    int work = 0;
    if (const Cut* const cut = m_state.pendingCut(); cut != nullptr && cut->seqNo > m_submittedCut)
    {
        m_worker.submit(*cut, m_term);
        m_submittedCut = cut->seqNo;
        ++work;
    }

    if (m_sent == m_outbox.size())
    {
        m_outbox.clear();
        m_sent = 0;
        if (auto output = m_worker.poll(); output && output->term == m_term)
        {
            // Every cut's computation gives a checker, so one asked for is not needed once a later cut has its own.
            m_isCheckerDue = false;
            if (output->checks != nullptr)
            {
                m_checker = std::move(output->checks);
                m_isCheckerNew = true;
            }
            if (!output->isForChecks)
            {
                encode(*output);
            }
            else if (!output->failure.empty())
            {
                m_checkerFailed = true;
            }
            ++work;
        }
    }
    while (m_sent < m_outbox.size() && m_publisher.publish(m_outbox[m_sent]))
    {
        ++m_sent;
        ++work;
    }

    const auto& queries = m_state.openQueries();
    for (auto next = queries.upper_bound(m_repliedQuery); next != queries.end(); ++next)
    {
        const auto& [seqNo, query] = *next;
        const auto message = encoded<sbe::RiskQueryReply>([&](sbe::RiskQueryReply& reply) {
            reply.querySeqNo(seqNo)
                .correlationId(query.correlationId)
                .cut(query.cut)
                .valuationTimeNs(query.valuationTimeNs)
                .accountId(query.subject.accountId)
                .scope(scopeOf(query.subject))
                .status(statusOf(query.status));
            putRisk(reply, query.risk);
        });
        if (!m_publisher.reply(query.requester, message))
        {
            break;
        }
        m_repliedQuery = seqNo;
        ++work;
    }
    return work + answerCheck();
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
        putExposure(reply, answer->impact.trade);
    });
    if (!m_publisher.reply(check.requester, message))
    {
        return 0;
    }
    m_repliedCheck = seqNo;
    m_isCheckerNew = false;
    m_checkerFailed = false;
    return 1;
}

std::optional<CheckAnswer> RiskServer::answerTo(const TradeCheck& check)
{
    const auto& inputs = m_state.inputs();
    if (!inputs.canBeValued())
    {
        return CheckAnswer{ .status = CheckAnswer::Status::NoResult, .impact = {} };
    }
    const auto listed = inputs.instruments.find(check.instrumentId);
    if (listed == inputs.instruments.end())
    {
        return CheckAnswer{ .status = CheckAnswer::Status::UnknownInstrument, .impact = {} };
    }
    if (std::ranges::count(inputs.scenarios->underlyingIds, listed->second.underlyingId) == 0)
    {
        return CheckAnswer{ .status = CheckAnswer::Status::NoShock, .impact = {} };
    }
    if (m_checker != nullptr && !isCheckerOutdated())
    {
        try
        {
            if (const auto impact = m_checker->check(check.accountId, check.instrumentId, check.quantity, inputs))
            {
                return CheckAnswer{ CheckAnswer::Status::Ok, m_checker->cut(), m_checker->valuationTimeNs(), *impact };
            }
        }
        catch (const std::exception& error)
        {
            // Let out, it would end this leader, and then the next one, which has the same check to answer.
            std::fprintf(stderr, "# trade check failed: %s\n", error.what());
            m_checker.reset(); // it may have added a part of the account's fills
            return CheckAnswer{ .status = CheckAnswer::Status::NoResult, .impact = {} };
        }
    }
    if (m_checkerFailed)
    {
        return CheckAnswer{ .status = CheckAnswer::Status::NoResult, .impact = {} };
    }
    // Never while a cut waits for its run: the worker keeps only the newest result, and the run must not be lost.
    if (!m_isCheckerDue && m_state.pendingCut() == nullptr && m_clusterTimeNs != 0)
    {
        m_worker.submit(m_state.cutForChecks(m_clusterTimeNs), m_term);
        m_isCheckerDue = true;
    }
    return std::nullopt;
}

// Runs replace the checker as inputs change, but there are none without positions, and none that can be computed when
// they fail. One that is new is good for the check that waited for it, however long it took to compute.
bool RiskServer::isCheckerOutdated() const
{
    const std::int64_t intervalNs = std::int64_t{ m_state.inputs().scenarios->runIntervalMs } * 1'000'000;
    return !m_isCheckerNew && m_state.pendingCut() == nullptr && m_state.lastInputSeqNo() > m_checker->cut() &&
           m_clusterTimeNs - m_checker->valuationTimeNs() >= intervalNs;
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
    }
}

} // namespace org::limitless::riskeron::server
