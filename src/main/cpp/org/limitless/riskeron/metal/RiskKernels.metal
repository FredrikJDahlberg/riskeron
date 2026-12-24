// The GPU side of MetalBackend. The build puts kernel/OptionKernel.hpp in front of this file, and MetalBackend compiles
// the two at run time with fast math off, which addCompensated() depends on.

using namespace org::limitless::riskeron::pricing;

struct Instrument
{
    OptionTerms terms;
    uint underlying;
};

// The part of an account's holdings that falls in the tile at hand.
struct AccountSlice
{
    uint account;
    uint firstHolding;
    uint endHolding;
};

struct Holding
{
    uint instrument; // within the tile
    float scale;
};

// Prices every instrument without a shock, with the very function that prices the shocks.
kernel void baseValues(device Instrument* instruments [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    const OptionTerms terms = instruments[index].terms;
    instruments[index].terms.baseValue = optionValue(terms, 0.0f, 0.0f, 1.0f);
}

// The P&L of one unit of each instrument of a tile: x is the scenario, y the instrument.
kernel void unitPnl(device const Instrument* instruments [[buffer(0)]],
                    device const float* spotLogReturn [[buffer(1)]],
                    device const float* spotReturn [[buffer(2)]],
                    device const float* volatilityFactor [[buffer(3)]],
                    device float* pnl [[buffer(4)]],
                    constant uint& scenarioCount [[buffer(5)]],
                    uint2 position [[thread_position_in_grid]])
{
    const uint shock = instruments[position.y].underlying * scenarioCount + position.x;
    const OptionTerms terms = instruments[position.y].terms;
    pnl[position.y * scenarioCount + position.x] =
        optionPnl(terms, spotLogReturn[shock], spotReturn[shock], volatilityFactor[shock]);
}

// Adds a term to a sum kept as its rounded value and what rounding has cost so far (Knuth's two-sum).
static float2 addCompensated(const float2 total, const float term)
{
    const float sum = total.x + term;
    const float added = sum - total.x;
    const float lost = (total.x - (sum - added)) + (term - added);
    return float2(sum, total.y + lost);
}

// Adds a tile's holdings to the accounts' running P&L: x is the scenario, y the slice.
kernel void accountPnl(device const AccountSlice* slices [[buffer(0)]],
                       device const Holding* holdings [[buffer(1)]],
                       device const float* pnl [[buffer(2)]],
                       device float2* totals [[buffer(3)]],
                       constant uint& scenarioCount [[buffer(4)]],
                       uint2 position [[thread_position_in_grid]])
{
    const AccountSlice slice = slices[position.y];
    const uint index = slice.account * scenarioCount + position.x;
    float2 total = totals[index];
    for (uint i = slice.firstHolding; i < slice.endHolding; ++i)
    {
        total = addCompensated(total, holdings[i].scale * pnl[holdings[i].instrument * scenarioCount + position.x]);
    }
    totals[index] = total;
}
