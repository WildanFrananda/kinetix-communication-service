#pragma once

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include <grpcpp/channel.h>

#include "common/v1/common.pb.h"
#include "fleet/v1/fleet.grpc.pb.h"
#include "order/v1/order.grpc.pb.h"

#include "domain/CommunicationError.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IClock.hpp"
#include "ports/IOrderCallAuthorizer.hpp"

namespace communication::adapters::grpc {

struct OrderCallContext {
    bool found{false};
    ::common::v1::OrderStatus status{::common::v1::ORDER_STATUS_UNSPECIFIED};
    std::string customer_principal_id;
    std::string merchant_principal_id;
};

struct DispatchCallContext {
    bool found{false};
    ::fleet::v1::DispatchCallStatus status{::fleet::v1::DISPATCH_CALL_STATUS_UNSPECIFIED};
    std::string courier_principal_id;
    std::optional<std::chrono::system_clock::time_point> delivered_at;
};

class GrpcOrderCallAuthorizer final : public ports::IOrderCallAuthorizer {
  public:
    static constexpr std::chrono::seconds kDefaultCourierGraceWindow{1800};

    GrpcOrderCallAuthorizer(
        std::shared_ptr<::grpc::Channel> order_channel,
        std::shared_ptr<::grpc::Channel> matching_channel,
        std::shared_ptr<ports::IClock> clock,
        std::chrono::milliseconds deadline,
        std::chrono::seconds courier_grace_window = kDefaultCourierGraceWindow
    );

    [[nodiscard]] std::expected<bool, domain::CommunicationError> IsCallPermitted(
        const domain::OrderNumber& order_number,
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee
    ) override;

    [[nodiscard]] static bool IsActiveOrderStatus(::common::v1::OrderStatus status) noexcept;

    [[nodiscard]] static bool EvaluateBuyerSellerEligibility(
        const OrderCallContext& order_ctx,
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee
    ) noexcept;

    [[nodiscard]] static bool EvaluateCourierEligibility(
        const OrderCallContext& order_ctx,
        const DispatchCallContext& dispatch_ctx,
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee,
        std::chrono::system_clock::time_point now,
        std::chrono::seconds courier_grace_window
    ) noexcept;

  private:
    std::unique_ptr<::order::v1::OrderService::Stub> order_stub_;
    std::unique_ptr<::fleet::v1::CourierTelemetryService::Stub> matching_stub_;
    std::shared_ptr<ports::IClock> clock_;
    std::chrono::milliseconds deadline_;
    std::chrono::seconds courier_grace_window_;
};

}  // namespace communication::adapters::grpc
