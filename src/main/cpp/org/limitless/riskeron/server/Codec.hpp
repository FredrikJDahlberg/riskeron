#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

#include "org_limitless_riskeron_sbe/AccountDefinition.h"
#include "org_limitless_riskeron_sbe/AccountStatusChange.h"
#include "org_limitless_riskeron_sbe/Fill.h"
#include "org_limitless_riskeron_sbe/FuturePrice.h"
#include "org_limitless_riskeron_sbe/InstrumentDefinition.h"
#include "org_limitless_riskeron_sbe/MarketData.h"
#include "org_limitless_riskeron_sbe/MarketStateChange.h"
#include "org_limitless_riskeron_sbe/MessageHeader.h"
#include "org_limitless_riskeron_sbe/OrderClosed.h"
#include "org_limitless_riskeron_sbe/RiskQuery.h"
#include "org_limitless_riskeron_sbe/RiskQueryReply.h"
#include "org_limitless_riskeron_sbe/RiskResult.h"
#include "org_limitless_riskeron_sbe/RiskRunCompleted.h"
#include "org_limitless_riskeron_sbe/RiskRunStarted.h"
#include "org_limitless_riskeron_sbe/ScenarioCorrelation.h"
#include "org_limitless_riskeron_sbe/ScenarioSet.h"
#include "org_limitless_riskeron_sbe/TradeCheck.h"
#include "org_limitless_riskeron_sbe/TradeCheckReply.h"

// Framing for the generated codecs, which only this directory includes.
namespace org::limitless::riskeron::server {

/** seqeron's limit for a payload, message header included. */
inline constexpr std::size_t MAX_MESSAGE_LENGTH = 8'874;

/** The payloadId of these messages in riskeron's topology. */
inline constexpr std::uint16_t RISK_PAYLOAD_ID = 8;

/** A message with its header. fill gets the encoder and sets every field. */
template<typename Message, typename Fill>
[[nodiscard]] std::vector<char> encoded(Fill&& fill)
{
    std::vector<char> bytes(MAX_MESSAGE_LENGTH);
    Message message;
    message.wrapAndApplyHeader(bytes.data(), 0, bytes.size());
    fill(message);
    bytes.resize(sbe::MessageHeader::encodedLength() + message.encodedLength());
    return bytes;
}

/** Reads a message's header. Everything here throws std::runtime_error for bytes that are not what they should be. */
class Decoder
{
  public:
    explicit Decoder(const std::span<const char> bytes) : m_bytes(bytes)
    {
        // The generated decoders take a pointer that is not const, but do not write.
        sbe::MessageHeader header(const_cast<char*>(bytes.data()), bytes.size());
        if (header.schemaId() != sbe::MessageHeader::sbeSchemaId())
        {
            throw std::runtime_error("another schema");
        }
        m_blockLength = header.blockLength();
        m_templateId = header.templateId();
        m_version = header.version();
    }

    [[nodiscard]] std::uint16_t templateId() const
    {
        return m_templateId;
    }

    template<typename Message>
    [[nodiscard]] Message decode() const
    {
        if (m_blockLength < requiredBlockLength<Message>())
        {
            throw std::runtime_error("block too short");
        }
        return Message(const_cast<char*>(m_bytes.data()), sbe::MessageHeader::encodedLength(), m_bytes.size(),
                       m_blockLength, m_version);
    }

  private:
    // A log can have messages from before a field was added. Such a field is then null.
    template<typename Message>
    [[nodiscard]] std::size_t requiredBlockLength() const
    {
        if constexpr (std::is_same_v<Message, sbe::TradeCheckReply>)
        {
            if (m_version < Message::decisionSinceVersion())
            {
                return Message::decisionEncodingOffset();
            }
        }
        if constexpr (std::is_same_v<Message, sbe::TradeCheckReply> || std::is_same_v<Message, sbe::RiskQueryReply>)
        {
            if (m_version < Message::marketStateSinceVersion())
            {
                return Message::marketStateEncodingOffset();
            }
        }
        if constexpr (std::is_same_v<Message, sbe::InstrumentDefinition> || std::is_same_v<Message, sbe::MarketData>)
        {
            if (m_version < Message::marketIdSinceVersion())
            {
                return Message::marketIdEncodingOffset();
            }
        }
        if constexpr (std::is_same_v<Message, sbe::Fill> || std::is_same_v<Message, sbe::TradeCheck>)
        {
            if (m_version < Message::orderIdSinceVersion())
            {
                return Message::orderIdEncodingOffset();
            }
        }
        return Message::sbeBlockLength();
    }

    std::span<const char> m_bytes;
    std::uint16_t m_blockLength;
    std::uint16_t m_templateId;
    std::uint16_t m_version;
};

/** A repeating group, whose elements must be as long as the fields read from them. */
template<typename Group>
[[nodiscard]] Group& checked(Group& group)
{
    if (group.sbeActingBlockLength() < Group::sbeBlockLength())
    {
        throw std::runtime_error("group element too short");
    }
    return group;
}

} // namespace org::limitless::riskeron::server
