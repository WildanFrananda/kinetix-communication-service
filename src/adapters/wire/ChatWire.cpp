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

::communication::v1::CallState ToProto(domain::CallState state) noexcept {
    switch (state) {
        case domain::CallState::kInitiated:
            return ::communication::v1::CALL_STATE_INITIATED;
        case domain::CallState::kRinging:
            return ::communication::v1::CALL_STATE_RINGING;
        case domain::CallState::kActive:
            return ::communication::v1::CALL_STATE_ACTIVE;
        case domain::CallState::kEnded:
            return ::communication::v1::CALL_STATE_ENDED;
        case domain::CallState::kRejected:
            return ::communication::v1::CALL_STATE_REJECTED;
        case domain::CallState::kCancelled:
            return ::communication::v1::CALL_STATE_CANCELLED;
        case domain::CallState::kMissed:
            return ::communication::v1::CALL_STATE_MISSED;
        case domain::CallState::kBusy:
            return ::communication::v1::CALL_STATE_BUSY;
        case domain::CallState::kFailed:
            return ::communication::v1::CALL_STATE_FAILED;
    }
    return ::communication::v1::CALL_STATE_UNSPECIFIED;
}

::communication::v1::CallEndReason ToProto(domain::CallEndReason reason) noexcept {
    switch (reason) {
        case domain::CallEndReason::kNone:
            return ::communication::v1::CALL_END_REASON_UNSPECIFIED;
        case domain::CallEndReason::kHangup:
            return ::communication::v1::CALL_END_REASON_HANGUP;
        case domain::CallEndReason::kRejected:
            return ::communication::v1::CALL_END_REASON_REJECTED;
        case domain::CallEndReason::kCancelled:
            return ::communication::v1::CALL_END_REASON_CANCELLED;
        case domain::CallEndReason::kMissed:
            return ::communication::v1::CALL_END_REASON_MISSED;
        case domain::CallEndReason::kBusy:
            return ::communication::v1::CALL_END_REASON_BUSY;
        case domain::CallEndReason::kFailed:
            return ::communication::v1::CALL_END_REASON_FAILED;
        case domain::CallEndReason::kMaxDuration:
            return ::communication::v1::CALL_END_REASON_MAX_DURATION;
    }
    return ::communication::v1::CALL_END_REASON_UNSPECIFIED;
}

domain::CallEndReason FromProto(::communication::v1::CallEndReason reason) noexcept {
    switch (reason) {
        case ::communication::v1::CALL_END_REASON_HANGUP:
            return domain::CallEndReason::kHangup;
        case ::communication::v1::CALL_END_REASON_REJECTED:
            return domain::CallEndReason::kRejected;
        case ::communication::v1::CALL_END_REASON_CANCELLED:
            return domain::CallEndReason::kCancelled;
        case ::communication::v1::CALL_END_REASON_MISSED:
            return domain::CallEndReason::kMissed;
        case ::communication::v1::CALL_END_REASON_BUSY:
            return domain::CallEndReason::kBusy;
        case ::communication::v1::CALL_END_REASON_FAILED:
            return domain::CallEndReason::kFailed;
        case ::communication::v1::CALL_END_REASON_MAX_DURATION:
            return domain::CallEndReason::kMaxDuration;
        case ::communication::v1::CALL_END_REASON_UNSPECIFIED:
        default:
            return domain::CallEndReason::kNone;
    }
}

::communication::v1::IceTransportPolicy ToProto(domain::IceTransportPolicy policy) noexcept {
    switch (policy) {
        case domain::IceTransportPolicy::kRelay:
            return ::communication::v1::ICE_TRANSPORT_POLICY_RELAY;
        case domain::IceTransportPolicy::kAll:
            return ::communication::v1::ICE_TRANSPORT_POLICY_ALL;
    }
    return ::communication::v1::ICE_TRANSPORT_POLICY_RELAY;
}

::communication::v1::IceServerConfig ToProto(const domain::IceServerConfig& config) {
    ::communication::v1::IceServerConfig out;
    for (const auto& entry : config.servers) {
        auto* server = out.add_ice_servers();
        for (const auto& url : entry.urls) {
            server->add_urls(url);
        }
        server->set_username(entry.username);
        server->set_credential(entry.credential);
    }
    out.set_transport_policy(ToProto(config.policy));
    out.set_expires_at_ms(Millis(config.expires_at));
    out.set_ttl_seconds(config.ttl_seconds);
    return out;
}

::communication::v1::IceCandidate ToProto(const domain::IceCandidateData& candidate) {
    ::communication::v1::IceCandidate out;
    out.set_candidate(candidate.candidate);
    out.set_sdp_mid(candidate.sdp_mid);
    out.set_sdp_mline_index(candidate.sdp_mline_index);
    return out;
}

::communication::v1::CallRecord ToProto(const domain::Call& call) {
    ::communication::v1::CallRecord out;
    out.set_id(call.Id().Value());
    out.set_conversation_id(call.Conversation().Value());
    out.set_order_number(call.Order().Value());
    out.set_caller(call.Caller().Value());
    out.set_callee(call.Callee().Value());
    out.set_state(ToProto(call.State()));
    out.set_end_reason(ToProto(call.EndReason()));
    out.set_started_at_ms(Millis(call.StartedAt()));
    if (call.AnsweredAt().has_value()) {
        out.set_answered_at_ms(Millis(*call.AnsweredAt()));
    }
    if (call.EndedAt().has_value()) {
        out.set_ended_at_ms(Millis(*call.EndedAt()));
    }
    out.set_duration_seconds(call.DurationSeconds());
    out.set_client_call_id(call.ClientId().Value());
    return out;
}

::communication::v1::CallEvent ToProto(const ports::CallSignal& signal) {
    ::communication::v1::CallEvent out;
    switch (signal.kind) {
        case ports::CallSignalKind::kIncoming:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_INCOMING);
            break;
        case ports::CallSignalKind::kRinging:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_RINGING);
            break;
        case ports::CallSignalKind::kAccepted:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_ACCEPTED);
            break;
        case ports::CallSignalKind::kRejected:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_REJECTED);
            break;
        case ports::CallSignalKind::kCancelled:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_CANCELLED);
            break;
        case ports::CallSignalKind::kEnded:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_ENDED);
            break;
        case ports::CallSignalKind::kIceCandidate:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_ICE_CANDIDATE);
            break;
        case ports::CallSignalKind::kAnsweredElsewhere:
            out.set_kind(::communication::v1::CALL_EVENT_KIND_ANSWERED_ELSEWHERE);
            break;
    }
    *out.mutable_call() = ToProto(signal.call);
    out.set_from_session_id(signal.from_session_id);
    out.set_target_session_id(signal.target_session_id);
    if (signal.sdp.has_value()) {
        out.set_sdp(*signal.sdp);
    }
    if (signal.ice_candidate.has_value()) {
        *out.mutable_ice_candidate() = ToProto(*signal.ice_candidate);
    }
    if (signal.expires_at.has_value()) {
        out.set_expires_at_ms(Millis(*signal.expires_at));
    }
    return out;
}

::communication::v1::GetCallResponse ToProto(const app::CallView& view) {
    ::communication::v1::GetCallResponse out;
    *out.mutable_call() = ToProto(view.call);
    if (view.sdp_offer.has_value()) {
        out.set_sdp_offer(*view.sdp_offer);
    }
    for (const auto& candidate : view.pending_ice_candidates) {
        *out.add_pending_ice_candidates() = ToProto(candidate);
    }
    out.set_ring_expires_at_ms(Millis(view.ring_expires_at));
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

std::expected<::communication::v1::MintIceServersRequest, domain::CommunicationError>
ParseMintIceServersJson(std::string_view json) {
    if (json.empty()) {
        return std::unexpected(domain::CommunicationError::kMalformedInput);
    }

    google::protobuf::util::JsonParseOptions options;
    options.ignore_unknown_fields = false;

    ::communication::v1::MintIceServersRequest request;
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
