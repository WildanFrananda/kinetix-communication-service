#include "adapters/grpc/GrpcOrderCallAuthorizer.hpp"

#include <utility>

#include <grpcpp/client_context.h>
#include <trantor/utils/Logger.h>

namespace communication::adapters::grpc {
namespace {

using domain::CommunicationError;

[[nodiscard]] std::chrono::system_clock::time_point FromProtoTimestamp(
    const google::protobuf::Timestamp& ts
) {
    const auto duration =
        std::chrono::seconds(ts.seconds()) + std::chrono::nanoseconds(ts.nanos());
    return std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(duration)
    );
}

[[nodiscard]] bool IsOrderParty(const OrderCallContext& order_ctx, const domain::PrincipalId& p) {
    const auto& value = p.Value();
    return (!order_ctx.customer_principal_id.empty() && value == order_ctx.customer_principal_id) ||
           (!order_ctx.merchant_principal_id.empty() && value == order_ctx.merchant_principal_id);
}

}  // namespace

GrpcOrderCallAuthorizer::GrpcOrderCallAuthorizer(
    std::shared_ptr<::grpc::Channel> order_channel,
    std::shared_ptr<::grpc::Channel> matching_channel,
    std::shared_ptr<ports::IClock> clock,
    std::chrono::milliseconds deadline,
    std::chrono::seconds courier_grace_window
) : order_stub_(::order::v1::OrderService::NewStub(std::move(order_channel))),
    matching_stub_(::fleet::v1::CourierTelemetryService::NewStub(std::move(matching_channel))),
    clock_(std::move(clock)),
    deadline_(deadline),
    courier_grace_window_(courier_grace_window) {}

bool GrpcOrderCallAuthorizer::IsActiveOrderStatus(::common::v1::OrderStatus status) noexcept {
    switch (status) {
        case ::common::v1::ORDER_STATUS_PAID:
        case ::common::v1::ORDER_STATUS_RECEIVED:
        case ::common::v1::ORDER_STATUS_PACKING:
        case ::common::v1::ORDER_STATUS_PACKED:
        case ::common::v1::ORDER_STATUS_ASSIGNED:
        case ::common::v1::ORDER_STATUS_DISPATCHED:
        case ::common::v1::ORDER_STATUS_IN_TRANSIT:
        case ::common::v1::ORDER_STATUS_DELIVERED:
            return true;
        case ::common::v1::ORDER_STATUS_UNSPECIFIED:
        case ::common::v1::ORDER_STATUS_PENDING_PAYMENT:
        case ::common::v1::ORDER_STATUS_COMPLETED:
        case ::common::v1::ORDER_STATUS_CANCELLED:
        case ::common::v1::ORDER_STATUS_REFUNDED:
        default:
            return false;
    }
}

bool GrpcOrderCallAuthorizer::EvaluateBuyerSellerEligibility(
    const OrderCallContext& order_ctx,
    const domain::PrincipalId& caller,
    const domain::PrincipalId& callee
) noexcept {
    if (!order_ctx.found || !IsActiveOrderStatus(order_ctx.status)) {
        return false;
    }
    if (order_ctx.customer_principal_id.empty() || order_ctx.merchant_principal_id.empty()) {
        return false;
    }

    const bool caller_is_buyer = caller.Value() == order_ctx.customer_principal_id;
    const bool callee_is_seller = callee.Value() == order_ctx.merchant_principal_id;
    const bool caller_is_seller = caller.Value() == order_ctx.merchant_principal_id;
    const bool callee_is_buyer = callee.Value() == order_ctx.customer_principal_id;
    return (caller_is_buyer && callee_is_seller) || (caller_is_seller && callee_is_buyer);
}

bool GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
    const OrderCallContext& order_ctx,
    const DispatchCallContext& dispatch_ctx,
    const domain::PrincipalId& caller,
    const domain::PrincipalId& callee,
    std::chrono::system_clock::time_point now,
    std::chrono::seconds courier_grace_window
) noexcept {
    if (!order_ctx.found || !IsActiveOrderStatus(order_ctx.status)) {
        return false;
    }
    if (!dispatch_ctx.found || dispatch_ctx.courier_principal_id.empty()) {
        return false;
    }

    const bool caller_is_courier = caller.Value() == dispatch_ctx.courier_principal_id;
    const bool callee_is_courier = callee.Value() == dispatch_ctx.courier_principal_id;
    if (caller_is_courier == callee_is_courier) {
        return false;
    }

    const domain::PrincipalId& non_courier = caller_is_courier ? callee : caller;
    if (!IsOrderParty(order_ctx, non_courier)) {
        return false;
    }

    switch (dispatch_ctx.status) {
        case ::fleet::v1::DISPATCH_CALL_STATUS_ASSIGNED:
        case ::fleet::v1::DISPATCH_CALL_STATUS_PICKED_UP:
            return true;
        case ::fleet::v1::DISPATCH_CALL_STATUS_DELIVERED:
            return dispatch_ctx.delivered_at.has_value() &&
                   now <= (*dispatch_ctx.delivered_at + courier_grace_window);
        case ::fleet::v1::DISPATCH_CALL_STATUS_PENDING:
        case ::fleet::v1::DISPATCH_CALL_STATUS_CANCELLED:
        case ::fleet::v1::DISPATCH_CALL_STATUS_UNSPECIFIED:
        default:
            return false;
    }
}

std::expected<bool, CommunicationError> GrpcOrderCallAuthorizer::IsCallPermitted(
    const domain::OrderNumber& order_number,
    const domain::PrincipalId& caller,
    const domain::PrincipalId& callee
) {
    ::order::v1::GetOrderCallContextRequest order_req;
    order_req.set_order_number(order_number.Value());

    ::order::v1::GetOrderCallContextResponse order_resp;
    ::grpc::ClientContext order_rpc_ctx;
    order_rpc_ctx.set_deadline(std::chrono::system_clock::now() + deadline_);

    const ::grpc::Status order_status =
        order_stub_->GetOrderCallContext(&order_rpc_ctx, order_req, &order_resp);
    if (!order_status.ok()) {
        if (order_status.error_code() == ::grpc::StatusCode::NOT_FOUND) {
            return false;
        }
        LOG_ERROR << "order service could not verify call eligibility for " << order_number.Value()
                  << ": " << order_status.error_code() << " " << order_status.error_message();
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    const OrderCallContext order_ctx{
        .found = order_resp.found(),
        .status = order_resp.status(),
        .customer_principal_id = order_resp.customer_principal_id(),
        .merchant_principal_id = order_resp.merchant_principal_id(),
    };

    if (!order_ctx.found || !IsActiveOrderStatus(order_ctx.status)) {
        return false;
    }

    if (EvaluateBuyerSellerEligibility(order_ctx, caller, callee)) {
        return true;
    }

    if (!IsOrderParty(order_ctx, caller) && !IsOrderParty(order_ctx, callee)) {
        return false;
    }

    ::fleet::v1::GetDispatchCallContextRequest dispatch_req;
    dispatch_req.set_order_number(order_number.Value());

    ::fleet::v1::GetDispatchCallContextResponse dispatch_resp;
    ::grpc::ClientContext dispatch_rpc_ctx;
    dispatch_rpc_ctx.set_deadline(std::chrono::system_clock::now() + deadline_);

    const ::grpc::Status dispatch_status =
        matching_stub_->GetDispatchCallContext(&dispatch_rpc_ctx, dispatch_req, &dispatch_resp);
    if (!dispatch_status.ok()) {
        if (dispatch_status.error_code() == ::grpc::StatusCode::NOT_FOUND) {
            return false;
        }
        LOG_ERROR << "matching service could not verify courier call eligibility for "
                  << order_number.Value() << ": " << dispatch_status.error_code() << " "
                  << dispatch_status.error_message();
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    std::optional<std::chrono::system_clock::time_point> delivered_at;
    if (dispatch_resp.has_delivered_at()) {
        delivered_at = FromProtoTimestamp(dispatch_resp.delivered_at());
    }

    const DispatchCallContext dispatch_ctx{
        .found = dispatch_resp.found(),
        .status = dispatch_resp.status(),
        .courier_principal_id = dispatch_resp.courier_principal_id(),
        .delivered_at = delivered_at,
    };

    return EvaluateCourierEligibility(
        order_ctx,
        dispatch_ctx,
        caller,
        callee,
        clock_->Now(),
        courier_grace_window_
    );
}

}  // namespace communication::adapters::grpc
