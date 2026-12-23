#include "app/GetCall.hpp"

#include <utility>

#include "app/ManageCall.hpp"
#include "domain/CallId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::CallId;
using domain::CallState;
using domain::CommunicationError;
using domain::PrincipalId;

GetCall::GetCall(
    std::shared_ptr<ports::ICallRepository> calls,
    std::shared_ptr<ports::ICallRuntimeStore> runtime
) : calls_(std::move(calls)), runtime_(std::move(runtime)) {}

std::expected<CallView, CommunicationError> GetCall::Execute(
    std::string_view requester,
    std::string_view call_id
) {
    const auto who = PrincipalId::From(requester);
    const auto id = CallId::From(call_id);
    if (!who || !id) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found = calls_->FindById(*id);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value() || !(*found)->Includes(*who)) {
        return std::unexpected(CommunicationError::kCallNotFound);
    }

    CallView view{
        .call = std::move(**found),
        .sdp_offer = std::nullopt,
        .pending_ice_candidates = {},
        .ring_expires_at = (**found).StartedAt() + ManageCall::kRingTimeout,
    };

    if (view.call.State() == CallState::kInitiated || view.call.State() == CallState::kRinging) {
        if (auto offer = runtime_->GetOffer(view.call.Id())) {
            view.sdp_offer = std::move(*offer);
        }
        if (auto candidates = runtime_->GetEarlyIceCandidates(view.call.Id())) {
            view.pending_ice_candidates = std::move(*candidates);
        }
    }

    return view;
}

}  // namespace communication::app
