/* Generated SBE (Simple Binary Encoding) message codec */
#ifndef _ORG_LIMITLESS_RISKERON_SBE_CHECKDECISION_CXX_H_
#define _ORG_LIMITLESS_RISKERON_SBE_CHECKDECISION_CXX_H_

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

class CheckDecision
{
public:
    enum Value
    {
        ACCEPTED = static_cast<std::uint8_t>(0),
        NO_FIGURES = static_cast<std::uint8_t>(1),
        UNKNOWN_ACCOUNT = static_cast<std::uint8_t>(2),
        ACCOUNT_BLOCKED = static_cast<std::uint8_t>(3),
        ACCOUNT_CLOSING_ONLY = static_cast<std::uint8_t>(4),
        VALUE_AT_RISK_LIMIT = static_cast<std::uint8_t>(5),
        EXPECTED_SHORTFALL_LIMIT = static_cast<std::uint8_t>(6),
        DUPLICATE_ORDER = static_cast<std::uint8_t>(7),
        NULL_VALUE = static_cast<std::uint8_t>(255)
    };

    static CheckDecision::Value get(const std::uint8_t value)
    {
        switch (value)
        {
            case static_cast<std::uint8_t>(0): return ACCEPTED;
            case static_cast<std::uint8_t>(1): return NO_FIGURES;
            case static_cast<std::uint8_t>(2): return UNKNOWN_ACCOUNT;
            case static_cast<std::uint8_t>(3): return ACCOUNT_BLOCKED;
            case static_cast<std::uint8_t>(4): return ACCOUNT_CLOSING_ONLY;
            case static_cast<std::uint8_t>(5): return VALUE_AT_RISK_LIMIT;
            case static_cast<std::uint8_t>(6): return EXPECTED_SHORTFALL_LIMIT;
            case static_cast<std::uint8_t>(7): return DUPLICATE_ORDER;
            case static_cast<std::uint8_t>(255): return NULL_VALUE;
        }

        throw std::runtime_error("unknown value for enum CheckDecision [E103]");
    }

    static const char *c_str(const CheckDecision::Value value)
    {
        switch (value)
        {
            case ACCEPTED: return "ACCEPTED";
            case NO_FIGURES: return "NO_FIGURES";
            case UNKNOWN_ACCOUNT: return "UNKNOWN_ACCOUNT";
            case ACCOUNT_BLOCKED: return "ACCOUNT_BLOCKED";
            case ACCOUNT_CLOSING_ONLY: return "ACCOUNT_CLOSING_ONLY";
            case VALUE_AT_RISK_LIMIT: return "VALUE_AT_RISK_LIMIT";
            case EXPECTED_SHORTFALL_LIMIT: return "EXPECTED_SHORTFALL_LIMIT";
            case DUPLICATE_ORDER: return "DUPLICATE_ORDER";
            case NULL_VALUE: return "NULL_VALUE";
        }

        throw std::runtime_error("unknown value for enum CheckDecision [E103]:");
    }

    template<typename CharT, typename Traits>
    friend std::basic_ostream<CharT, Traits> & operator << (
        std::basic_ostream<CharT, Traits> &os, CheckDecision::Value m)
    {
        return os << CheckDecision::c_str(m);
    }
};

}
}
}
}

#endif
