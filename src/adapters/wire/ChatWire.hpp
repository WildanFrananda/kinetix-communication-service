#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "communication/v1/chat.pb.h"
#include "domain/CommunicationError.hpp"
#include "domain/Message.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/ReadState.hpp"

#include "app/ConversationView.hpp"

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

[[nodiscard]] std::string SerializeBinary(const google::protobuf::Message& message);

[[nodiscard]] std::expected<std::string, domain::CommunicationError> ToProtoJson(
    const google::protobuf::Message& message
);

[[nodiscard]] std::expected<::communication::v1::OpenConversationRequest, domain::CommunicationError>
ParseOpenConversationJson(std::string_view json);

[[nodiscard]] std::string ErrorJson(domain::CommunicationError error);

}  // namespace communication::adapters::wire
