#include "adapters/mqtt/MqttCommandDispatcher.hpp"

#include <utility>

#include <json/json.h>
#include <trantor/utils/Logger.h>

#include "communication/v1/call.pb.h"
#include "communication/v1/chat.pb.h"
#include "domain/CommunicationError.hpp"
#include "domain/PrincipalId.hpp"

#include "adapters/mqtt/MqttTopics.hpp"
#include "adapters/wire/ChatWire.hpp"

namespace communication::adapters::mqtt {
namespace {

using domain::CommunicationError;

[[nodiscard]] std::string ExternalErrorCode(
    CommunicationError error,
    CommunicationError not_participant_alias = CommunicationError::kConversationNotFound
) {
    if (error == CommunicationError::kNotAParticipant) {
        return std::string(domain::Describe(not_participant_alias));
    }
    return std::string(domain::Describe(error));
}

[[nodiscard]] std::string BoundCorrelation(std::string_view correlation) {
    if (correlation.size() <= MqttCommandDispatcher::kMaxCorrelationDataBytes) {
        return std::string(correlation);
    }
    return std::string(correlation.substr(0, MqttCommandDispatcher::kMaxCorrelationDataBytes));
}

[[nodiscard]] ReplyEnvelope MakeSendRefusal(
    std::string_view prefix,
    const domain::PrincipalId& sender,
    std::string correlation,
    CommunicationError error
) {
    correlation = BoundCorrelation(correlation);
    ::communication::v1::CommandReply envelope;
    envelope.set_correlation_id(correlation);
    auto* reply = envelope.mutable_send_message();
    reply->set_status(::communication::v1::COMMAND_STATUS_REFUSED);
    reply->set_error(ExternalErrorCode(error));
    return ReplyEnvelope{
        .topic = RepliesTopic(prefix, sender),
        .correlation_data = std::move(correlation),
        .payload = wire::SerializeBinary(envelope),
    };
}

[[nodiscard]] ReplyEnvelope MakeReadRefusal(
    std::string_view prefix,
    const domain::PrincipalId& reader,
    std::string correlation,
    CommunicationError error
) {
    correlation = BoundCorrelation(correlation);
    ::communication::v1::CommandReply envelope;
    envelope.set_correlation_id(correlation);
    auto* reply = envelope.mutable_mark_read();
    reply->set_status(::communication::v1::COMMAND_STATUS_REFUSED);
    reply->set_error(ExternalErrorCode(error));
    return ReplyEnvelope{
        .topic = RepliesTopic(prefix, reader),
        .correlation_data = std::move(correlation),
        .payload = wire::SerializeBinary(envelope),
    };
}

[[nodiscard]] ReplyEnvelope MakeCallRefusal(
    std::string_view prefix,
    const domain::PrincipalId& actor,
    std::string correlation,
    CommunicationError error,
    CommunicationError not_participant_alias = CommunicationError::kCallNotFound
) {
    correlation = BoundCorrelation(correlation);
    ::communication::v1::CommandReply envelope;
    envelope.set_correlation_id(correlation);
    auto* reply = envelope.mutable_call();
    reply->set_status(::communication::v1::CALL_COMMAND_STATUS_REFUSED);
    reply->set_error(ExternalErrorCode(error, not_participant_alias));
    return ReplyEnvelope{
        .topic = RepliesTopic(prefix, actor),
        .correlation_data = std::move(correlation),
        .payload = wire::SerializeBinary(envelope),
    };
}

[[nodiscard]] std::optional<Json::Value> ParseJson(std::string_view raw) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());

    Json::Value root;
    std::string errors;
    if (!reader->parse(raw.data(), raw.data() + raw.size(), &root, &errors) || !root.isObject()) {
        return std::nullopt;
    }
    return root;
}

}  // namespace

MqttCommandDispatcher::MqttCommandDispatcher(
    std::string topic_prefix,
    std::string service_username,
    std::shared_ptr<app::SendMessage> send_message,
    std::shared_ptr<app::MarkConversationRead> mark_read,
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
    std::shared_ptr<observability::Metrics> metrics,
    std::shared_ptr<app::ManageCall> manage_call
) : topic_prefix_(std::move(topic_prefix)),
    service_username_(std::move(service_username)),
    send_message_(std::move(send_message)),
    mark_read_(std::move(mark_read)),
    presence_unread_(std::move(presence_unread)),
    metrics_(std::move(metrics)),
    manage_call_(std::move(manage_call)) {}

DispatchDecision MqttCommandDispatcher::Handle(
    std::string_view topic,
    std::string_view payload,
    bool is_dup,
    std::string_view correlation_data
) {
    const auto parsed = ParseInboundTopic(topic_prefix_, topic);
    if (!parsed) {
        LOG_WARN << "ignoring inbound mqtt publish on unexpected topic: " << std::string(topic);
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    switch (parsed->kind) {
        case InboundTopicKind::kOutbox:
            return HandleOutbox(parsed->identifier, payload, is_dup, correlation_data);
        case InboundTopicKind::kRead:
            return HandleRead(parsed->identifier, payload, is_dup, correlation_data);
        case InboundTopicKind::kCall:
            return HandleCall(parsed->identifier, payload, is_dup, correlation_data);
        case InboundTopicKind::kClientConnected:
            return HandlePresence(true, parsed->identifier, payload);
        case InboundTopicKind::kClientDisconnected:
            return HandlePresence(false, parsed->identifier, payload);
    }
    return DispatchDecision{.send_puback = true, .reply = std::nullopt};
}

DispatchDecision MqttCommandDispatcher::HandleOutbox(
    std::string_view sender,
    std::string_view payload,
    bool is_dup,
    std::string_view correlation_data
) {
    if (is_dup && metrics_) {
        metrics_->IncOutboxRedelivered();
    }

    const auto sender_id = domain::PrincipalId::From(sender);
    if (!sender_id) {
        if (metrics_) {
            metrics_->IncOutboxRefused();
        }
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    if (correlation_data.size() > kMaxCorrelationDataBytes ||
        payload.empty() || payload.size() > kMaxOutboxPayloadBytes) {
        if (metrics_) {
            metrics_->IncOutboxRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeSendRefusal(
                topic_prefix_,
                *sender_id,
                BoundCorrelation(correlation_data),
                CommunicationError::kMalformedInput
            ),
        };
    }

    ::communication::v1::SendMessageCommand command;
    if (!command.ParseFromArray(payload.data(), static_cast<int>(payload.size()))) {
        if (metrics_) {
            metrics_->IncOutboxRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeSendRefusal(
                topic_prefix_,
                *sender_id,
                std::string(correlation_data),
                CommunicationError::kMalformedInput
            ),
        };
    }

    const std::string correlation = BoundCorrelation(
        correlation_data.empty() ? std::string_view(command.client_msg_id()) : correlation_data
    );

    const auto sent = send_message_->Execute(
        sender_id->Value(),
        command.conversation_id(),
        command.client_msg_id(),
        command.body()
    );

    if (!sent) {
        if (sent.error() == CommunicationError::kDependencyUnavailable) {
            if (metrics_) {
                metrics_->IncOutboxTransientError();
            }
            LOG_WARN << "withholding PUBACK for outbox message from " << sender_id->Value()
                     << " due to dependency outage";
            return DispatchDecision{.send_puback = false, .reply = std::nullopt};
        }

        if (metrics_) {
            metrics_->IncOutboxRefused();
        }
        if (sent.error() == CommunicationError::kNotAParticipant) {
            LOG_WARN << "refused outbox send: principal " << sender_id->Value()
                     << " is not a participant of " << command.conversation_id();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeSendRefusal(topic_prefix_, *sender_id, correlation, sent.error()),
        };
    }

    if (metrics_) {
        if (sent->duplicate) {
            metrics_->IncOutboxDuplicate();
        } else {
            metrics_->IncOutboxAccepted();
        }
    }

    ::communication::v1::CommandReply envelope;
    envelope.set_correlation_id(correlation);
    auto* reply = envelope.mutable_send_message();
    reply->set_status(::communication::v1::COMMAND_STATUS_ACCEPTED);
    *reply->mutable_message() = wire::ToProto(sent->message);
    reply->set_duplicate(sent->duplicate);
    reply->set_delivered_live(sent->broadcast);

    std::string encoded_reply = wire::SerializeBinary(envelope);
    if (encoded_reply.size() > kMaxReplyPayloadBytes) {
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeSendRefusal(
                topic_prefix_,
                *sender_id,
                correlation,
                CommunicationError::kMalformedInput
            ),
        };
    }

    return DispatchDecision{
        .send_puback = true,
        .reply = ReplyEnvelope{
            .topic = RepliesTopic(topic_prefix_, *sender_id),
            .correlation_data = correlation,
            .payload = std::move(encoded_reply),
        },
    };
}

DispatchDecision MqttCommandDispatcher::HandleRead(
    std::string_view reader,
    std::string_view payload,
    bool is_dup,
    std::string_view correlation_data
) {
    if (is_dup && metrics_) {
        metrics_->IncReadRedelivered();
    }

    const auto reader_id = domain::PrincipalId::From(reader);
    if (!reader_id) {
        if (metrics_) {
            metrics_->IncReadRefused();
        }
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    if (correlation_data.size() > kMaxCorrelationDataBytes ||
        payload.empty() || payload.size() > kMaxReadPayloadBytes) {
        if (metrics_) {
            metrics_->IncReadRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeReadRefusal(
                topic_prefix_,
                *reader_id,
                BoundCorrelation(correlation_data),
                CommunicationError::kMalformedInput
            ),
        };
    }

    ::communication::v1::MarkReadCommand command;
    if (!command.ParseFromArray(payload.data(), static_cast<int>(payload.size()))) {
        if (metrics_) {
            metrics_->IncReadRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeReadRefusal(
                topic_prefix_,
                *reader_id,
                std::string(correlation_data),
                CommunicationError::kMalformedInput
            ),
        };
    }

    const std::string correlation = BoundCorrelation(
        correlation_data.empty() ? std::string_view(command.client_req_id()) : correlation_data
    );

    const auto marked = mark_read_->Execute(
        reader_id->Value(),
        command.conversation_id(),
        command.last_read_message_id()
    );

    if (!marked) {
        if (marked.error() == CommunicationError::kDependencyUnavailable) {
            if (metrics_) {
                metrics_->IncReadTransientError();
            }
            LOG_WARN << "withholding PUBACK for read command from " << reader_id->Value()
                     << " due to dependency outage";
            return DispatchDecision{.send_puback = false, .reply = std::nullopt};
        }

        if (metrics_) {
            metrics_->IncReadRefused();
        }
        if (marked.error() == CommunicationError::kNotAParticipant) {
            LOG_WARN << "refused mark-read: principal " << reader_id->Value()
                     << " is not a participant of " << command.conversation_id();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeReadRefusal(topic_prefix_, *reader_id, correlation, marked.error()),
        };
    }

    if (metrics_) {
        if (marked->advanced) {
            metrics_->IncReadAccepted();
        } else {
            metrics_->IncReadStale();
        }
    }

    ::communication::v1::CommandReply envelope;
    envelope.set_correlation_id(correlation);
    auto* reply = envelope.mutable_mark_read();
    reply->set_status(::communication::v1::COMMAND_STATUS_ACCEPTED);
    *reply->mutable_read_state() = wire::ToProto(marked->state);
    reply->set_unread_count(marked->unread_count);
    reply->set_advanced(marked->advanced);

    std::string encoded_reply = wire::SerializeBinary(envelope);
    if (encoded_reply.size() > kMaxReplyPayloadBytes) {
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeReadRefusal(
                topic_prefix_,
                *reader_id,
                correlation,
                CommunicationError::kMalformedInput
            ),
        };
    }

    return DispatchDecision{
        .send_puback = true,
        .reply = ReplyEnvelope{
            .topic = RepliesTopic(topic_prefix_, *reader_id),
            .correlation_data = correlation,
            .payload = std::move(encoded_reply),
        },
    };
}

DispatchDecision MqttCommandDispatcher::HandleCall(
    std::string_view actor,
    std::string_view payload,
    bool is_dup,
    std::string_view correlation_data
) {
    if (is_dup && metrics_) {
        metrics_->IncCallRedelivered();
    }

    const auto actor_id = domain::PrincipalId::From(actor);
    if (!actor_id) {
        if (metrics_) {
            metrics_->IncCallRefused();
        }
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    if (!manage_call_) {
        if (metrics_) {
            metrics_->IncCallTransientError();
        }
        return DispatchDecision{.send_puback = false, .reply = std::nullopt};
    }

    if (correlation_data.size() > kMaxCorrelationDataBytes ||
        payload.empty() || payload.size() > kMaxCallPayloadBytes) {
        if (metrics_) {
            metrics_->IncCallRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeCallRefusal(
                topic_prefix_,
                *actor_id,
                BoundCorrelation(correlation_data),
                CommunicationError::kMalformedInput
            ),
        };
    }

    ::communication::v1::CallCommand command;
    if (!command.ParseFromArray(payload.data(), static_cast<int>(payload.size()))) {
        if (metrics_) {
            metrics_->IncCallRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeCallRefusal(
                topic_prefix_,
                *actor_id,
                std::string(correlation_data),
                CommunicationError::kMalformedInput
            ),
        };
    }

    const std::string correlation = BoundCorrelation(
        correlation_data.empty() ? std::string_view(command.client_req_id()) : correlation_data
    );

    const bool is_start =
        command.action_case() == ::communication::v1::CallCommand::kStart;
    const CommunicationError not_participant_alias = is_start
                                                         ? CommunicationError::kConversationNotFound
                                                         : CommunicationError::kCallNotFound;

    std::expected<app::CallCommandResult, CommunicationError> outcome =
        std::unexpected(CommunicationError::kMalformedInput);

    switch (command.action_case()) {
        case ::communication::v1::CallCommand::kStart: {
            const auto& start = command.start();
            outcome = manage_call_->StartCall(
                actor_id->Value(),
                start.conversation_id(),
                start.client_call_id(),
                start.caller_session_id(),
                start.sdp_offer()
            );
            break;
        }
        case ::communication::v1::CallCommand::kRing: {
            const auto& ring = command.ring();
            outcome = manage_call_->RingCall(
                actor_id->Value(),
                ring.call_id(),
                ring.callee_session_id()
            );
            break;
        }
        case ::communication::v1::CallCommand::kAccept: {
            const auto& accept = command.accept();
            outcome = manage_call_->AcceptCall(
                actor_id->Value(),
                accept.call_id(),
                accept.callee_session_id(),
                accept.sdp_answer()
            );
            break;
        }
        case ::communication::v1::CallCommand::kReject: {
            const auto& reject = command.reject();
            outcome = manage_call_->RejectCall(
                actor_id->Value(),
                reject.call_id(),
                reject.callee_session_id()
            );
            break;
        }
        case ::communication::v1::CallCommand::kCancel: {
            const auto& cancel = command.cancel();
            outcome = manage_call_->CancelCall(actor_id->Value(), cancel.call_id());
            break;
        }
        case ::communication::v1::CallCommand::kEnd: {
            const auto& end = command.end();
            outcome = manage_call_->EndCall(
                actor_id->Value(),
                end.call_id(),
                wire::FromProto(end.reason())
            );
            break;
        }
        case ::communication::v1::CallCommand::kIceCandidate: {
            const auto& ice = command.ice_candidate();
            if (ice.has_candidate()) {
                outcome = manage_call_->RelayIceCandidate(
                    actor_id->Value(),
                    ice.call_id(),
                    ice.session_id(),
                    ice.candidate().candidate(),
                    ice.candidate().sdp_mid(),
                    ice.candidate().sdp_mline_index()
                );
            }
            break;
        }
        case ::communication::v1::CallCommand::ACTION_NOT_SET:
            break;
    }

    if (!outcome) {
        if (outcome.error() == CommunicationError::kDependencyUnavailable) {
            if (metrics_) {
                metrics_->IncCallTransientError();
            }
            LOG_WARN << "withholding PUBACK for call command from " << actor_id->Value()
                     << " due to dependency outage";
            return DispatchDecision{.send_puback = false, .reply = std::nullopt};
        }

        if (metrics_) {
            metrics_->IncCallRefused();
        }
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeCallRefusal(
                topic_prefix_,
                *actor_id,
                correlation,
                outcome.error(),
                not_participant_alias
            ),
        };
    }

    if (metrics_) {
        if (outcome->duplicate) {
            metrics_->IncCallDuplicate();
        } else {
            metrics_->IncCallAccepted();
        }
    }

    ::communication::v1::CommandReply envelope;
    envelope.set_correlation_id(correlation);
    auto* reply = envelope.mutable_call();
    reply->set_status(::communication::v1::CALL_COMMAND_STATUS_ACCEPTED);
    *reply->mutable_call() = wire::ToProto(outcome->call);
    reply->set_duplicate(outcome->duplicate);
    if (outcome->ice.has_value()) {
        *reply->mutable_ice() = wire::ToProto(*outcome->ice);
    }

    std::string encoded_reply = wire::SerializeBinary(envelope);
    if (encoded_reply.size() > kMaxReplyPayloadBytes) {
        return DispatchDecision{
            .send_puback = true,
            .reply = MakeCallRefusal(
                topic_prefix_,
                *actor_id,
                correlation,
                CommunicationError::kMalformedInput,
                not_participant_alias
            ),
        };
    }

    return DispatchDecision{
        .send_puback = true,
        .reply = ReplyEnvelope{
            .topic = RepliesTopic(topic_prefix_, *actor_id),
            .correlation_data = correlation,
            .payload = std::move(encoded_reply),
        },
    };
}

DispatchDecision MqttCommandDispatcher::HandlePresence(
    bool connected,
    std::string_view topic_client_id,
    std::string_view payload
) {
    if (payload.empty() || payload.size() > kMaxPresencePayloadBytes) {
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    const auto doc = ParseJson(payload);
    if (!doc || !doc->isMember("username") || !(*doc)["username"].isString()) {
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    const std::string username = (*doc)["username"].asString();
    if (username.empty() || username == service_username_) {
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    const auto principal = domain::PrincipalId::From(username);
    if (!principal) {
        return DispatchDecision{.send_puback = true, .reply = std::nullopt};
    }

    std::string client_id(topic_client_id);
    if (doc->isMember("clientid") && (*doc)["clientid"].isString() &&
        !(*doc)["clientid"].asString().empty()) {
        client_id = (*doc)["clientid"].asString();
    }

    if (connected) {
        static_cast<void>(presence_unread_->RecordSessionConnected(*principal, client_id));
        if (metrics_) {
            metrics_->IncPresenceConnected();
        }
    } else {
        static_cast<void>(presence_unread_->RecordSessionDisconnected(*principal, client_id));
        if (metrics_) {
            metrics_->IncPresenceDisconnected();
        }
    }

    return DispatchDecision{.send_puback = true, .reply = std::nullopt};
}

}  // namespace communication::adapters::mqtt
