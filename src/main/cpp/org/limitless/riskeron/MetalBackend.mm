#include "org/limitless/riskeron/MetalBackend.hpp"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "RiskKernelsSource.hpp"
#include "org/limitless/riskeron/detail/SinglePrecision.hpp"

namespace org::limitless::riskeron {

namespace {

// These three are laid out as in RiskKernels.metal.
struct GpuInstrument
{
    pricing::OptionTerms terms;
    std::uint32_t underlying;
};
static_assert(sizeof(GpuInstrument) == 32);

struct AccountSlice
{
    std::uint32_t account;
    std::uint32_t firstHolding;
    std::uint32_t endHolding;
};
static_assert(sizeof(AccountSlice) == 12);

struct GpuHolding
{
    std::uint32_t instrument;
    float scale;
};
static_assert(sizeof(GpuHolding) == 8);

struct Tile
{
    std::size_t firstInstrument;
    std::size_t instrumentCount;
    std::size_t firstSlice;
    std::size_t sliceCount;
};

[[noreturn]] void fail(const char* const what, NSError* const error)
{
    std::string message = what;
    if (error != nil)
    {
        message += std::string(": ") + error.localizedDescription.UTF8String;
    }
    throw std::runtime_error(message);
}

} // namespace

struct MetalBackend::Implementation
{
    std::size_t tileBytes;
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLComputePipelineState> baseValues;
    id<MTLComputePipelineState> unitPnl;
    id<MTLComputePipelineState> accountPnl;

    id<MTLBuffer> instruments;
    id<MTLBuffer> slices;
    id<MTLBuffer> holdings;
    id<MTLBuffer> shocks[3];
    id<MTLBuffer> pnl;
    id<MTLBuffer> totals;

    explicit Implementation(const std::size_t tileSize) : tileBytes(tileSize), device(MTLCreateSystemDefaultDevice())
    {
        if (device == nil)
        {
            fail("no Metal device", nil);
        }
        queue = [device newCommandQueue];
        MTLCompileOptions* const options = [MTLCompileOptions new];
        if (@available(macOS 15.0, *))
        {
            options.mathMode = MTLMathModeSafe;
        }
        else
        {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            options.fastMathEnabled = NO;
#pragma clang diagnostic pop
        }
        NSError* error = nil;
        id<MTLLibrary> const library = [device newLibraryWithSource:@(RISK_KERNELS_SOURCE) options:options error:&error];
        if (library == nil)
        {
            fail("the Metal kernels do not compile", error);
        }
        baseValues = pipeline(library, @"baseValues");
        unitPnl = pipeline(library, @"unitPnl");
        accountPnl = pipeline(library, @"accountPnl");
    }

    id<MTLComputePipelineState> pipeline(id<MTLLibrary> const library, NSString* const name)
    {
        NSError* error = nil;
        id<MTLComputePipelineState> const state =
            [device newComputePipelineStateWithFunction:[library newFunctionWithName:name] error:&error];
        if (state == nil)
        {
            fail("no Metal pipeline", error);
        }
        return state;
    }

    // Keeps the buffer it has if that is large enough.
    void reserve(id<MTLBuffer> __strong& buffer, const std::size_t bytes, const MTLResourceOptions options)
    {
        if (buffer == nil || buffer.length < bytes)
        {
            buffer = nil;
            buffer = [device newBufferWithLength:bytes options:options];
            if (buffer == nil)
            {
                throw std::runtime_error("no GPU memory for " + std::to_string(bytes) + " bytes");
            }
        }
    }

    template<typename Element>
    void upload(id<MTLBuffer> __strong& buffer, const std::vector<Element>& elements)
    {
        const std::size_t bytes = elements.size() * sizeof(Element);
        reserve(buffer, bytes, MTLResourceStorageModeShared);
        std::memcpy(buffer.contents, elements.data(), bytes);
    }

    static void dispatch(id<MTLComputeCommandEncoder> const encoder, id<MTLComputePipelineState> const state,
                         const std::size_t width, const std::size_t height)
    {
        [encoder setComputePipelineState:state];
        [encoder dispatchThreads:MTLSizeMake(width, height, 1)
            threadsPerThreadgroup:MTLSizeMake(std::min<std::size_t>(width, state.maxTotalThreadsPerThreadgroup), 1, 1)];
    }
};

MetalBackend::MetalBackend(const std::size_t tileBytes)
{
    @autoreleasepool
    {
        m_implementation = std::make_unique<Implementation>(tileBytes);
    }
}

MetalBackend::~MetalBackend() = default;

bool MetalBackend::isAvailable()
{
    @autoreleasepool
    {
        return MTLCreateSystemDefaultDevice() != nil;
    }
}

PnlMatrix MetalBackend::computePnl(const Portfolio& portfolio, const Market& market, const ScenarioSet& scenarios)
{
    PnlMatrix result(portfolio.accountCount, scenarios.count());
    if (portfolio.positions.empty())
    {
        return result;
    }
    // The kernels index with 32 bits.
    constexpr std::size_t MAX_INDEX = std::numeric_limits<std::uint32_t>::max();
    if (portfolio.accountCount * scenarios.count() > MAX_INDEX || market.size() * scenarios.count() > MAX_INDEX ||
        portfolio.positions.size() > MAX_INDEX)
    {
        throw std::runtime_error("too many scenarios for the Metal backend");
    }

    // Only instruments that are held, renumbered in order.
    std::vector<std::uint32_t> numberOf(portfolio.instruments.size(), 0);
    for (const auto& position : portfolio.positions)
    {
        numberOf[position.instrument] = 1;
    }
    std::vector<GpuInstrument> instruments;
    for (std::size_t i = 0; i < numberOf.size(); ++i)
    {
        if (numberOf[i] != 0)
        {
            const auto& instrument = portfolio.instruments[i];
            numberOf[i] = static_cast<std::uint32_t>(instruments.size());
            instruments.push_back(
                { detail::termsOf(instrument, market[instrument.underlying]), instrument.underlying });
        }
    }

    const std::size_t scenarioCount = scenarios.count();
    const std::size_t rowBytes = scenarioCount * sizeof(float);
    auto& gpu = *m_implementation;
    const std::size_t largestTile =
        std::min({ std::max<std::size_t>(gpu.tileBytes / rowBytes, 1), MAX_INDEX / scenarioCount, instruments.size() });

    // By tile, then account, then instrument. An account's holdings are thus added in the order of the instruments
    // whatever the size of a tile, and the sums come out the same.
    std::vector<Position> positions = portfolio.positions;
    std::ranges::stable_sort(positions, [&](const Position& a, const Position& b) {
        const auto key = [&](const Position& position) {
            const std::uint32_t number = numberOf[position.instrument];
            return std::tuple(number / largestTile, position.account, number);
        };
        return key(a) < key(b);
    });

    std::vector<Tile> tiles;
    std::vector<AccountSlice> slices;
    std::vector<GpuHolding> holdings;
    holdings.reserve(positions.size());
    for (const auto& position : positions)
    {
        const std::uint32_t number = numberOf[position.instrument];
        const std::size_t tile = number / largestTile;
        const auto index = static_cast<std::uint32_t>(holdings.size());
        // Every instrument is held, so every tile has holdings.
        if (tile == tiles.size())
        {
            const std::size_t first = tile * largestTile;
            tiles.push_back({ first, std::min(largestTile, instruments.size() - first), slices.size(), 0 });
        }
        if (tiles.back().sliceCount == 0 || slices.back().account != position.account)
        {
            slices.push_back({ position.account, index, index });
            ++tiles.back().sliceCount;
        }
        const auto& instrument = portfolio.instruments[position.instrument];
        holdings.push_back({ static_cast<std::uint32_t>(number - tiles.back().firstInstrument),
                             static_cast<float>(detail::scaleOf(position, instrument, market[instrument.underlying])) });
        slices.back().endHolding = index + 1;
    }

    @autoreleasepool
    {
        const auto shocks = detail::shocksOf(scenarios);
        gpu.upload(gpu.shocks[0], shocks.spotLogReturn);
        gpu.upload(gpu.shocks[1], shocks.spotReturn);
        gpu.upload(gpu.shocks[2], shocks.volatilityFactor);
        gpu.upload(gpu.instruments, instruments);
        gpu.upload(gpu.slices, slices);
        gpu.upload(gpu.holdings, holdings);
        gpu.reserve(gpu.pnl, largestTile * rowBytes, MTLResourceStorageModePrivate);
        const std::size_t totalCount = portfolio.accountCount * scenarioCount;
        gpu.reserve(gpu.totals, totalCount * 2 * sizeof(float), MTLResourceStorageModeShared);
        std::memset(gpu.totals.contents, 0, totalCount * 2 * sizeof(float));

        // A command buffer per tile, because the system stops one that runs for seconds.
        const auto width = static_cast<std::uint32_t>(scenarioCount);
        NSMutableArray<id<MTLCommandBuffer>>* const submitted = [NSMutableArray new];
        for (const auto& tile : tiles)
        {
            id<MTLCommandBuffer> const commands = [gpu.queue commandBuffer];
            id<MTLComputeCommandEncoder> const encoder = [commands computeCommandEncoder];
            if (&tile == &tiles.front())
            {
                [encoder setBuffer:gpu.instruments offset:0 atIndex:0];
                Implementation::dispatch(encoder, gpu.baseValues, instruments.size(), 1);
            }
            [encoder setBuffer:gpu.instruments offset:tile.firstInstrument * sizeof(GpuInstrument) atIndex:0];
            for (NSUInteger i = 0; i < 3; ++i)
            {
                [encoder setBuffer:gpu.shocks[i] offset:0 atIndex:1 + i];
            }
            [encoder setBuffer:gpu.pnl offset:0 atIndex:4];
            [encoder setBytes:&width length:sizeof(width) atIndex:5];
            Implementation::dispatch(encoder, gpu.unitPnl, scenarioCount, tile.instrumentCount);

            [encoder setBuffer:gpu.slices offset:tile.firstSlice * sizeof(AccountSlice) atIndex:0];
            [encoder setBuffer:gpu.holdings offset:0 atIndex:1];
            [encoder setBuffer:gpu.pnl offset:0 atIndex:2];
            [encoder setBuffer:gpu.totals offset:0 atIndex:3];
            [encoder setBytes:&width length:sizeof(width) atIndex:4];
            Implementation::dispatch(encoder, gpu.accountPnl, scenarioCount, tile.sliceCount);
            [encoder endEncoding];
            [commands commit];
            [submitted addObject:commands];
        }
        // All of them, even after a failure: none may still use the buffers when this returns.
        NSError* error = nil;
        bool failed = false;
        for (id<MTLCommandBuffer> const commands in submitted)
        {
            [commands waitUntilCompleted];
            if (commands.status != MTLCommandBufferStatusCompleted && !failed)
            {
                failed = true;
                error = commands.error;
            }
        }
        if (failed)
        {
            fail("the GPU did not finish", error);
        }

        const auto* const totals = static_cast<const float*>(gpu.totals.contents);
        for (std::size_t account = 0; account < portfolio.accountCount; ++account)
        {
            const auto target = result.account(account);
            const float* const source = totals + 2 * account * scenarioCount;
            for (std::size_t scenario = 0; scenario < scenarioCount; ++scenario)
            {
                target[scenario] =
                    static_cast<double>(source[2 * scenario]) + static_cast<double>(source[2 * scenario + 1]);
            }
        }
    }
    return result;
}

} // namespace org::limitless::riskeron
