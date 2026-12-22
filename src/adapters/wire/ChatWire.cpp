#include "adapters/wire/ChatWire.hpp"

#include <chrono>
#include <cstdint>

#include <google/protobuf/util/json_util.h>

namespace communication::adapters::wire {
namespace {

[[nodiscard]] std::int64_t Millis(std::chrono::system_clock::time_point at) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(at.time_since_epoch()).count();
}

template <typename Options>
void EnableAlwaysPrintDefaults(Options& options) {
    if constexpr (requires { options.always_print_fields_with_no_presence; }) {
        options.always_print_fields_with_no_presence = true;
    } else {
        options.always_print_primitive_fields = true;
    }
}

}  // namespace

::communication::v1::ChatMessage ToProto(const domain::Message& message) {
    ::communication::v1::ChatMessage out;
    out.set_id(message.Id().Value());
    out.set_conversation_id(message.BelongsTo().Value());
    out.set_sender(message.Sender().Value());
    out.set_body(message.Body().Value());
    out.set_sent_at_ms(Millis(message.SentAt()));
    out.set_client_msg_id(message.ClientId().Value());
    return out;
}

::communication::v1::ReadState ToProto(const domain::ReadState& state) {
    ::communication::v1::ReadState out;
    out.set_conversation_id(state.Conversation().Value());
    out.set_reader(state.Reader().Value());
    out.set_last_read_message_id(state.LastReadMessage().Value());
    out.set_updated_at_ms(Millis(state.UpdatedAt()));
    return out;
}

::communication::v1::ConversationSummary ToProto(
    const app::ConversationView& view,
    const domain::PrincipalId& seen_by
) {
    ::communication::v1::ConversationSummary out;
    out.set_id(view.conversation.Id().Value());
    out.set_started_at_ms(Millis(view.conversation.StartedAt()));
    out.set_unread_count(view.unread_count);
    out.set_counterpart_online(view.counterpart_online);

    if (const auto other = view.conversation.CounterpartOf(seen_by)) {
        out.set_counterpart(other->Value());
    }
    if (view.conversation.AboutOrder().has_value()) {
        out.set_order_number(view.conversation.AboutOrder()->Value());
    }
    if (view.last_read_message.has_value()) {
        out.set_last_read_message_id(view.last_read_message->Value());
    }
    return out;
}

::communication::v1::ReadReceiptEvent ToReadReceiptEvent(
    const domain::ReadState& state,
    std::optional<std::int64_t> reader_unread_count
) {
    ::communication::v1::ReadReceiptEvent out;
    *out.mutable_read_state() = ToProto(state);
    if (reader_unread_count.has_value()) {
        out.set_reader_unread_count(*reader_unread_count);
    }
    return out;
}

std::string SerializeBinary(const google::protobuf::Message& message) {
    std::string encoded;
    if (!message.SerializeToString(&encoded)) {
        return {};
    }
    return encoded;
}

std::expected<std::string, domain::CommunicationError> ToProtoJson(
    const google::protobuf::Message& message
) {
    google::protobuf::util::JsonPrintOptions options;
    EnableAlwaysPrintDefaults(options);

    std::string out;
    const auto status = google::protobuf::util::MessageToJsonString(message, &out, options);
    if (!status.ok()) {
        return std::unexpected(domain::CommunicationError::kCorruptRecord);
    }
    return out;
}

std::expected<::communication::v1::OpenConversationRequest, domain::CommunicationError>
ParseOpenConversationJson(std::string_view json) {
    if (json.empty()) {
        return std::unexpected(domain::CommunicationError::kMalformedInput);
    }

    google::protobuf::util::JsonParseOptions options;
    options.ignore_unknown_fields = false;

    ::communication::v1::OpenConversationRequest request;
    const std::string owned(json);
    const auto status = google::protobuf::util::JsonStringToMessage(owned, &request, options);
    if (!status.ok()) {
        return std::unexpected(domain::CommunicationError::kMalformedInput);
    }
    return request;
}

std::string ErrorJson(domain::CommunicationError error) {
    ::communication::v1::ErrorResponse payload;
    payload.set_error(std::string(domain::Describe(error)));
    auto encoded = ToProtoJson(payload);
    if (encoded) {
        return *encoded;
    }
    return R"({"error":"internal_error"})";
}

}  // namespace communication::adapters::wire
