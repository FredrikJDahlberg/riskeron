#include "org/limitless/riskeron/server/RiskWorker.hpp"

#include <cstdio>
#include <exception>
#include <stdexcept>
#include <utility>

#include "org/limitless/riskeron/FastCpuBackend.hpp"

namespace org::limitless::riskeron::server {

CutCalculator::CutCalculator(const BackendFactory& createBackend)
{
    try
    {
        m_backend = createBackend();
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "# backend not available, using the CPU: %s\n", error.what());
        m_backend = std::make_unique<FastCpuBackend>();
        m_isFallback = true;
    }
}

PnlMatrix CutCalculator::pnl(const RiskModel& model)
{
    if (!m_isFallback)
    {
        try
        {
            return computePnl(*m_backend, model.portfolio, model.market, *m_scenarios);
        }
        catch (const std::invalid_argument&)
        {
            throw; // the inputs' fault, which another backend would find too
        }
        catch (const std::exception& error)
        {
            std::fprintf(stderr, "# backend failed, using the CPU from now on: %s\n", error.what());
            m_backend = std::make_unique<FastCpuBackend>();
            m_isFallback = true;
        }
    }
    return computePnl(*m_backend, model.portfolio, model.market, *m_scenarios);
}

RunOutput CutCalculator::compute(const Cut& cut, const CheckContext& context, const std::uint64_t term)
{
    RunOutput output;
    output.term = term;
    output.cut = cut.seqNo;
    output.valuationTimeNs = cut.valuationTimeNs;
    output.isForChecks = cut.isForChecks;
    output.scenarios = cut.inputs->scenarios;
    output.scenarioSetId = cut.inputs->scenarios->definition.id;
    try
    {
        if (m_parameters != cut.inputs->scenarios)
        {
            m_parameters.reset();
            m_scenarios = std::make_shared<const ScenarioSet>(cut.inputs->scenarios->definition);
            m_pricer = std::make_shared<const ScenarioPricer>(*m_scenarios);
            m_parameters = cut.inputs->scenarios;
        }
        // For checks alone the inputs need not be complete: the book lacks only what they lack.
        if (!cut.isForChecks)
        {
            const auto model = modelOf(*cut.inputs, cut.valuationTimeNs);
            const auto accounts = pnl(model);
            output.report = summarize(accounts, model.portfolio, model.market);
            output.report.backend = m_backend->name();
            output.accountIds = model.accountIds;
        }
        if (context.accounts != nullptr)
        {
            output.book = std::make_unique<ScenarioBook>(m_pricer, cut.inputs->scenarios->underlyingIds,
                                                         cut.valuationTimeNs, PRICE_LIMIT);
            output.book->follow(*cut.inputs, *context.accounts, context.open);
        }
    }
    catch (const std::exception& error)
    {
        // Whatever it is, the next leader would run into it too, and lose its process if it were let out.
        output.book.reset();
        output.failure = error.what();
        output.report.backend = m_backend->name();
    }
    return output;
}

ThreadedWorker::ThreadedWorker(BackendFactory createBackend) :
  m_thread([this, create = std::move(createBackend)] { run(create); })
{}

ThreadedWorker::~ThreadedWorker()
{
    {
        const std::lock_guard lock(m_mutex);
        m_stopping = true;
    }
    m_wake.notify_one();
    m_thread.join();
}

void ThreadedWorker::submit(const Cut& cut, const CheckContext& context, const std::uint64_t term)
{
    {
        const std::lock_guard lock(m_mutex);
        m_waiting = Job{ cut, context, term };
    }
    m_wake.notify_one();
}

std::optional<RunOutput> ThreadedWorker::poll()
{
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_finished, std::nullopt);
}

void ThreadedWorker::run(const BackendFactory& createBackend)
{
    CutCalculator calculator(createBackend);
    std::unique_lock lock(m_mutex);
    while (true)
    {
        m_wake.wait(lock, [this] { return m_stopping || m_waiting; });
        if (m_stopping)
        {
            return;
        }
        const Job job = *std::exchange(m_waiting, std::nullopt);
        lock.unlock();
        auto output = calculator.compute(job.cut, job.context, job.term);
        lock.lock();
        m_finished = std::move(output);
    }
}

} // namespace org::limitless::riskeron::server
