/* Generated SBE (Simple Binary Encoding) message codec */
#ifndef _ORG_LIMITLESS_RISKERON_SBE_MARKETSTATE_CXX_H_
#define _ORG_LIMITLESS_RISKERON_SBE_MARKETSTATE_CXX_H_

#if !defined(__STDC_LIMIT_MACROS)
#  define __STDC_LIMIT_MACROS 1
#endif

#include <cstdint>
#include <iomanip>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <sstream>
#include <string>

#define SBE_NULLVALUE_INT8 (std::numeric_limits<std::int8_t>::min)()
#define SBE_NULLVALUE_INT16 (std::numeric_limits<std::int16_t>::min)()
#define SBE_NULLVALUE_INT32 (std::numeric_limits<std::int32_t>::min)()
#define SBE_NULLVALUE_INT64 (std::numeric_limits<std::int64_t>::min)()
#define SBE_NULLVALUE_UINT8 (std::numeric_limits<std::uint8_t>::max)()
#define SBE_NULLVALUE_UINT16 (std::numeric_limits<std::uint16_t>::max)()
#define SBE_NULLVALUE_UINT32 (std::numeric_limits<std::uint32_t>::max)()
#define SBE_NULLVALUE_UINT64 (std::numeric_limits<std::uint64_t>::max)()

namespace org {
namespace limitless {
namespace riskeron {
namespace sbe {

class MarketState
{
public:
    enum Value
    {
        UNKNOWN = static_cast<std::uint8_t>(0),
        OPEN = static_cast<std::uint8_t>(1),
        HALTED = static_cast<std::uint8_t>(2),
        CLOSED = static_cast<std::uint8_t>(3),
        DISCONNECTED = static_cast<std::uint8_t>(4),
        NULL_VALUE = static_cast<std::uint8_t>(255)
    };

    static MarketState::Value get(const std::uint8_t value)
    {
        switch (value)
        {
            case static_cast<std::uint8_t>(0): return UNKNOWN;
            case static_cast<std::uint8_t>(1): return OPEN;
            case static_cast<std::uint8_t>(2): return HALTED;
            case static_cast<std::uint8_t>(3): return CLOSED;
            case static_cast<std::uint8_t>(4): return DISCONNECTED;
            case static_cast<std::uint8_t>(255): return NULL_VALUE;
        }

        throw std::runtime_error("unknown value for enum MarketState [E103]");
    }

    static const char *c_str(const MarketState::Value value)
    {
        switch (value)
        {
            case UNKNOWN: return "UNKNOWN";
            case OPEN: return "OPEN";
            case HALTED: return "HALTED";
            case CLOSED: return "CLOSED";
            case DISCONNECTED: return "DISCONNECTED";
            case NULL_VALUE: return "NULL_VALUE";
        }

        throw std::runtime_error("unknown value for enum MarketState [E103]:");
    }

    template<typename CharT, typename Traits>
    friend std::basic_ostream<CharT, Traits> & operator << (
        std::basic_ostream<CharT, Traits> &os, MarketState::Value m)
    {
        return os << MarketState::c_str(m);
    }
};

}
}
}
}

#endif
