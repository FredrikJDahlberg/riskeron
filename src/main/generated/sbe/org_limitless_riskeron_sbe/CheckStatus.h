/* Generated SBE (Simple Binary Encoding) message codec */
#ifndef _ORG_LIMITLESS_RISKERON_SBE_CHECKSTATUS_CXX_H_
#define _ORG_LIMITLESS_RISKERON_SBE_CHECKSTATUS_CXX_H_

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

class CheckStatus
{
public:
    enum Value
    {
        OK = static_cast<std::uint8_t>(0),
        NO_RESULT = static_cast<std::uint8_t>(1),
        UNKNOWN_INSTRUMENT = static_cast<std::uint8_t>(2),
        NO_SHOCK = static_cast<std::uint8_t>(3),
        NO_PRICE = static_cast<std::uint8_t>(4),
        NULL_VALUE = static_cast<std::uint8_t>(255)
    };

    static CheckStatus::Value get(const std::uint8_t value)
    {
        switch (value)
        {
            case static_cast<std::uint8_t>(0): return OK;
            case static_cast<std::uint8_t>(1): return NO_RESULT;
            case static_cast<std::uint8_t>(2): return UNKNOWN_INSTRUMENT;
            case static_cast<std::uint8_t>(3): return NO_SHOCK;
            case static_cast<std::uint8_t>(4): return NO_PRICE;
            case static_cast<std::uint8_t>(255): return NULL_VALUE;
        }

        throw std::runtime_error("unknown value for enum CheckStatus [E103]");
    }

    static const char *c_str(const CheckStatus::Value value)
    {
        switch (value)
        {
            case OK: return "OK";
            case NO_RESULT: return "NO_RESULT";
            case UNKNOWN_INSTRUMENT: return "UNKNOWN_INSTRUMENT";
            case NO_SHOCK: return "NO_SHOCK";
            case NO_PRICE: return "NO_PRICE";
            case NULL_VALUE: return "NULL_VALUE";
        }

        throw std::runtime_error("unknown value for enum CheckStatus [E103]:");
    }

    template<typename CharT, typename Traits>
    friend std::basic_ostream<CharT, Traits> & operator << (
        std::basic_ostream<CharT, Traits> &os, CheckStatus::Value m)
    {
        return os << CheckStatus::c_str(m);
    }
};

}
}
}
}

#endif
