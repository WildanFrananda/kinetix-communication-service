#pragma once

#include <chrono>
#include <expected>
#include <memory>

#include <grpcpp/channel.h>

#include "notification/v1/notification.grpc.pb.h"

#include "ports/ICallWakeupNotifier.hpp"

namespace communication::adapters::grpc {

class GrpcCallWakeupNotifier final : public ports::ICallWakeupNotifier {
  public:
    GrpcCallWakeupNotifier(
        std::shared_ptr<::grpc::Channel> channel,
        std::chrono::milliseconds deadline
    );

    [[nodiscard]] std::expected<void, domain::CommunicationError> SendWakeup(
        const domain::PrincipalId& recipient,
        ports::CallWakeupKind kind,
        const domain::CallId& call_id,
        const domain::ConversationId& conversation_id,
        const domain::OrderNumber& order_number,
        const domain::PrincipalId& caller,
        std::chrono::system_clock::time_point expires_at
    ) override;

  private:
    std::unique_ptr<::notification::v1::NotificationService::Stub> stub_;
    std::chrono::milliseconds deadline_;
};

}  // namespace communication::adapters::grpc
