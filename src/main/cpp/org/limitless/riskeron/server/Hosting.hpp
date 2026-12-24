#pragma once

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "Aeron.h"

#include "org/limitless/seqeron/app/ClusterError.hpp"
#include "org/limitless/seqeron/hosted/Application.hpp"
#include "org/limitless/seqeron/util/Env.hpp"
#include "org/limitless/seqeron/util/IdleStrategy.hpp"

// What the two executables share: how they start, stop and end.
namespace org::limitless::riskeron::server {

namespace seqeron = org::limitless::seqeron;

// seqeron's conventions. 70: fenced, or the host was lost; restart me. 78: the host refused the attach, which a
// restart does not cure.
inline constexpr int EXIT_RESTART = 70;
inline constexpr int EXIT_REFUSED = 78;

inline std::atomic_bool running{ true };

inline std::int64_t steadyNanos()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/**
 * Attaches to the ClientProxy beside the member and runs until a signal, a fence or the loss of the host.
 *
 * @param facade hosted::Application or hosted::Gateway
 * @param fault  set by the listener when it is fenced
 * @param work   called in every cycle; returns how much it did
 * @return the exit code
 */
template<typename Facade, typename Work>
int runHosted(Facade& facade, const std::string& fault, Work&& work)
{
    const std::int32_t memberId = seqeron::util::envInt("SEQERON_NODE_MEMBER_ID", 0);
    std::signal(SIGINT, [](int) { running.store(false, std::memory_order_relaxed); });
    std::signal(SIGTERM, [](int) { running.store(false, std::memory_order_relaxed); });

    aeron::Context context;
    context.aeronDir(seqeron::util::resolveAeronDir("SEQERON_AERON_DIR", memberId));
    facade.start(aeron::Aeron::connect(context));

    auto idle = seqeron::util::resolveIdleStrategy();
    while (running.load(std::memory_order_relaxed) && fault.empty() &&
           facade.failure() == seqeron::hosted::Failure::None)
    {
        const int done = facade.doWork();
        idle.idle(done + work());
    }
    facade.close();

    if (!fault.empty())
    {
        std::fprintf(stderr, "# fenced: %s\n", fault.c_str());
        return EXIT_RESTART;
    }
    switch (facade.failure())
    {
        case seqeron::hosted::Failure::AttachRefused:
            std::fputs("# the host refused the attach\n", stderr);
            return EXIT_REFUSED;
        case seqeron::hosted::Failure::AttachTimedOut:
            std::fputs("# no host answered the attach\n", stderr);
            return EXIT_RESTART;
        case seqeron::hosted::Failure::HostLost:
            std::fputs("# the host is lost\n", stderr);
            return EXIT_RESTART;
        case seqeron::hosted::Failure::None:
            break;
    }
    return 0;
}

} // namespace org::limitless::riskeron::server
