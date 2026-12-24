#pragma once

#include <cstddef>
#include <memory>

#include "org/limitless/riskeron/Backend.hpp"

namespace org::limitless::riskeron {

/**
 * Runs on the GPU of an Apple computer, in single precision. Only in builds with RISKERON_METAL, the default on macOS.
 *
 * It keeps its GPU buffers between calls, so make one and reuse it. Not for use by several threads at once.
 */
class MetalBackend final : public Backend
{
  public:
    /** Enough for 3,200 instruments and 10,000 scenarios at a time. */
    static constexpr std::size_t DEFAULT_TILE_BYTES = 128'000'000;

    /**
     * @param tileBytes how much memory unit P&L may take. Larger portfolios are priced in several tiles, which does not
     *                  change the result. A tile has at least one instrument.
     * @throws std::runtime_error without a usable GPU
     */
    explicit MetalBackend(std::size_t tileBytes = DEFAULT_TILE_BYTES);
    ~MetalBackend() override;

    MetalBackend(const MetalBackend&) = delete;
    MetalBackend& operator=(const MetalBackend&) = delete;

    /** Whether this computer has a GPU that Metal can use. */
    [[nodiscard]] static bool isAvailable();

    [[nodiscard]] std::string_view name() const noexcept override
    {
        return "metal";
    }

    /** @throws std::runtime_error if the GPU fails or runs out of memory; the backend can be used again */
    [[nodiscard]] PnlMatrix computePnl(const Portfolio& portfolio, const Market& market,
                                       const ScenarioSet& scenarios) override;

  private:
    struct Implementation;
    std::unique_ptr<Implementation> m_implementation;
};

} // namespace org::limitless::riskeron
