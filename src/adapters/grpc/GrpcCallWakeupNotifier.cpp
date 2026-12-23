#include "adapters/grpc/GrpcCallWakeupNotifier.hpp"

#include <chrono>
#include <utility>

#include <grpcpp/client_context.h>
#include <trantor/utils/Logger.h>

namespace communication::adapters::grpc {

using domain::CommunicationError;

GrpcCallWakeupNotifier::GrpcCallWakeupNotifier(
    std::shared_ptr<::grpc::Channel> channel,
    std::chrono::milliseconds deadline
) : stub_(::notification::v1::NotificationService::NewStub(std::move(channel))),
    deadline_(deadline) {}

std::expected<void, CommunicationError> GrpcCallWakeupNotifier::SendWakeup(
    const domain::PrincipalId& recipient,
    ports::CallWakeupKind kind,
    const domain::CallId& call_id,
    const domain::ConversationId& conversation_id,
    const domain::OrderNumber& order_number,
    const domain::PrincipalId& caller,
    std::chrono::system_clock::time_point expires_at
) {
    ::notification::v1::SendCallWakeupRequest request;
    request.set_recipient_principal_id(recipient.Value());
    request.set_kind(
        kind == ports::CallWakeupKind::kIncoming
            ? ::notification::v1::CALL_WAKEUP_KIND_INCOMING
            : ::notification::v1::CALL_WAKEUP_KIND_CANCELLED
    );
    request.set_call_id(call_id.Value());
    request.set_conversation_id(conversation_id.Value());
    request.set_order_number(order_number.Value());
    request.set_caller_principal_id(caller.Value());
    request.set_expires_at_ms(
        std::chrono::duration_cast<std::chrono::milliseconds>(expires_at.time_since_epoch()).count()
    );

    ::notification::v1::SendCallWakeupResponse response;
    ::grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + deadline_);

    const ::grpc::Status status = stub_->SendCallWakeup(&context, request, &response);
    if (!status.ok()) {
        LOG_WARN << "notification service failed call wakeup for " << call_id.Value() << ": "
                 << status.error_code() << " " << status.error_message();
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    if (!response.accepted()) {
        LOG_WARN << "notification service rejected call wakeup for " << call_id.Value() << ": "
                 << response.error().error_code();
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    return {};
}

}  // namespace communication::adapters::grpc
