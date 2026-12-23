#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "communication/v1/call.pb.h"
#include "communication/v1/chat.pb.h"
#include "domain/Call.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/IceCandidateData.hpp"
#include "domain/IceServerConfig.hpp"
#include "domain/Message.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/ReadState.hpp"
#include "ports/ICallSignalingBroadcaster.hpp"

#include "app/ConversationView.hpp"
#include "app/GetCall.hpp"

namespace communication::adapters::wire {

[[nodiscard]] ::communication::v1::ChatMessage ToProto(const domain::Message& message);

[[nodiscard]] ::communication::v1::ReadState ToProto(const domain::ReadState& state);

[[nodiscard]] ::communication::v1::ConversationSummary ToProto(
    const app::ConversationView& view,
    const domain::PrincipalId& seen_by
);

[[nodiscard]] ::communication::v1::ReadReceiptEvent ToReadReceiptEvent(
    const domain::ReadState& state,
    std::optional<std::int64_t> reader_unread_count
);

[[nodiscard]] ::communication::v1::CallState ToProto(domain::CallState state) noexcept;

[[nodiscard]] ::communication::v1::CallEndReason ToProto(domain::CallEndReason reason) noexcept;

[[nodiscard]] domain::CallEndReason FromProto(::communication::v1::CallEndReason reason) noexcept;

[[nodiscard]] ::communication::v1::IceTransportPolicy ToProto(
    domain::IceTransportPolicy policy
) noexcept;

[[nodiscard]] ::communication::v1::IceServerConfig ToProto(const domain::IceServerConfig& config);

[[nodiscard]] ::communication::v1::IceCandidate ToProto(const domain::IceCandidateData& candidate);

[[nodiscard]] ::communication::v1::CallRecord ToProto(const domain::Call& call);

[[nodiscard]] ::communication::v1::CallEvent ToProto(const ports::CallSignal& signal);

[[nodiscard]] ::communication::v1::GetCallResponse ToProto(const app::CallView& view);

[[nodiscard]] std::string SerializeBinary(const google::protobuf::Message& message);

[[nodiscard]] std::expected<std::string, domain::CommunicationError> ToProtoJson(
    const google::protobuf::Message& message
);

[[nodiscard]] std::expected<::communication::v1::OpenConversationRequest, domain::CommunicationError>
ParseOpenConversationJson(std::string_view json);

[[nodiscard]] std::expected<::communication::v1::MintIceServersRequest, domain::CommunicationError>
ParseMintIceServersJson(std::string_view json);

[[nodiscard]] std::string ErrorJson(domain::CommunicationError error);

}  // namespace communication::adapters::wire
