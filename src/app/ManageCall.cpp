#include "app/ManageCall.hpp"

#include <utility>

#include "domain/CallId.hpp"
#include "domain/ClientCallId.hpp"
#include "domain/ConversationId.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/SdpPayload.hpp"
#include "domain/SessionId.hpp"

namespace communication::app {

using domain::Call;
using domain::CallEndReason;
using domain::CallId;
using domain::CallState;
using domain::ClientCallId;
using domain::CommunicationError;
using domain::ConversationId;
using domain::IceCandidateData;
using domain::PrincipalId;
using domain::SdpPayload;
using domain::SessionId;

ManageCall::ManageCall(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::ICallRepository> calls,
    std::shared_ptr<ports::ICallRuntimeStore> runtime,
    std::shared_ptr<ports::IOrderCallAuthorizer> authorizer,
    std::shared_ptr<ports::IIceServerProvider> ice_provider,
    std::shared_ptr<ports::ICallSignalingBroadcaster> broadcaster,
    std::shared_ptr<ports::ICallWakeupNotifier> wakeup,
    std::shared_ptr<ports::IIdentifierSource> identifiers,
    std::shared_ptr<ports::IClock> clock
) : conversations_(std::move(conversations)),
    calls_(std::move(calls)),
    runtime_(std::move(runtime)),
    authorizer_(std::move(authorizer)),
    ice_provider_(std::move(ice_provider)),
    broadcaster_(std::move(broadcaster)),
    wakeup_(std::move(wakeup)),
    identifiers_(std::move(identifiers)),
    clock_(std::move(clock)) {}

std::expected<CallCommandResult, CommunicationError> ManageCall::StartCall(
    std::string_view caller,
    std::string_view conversation_id,
    std::string_view client_call_id,
    std::string_view caller_session_id,
    std::string_view sdp_offer
) {
    const auto from = PrincipalId::From(caller);
    const auto conv_id = ConversationId::From(conversation_id);
    const auto client_id = ClientCallId::From(client_call_id);
    const auto session_id = SessionId::From(caller_session_id);
    const auto offer = SdpPayload::From(sdp_offer);
    if (!from || !conv_id || !client_id || !session_id || !offer) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto existing_by_client = calls_->FindByClientId(*from, *client_id);
    if (!existing_by_client) {
        return std::unexpected(existing_by_client.error());
    }
    if (existing_by_client->has_value()) {
        if ((*existing_by_client)->Conversation() != *conv_id) {
            return std::unexpected(CommunicationError::kMalformedInput);
        }
        std::optional<domain::IceServerConfig> ice;
        if (!domain::IsTerminal((*existing_by_client)->State())) {
            if (auto minted = ice_provider_->Mint(*from)) {
                ice = std::move(*minted);
            }
        }
        return CallCommandResult{
            .call = std::move(**existing_by_client),
            .duplicate = true,
            .ice = std::move(ice),
        };
    }

    auto found_conv = conversations_->FindById(*conv_id);
    if (!found_conv) {
        return std::unexpected(found_conv.error());
    }
    if (!found_conv->has_value()) {
        return std::unexpected(CommunicationError::kConversationNotFound);
    }
    const auto& conversation = **found_conv;
    if (!conversation.Includes(*from)) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }
    if (!conversation.AboutOrder().has_value()) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    const auto callee = conversation.CounterpartOf(*from);
    if (!callee) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }

    auto permitted = authorizer_->IsCallPermitted(*conversation.AboutOrder(), *from, *callee);
    if (!permitted) {
        return std::unexpected(permitted.error());
    }
    if (!*permitted) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    auto rate_ok = runtime_->CheckAndRecordStartRate(*from, kMaxStartsPerWindow, kStartRateWindow);
    if (!rate_ok) {
        return std::unexpected(rate_ok.error());
    }
    if (!*rate_ok) {
        return std::unexpected(CommunicationError::kRateLimited);
    }

    const auto now = clock_->Now();
    auto candidate = Call::Start(
        identifiers_->NewCallId(),
        conversation.Id(),
        *conversation.AboutOrder(),
        *from,
        *callee,
        *client_id,
        *session_id,
        now
    );
    if (!candidate) {
        return std::unexpected(candidate.error());
    }

    auto lock = runtime_->AcquireActiveCall(*from, *callee, candidate->Id(), kActiveCallLockTtl);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    if (*lock == ports::CallLockOutcome::kBusy) {
        return std::unexpected(CommunicationError::kCalleeBusy);
    }

    auto created = calls_->Create(*candidate);
    if (!created) {
        static_cast<void>(runtime_->ReleaseActiveCall(*from, *callee, candidate->Id()));
        return std::unexpected(created.error());
    }

    if (!created->created) {
        static_cast<void>(runtime_->ReleaseActiveCall(*from, *callee, candidate->Id()));
        if (created->call.Conversation() != *conv_id) {
            return std::unexpected(CommunicationError::kMalformedInput);
        }
        std::optional<domain::IceServerConfig> ice;
        if (!domain::IsTerminal(created->call.State())) {
            if (auto minted = ice_provider_->Mint(*from)) {
                ice = std::move(*minted);
            }
        }
        return CallCommandResult{
            .call = std::move(created->call),
            .duplicate = true,
            .ice = std::move(ice),
        };
    }

    const auto ring_expires = now + kRingTimeout;
    static_cast<void>(runtime_->StoreOffer(created->call.Id(), *offer, kOfferEphemeralTtl));

    static_cast<void>(broadcaster_->PublishCallSignal(
        *callee,
        ports::CallSignal{
            .kind = ports::CallSignalKind::kIncoming,
            .call = created->call,
            .from_session_id = session_id->Value(),
            .target_session_id = {},
            .sdp = offer->Value(),
            .ice_candidate = std::nullopt,
            .expires_at = ring_expires,
            .expiry_seconds = static_cast<std::uint32_t>(kRingTimeout.count()),
        }
    ));

    static_cast<void>(wakeup_->SendWakeup(
        *callee,
        ports::CallWakeupKind::kIncoming,
        created->call.Id(),
        created->call.Conversation(),
        created->call.Order(),
        *from,
        ring_expires
    ));

    std::optional<domain::IceServerConfig> ice;
    if (auto minted = ice_provider_->Mint(*from)) {
        ice = std::move(*minted);
    }

    return CallCommandResult{
        .call = std::move(created->call),
        .duplicate = false,
        .ice = std::move(ice),
    };
}

std::expected<CallCommandResult, CommunicationError> ManageCall::RingCall(
    std::string_view callee,
    std::string_view call_id,
    std::string_view callee_session_id
) {
    const auto who = PrincipalId::From(callee);
    const auto id = CallId::From(call_id);
    const auto session = SessionId::From(callee_session_id);
    if (!who || !id || !session) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found = calls_->FindById(*id);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value() || !(*found)->Includes(*who)) {
        return std::unexpected(CommunicationError::kCallNotFound);
    }
    if ((*found)->Callee() != *who) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    auto next = (*found)->MarkRinging();
    if (!next) {
        return std::unexpected(next.error());
    }

    if (next->State() != (*found)->State()) {
        auto saved = calls_->Update(*next);
        if (!saved) {
            return std::unexpected(saved.error());
        }
    }

    static_cast<void>(broadcaster_->PublishCallSignal(
        next->Caller(),
        ports::CallSignal{
            .kind = ports::CallSignalKind::kRinging,
            .call = *next,
            .from_session_id = session->Value(),
            .target_session_id = next->CallerSession().Value(),
            .sdp = std::nullopt,
            .ice_candidate = std::nullopt,
            .expires_at = std::nullopt,
            .expiry_seconds = static_cast<std::uint32_t>(kRingTimeout.count()),
        }
    ));

    return CallCommandResult{.call = std::move(*next), .duplicate = false, .ice = std::nullopt};
}

std::expected<CallCommandResult, CommunicationError> ManageCall::AcceptCall(
    std::string_view callee,
    std::string_view call_id,
    std::string_view callee_session_id,
    std::string_view sdp_answer
) {
    const auto who = PrincipalId::From(callee);
    const auto id = CallId::From(call_id);
    const auto session = SessionId::From(callee_session_id);
    const auto answer = SdpPayload::From(sdp_answer);
    if (!who || !id || !session || !answer) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found = calls_->FindById(*id);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value() || !(*found)->Includes(*who)) {
        return std::unexpected(CommunicationError::kCallNotFound);
    }
    if ((*found)->Callee() != *who) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    auto next = (*found)->Accept(*session, clock_->Now());
    if (!next) {
        return std::unexpected(next.error());
    }

    auto saved = calls_->Update(*next);
    if (!saved) {
        return std::unexpected(saved.error());
    }

    static_cast<void>(runtime_->ClearCallEphemeral(next->Id()));

    static_cast<void>(broadcaster_->PublishCallSignal(
        next->Caller(),
        ports::CallSignal{
            .kind = ports::CallSignalKind::kAccepted,
            .call = *next,
            .from_session_id = session->Value(),
            .target_session_id = next->CallerSession().Value(),
            .sdp = answer->Value(),
            .ice_candidate = std::nullopt,
            .expires_at = std::nullopt,
            .expiry_seconds = 30,
        }
    ));

    static_cast<void>(broadcaster_->PublishCallSignal(
        next->Callee(),
        ports::CallSignal{
            .kind = ports::CallSignalKind::kAnsweredElsewhere,
            .call = *next,
            .from_session_id = session->Value(),
            .target_session_id = {},
            .sdp = std::nullopt,
            .ice_candidate = std::nullopt,
            .expires_at = std::nullopt,
            .expiry_seconds = 30,
        }
    ));

    std::optional<domain::IceServerConfig> ice;
    if (auto minted = ice_provider_->Mint(*who)) {
        ice = std::move(*minted);
    }

    return CallCommandResult{.call = std::move(*next), .duplicate = false, .ice = std::move(ice)};
}

std::expected<CallCommandResult, CommunicationError> ManageCall::RejectCall(
    std::string_view callee,
    std::string_view call_id,
    std::string_view callee_session_id
) {
    const auto who = PrincipalId::From(callee);
    const auto id = CallId::From(call_id);
    const auto session = SessionId::From(callee_session_id);
    if (!who || !id || !session) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found = calls_->FindById(*id);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value() || !(*found)->Includes(*who)) {
        return std::unexpected(CommunicationError::kCallNotFound);
    }
    if ((*found)->Callee() != *who) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    auto next = (*found)->Reject(clock_->Now());
    if (!next) {
        return std::unexpected(next.error());
    }

    auto saved = calls_->Update(*next);
    if (!saved) {
        return std::unexpected(saved.error());
    }

    static_cast<void>(runtime_->ReleaseActiveCall(next->Caller(), next->Callee(), next->Id()));
    static_cast<void>(runtime_->ClearCallEphemeral(next->Id()));

    static_cast<void>(broadcaster_->PublishCallSignal(
        next->Caller(),
        ports::CallSignal{
            .kind = ports::CallSignalKind::kRejected,
            .call = *next,
            .from_session_id = session->Value(),
            .target_session_id = next->CallerSession().Value(),
            .sdp = std::nullopt,
            .ice_candidate = std::nullopt,
            .expires_at = std::nullopt,
            .expiry_seconds = 30,
        }
    ));

    static_cast<void>(broadcaster_->PublishCallSignal(
        next->Callee(),
        ports::CallSignal{
            .kind = ports::CallSignalKind::kAnsweredElsewhere,
            .call = *next,
            .from_session_id = session->Value(),
            .target_session_id = {},
            .sdp = std::nullopt,
            .ice_candidate = std::nullopt,
            .expires_at = std::nullopt,
            .expiry_seconds = 30,
        }
    ));

    return CallCommandResult{.call = std::move(*next), .duplicate = false, .ice = std::nullopt};
}

std::expected<CallCommandResult, CommunicationError> ManageCall::CancelCall(
    std::string_view caller,
    std::string_view call_id
) {
    const auto who = PrincipalId::From(caller);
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
    if ((*found)->Caller() != *who) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    const auto now = clock_->Now();
    auto next = (*found)->Cancel(now);
    if (!next) {
        return std::unexpected(next.error());
    }

    auto saved = calls_->Update(*next);
    if (!saved) {
        return std::unexpected(saved.error());
    }

    static_cast<void>(runtime_->ReleaseActiveCall(next->Caller(), next->Callee(), next->Id()));
    static_cast<void>(runtime_->ClearCallEphemeral(next->Id()));

    static_cast<void>(broadcaster_->PublishCallSignal(
        next->Callee(),
        ports::CallSignal{
            .kind = ports::CallSignalKind::kCancelled,
            .call = *next,
            .from_session_id = next->CallerSession().Value(),
            .target_session_id = {},
            .sdp = std::nullopt,
            .ice_candidate = std::nullopt,
            .expires_at = std::nullopt,
            .expiry_seconds = 30,
        }
    ));

    static_cast<void>(wakeup_->SendWakeup(
        next->Callee(),
        ports::CallWakeupKind::kCancelled,
        next->Id(),
        next->Conversation(),
        next->Order(),
        next->Caller(),
        now + std::chrono::seconds{30}
    ));

    return CallCommandResult{.call = std::move(*next), .duplicate = false, .ice = std::nullopt};
}

std::expected<CallCommandResult, CommunicationError> ManageCall::EndCall(
    std::string_view actor,
    std::string_view call_id,
    CallEndReason reason
) {
    const auto who = PrincipalId::From(actor);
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

    const auto now = clock_->Now();
    auto next = (*found)->End(reason, now);
    if (!next) {
        return std::unexpected(next.error());
    }

    auto saved = calls_->Update(*next);
    if (!saved) {
        return std::unexpected(saved.error());
    }

    static_cast<void>(runtime_->ReleaseActiveCall(next->Caller(), next->Callee(), next->Id()));
    static_cast<void>(runtime_->ClearCallEphemeral(next->Id()));

    if (const auto counterpart = next->CounterpartOf(*who)) {
        const std::string target_session =
            (*counterpart == next->Caller())
                ? next->CallerSession().Value()
                : (next->CalleeSession().has_value() ? next->CalleeSession()->Value() : std::string());
        static_cast<void>(broadcaster_->PublishCallSignal(
            *counterpart,
            ports::CallSignal{
                .kind = ports::CallSignalKind::kEnded,
                .call = *next,
                .from_session_id = {},
                .target_session_id = target_session,
                .sdp = std::nullopt,
                .ice_candidate = std::nullopt,
                .expires_at = std::nullopt,
                .expiry_seconds = 30,
            }
        ));
    }

    return CallCommandResult{.call = std::move(*next), .duplicate = false, .ice = std::nullopt};
}

std::expected<CallCommandResult, CommunicationError> ManageCall::RelayIceCandidate(
    std::string_view actor,
    std::string_view call_id,
    std::string_view session_id,
    std::string_view candidate,
    std::string_view sdp_mid,
    std::int32_t sdp_mline_index
) {
    const auto who = PrincipalId::From(actor);
    const auto id = CallId::From(call_id);
    const auto session = SessionId::From(session_id);
    const auto parsed_candidate = IceCandidateData::From(candidate, sdp_mid, sdp_mline_index);
    if (!who || !id || !session || !parsed_candidate) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found = calls_->FindById(*id);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value() || !(*found)->Includes(*who)) {
        return std::unexpected(CommunicationError::kCallNotFound);
    }
    const auto& call = **found;
    if (domain::IsTerminal(call.State())) {
        return std::unexpected(CommunicationError::kInvalidCallState);
    }

    if ((call.State() == CallState::kInitiated || call.State() == CallState::kRinging) &&
        call.Caller() == *who) {
        static_cast<void>(runtime_->AppendEarlyIceCandidate(
            call.Id(),
            *parsed_candidate,
            kOfferEphemeralTtl,
            kMaxEarlyIceCandidates
        ));
    }

    const auto counterpart = call.CounterpartOf(*who);
    if (!counterpart) {
        return std::unexpected(CommunicationError::kCallNotFound);
    }

    const std::string target_session =
        (*counterpart == call.Caller())
            ? call.CallerSession().Value()
            : (call.CalleeSession().has_value() ? call.CalleeSession()->Value() : std::string());

    static_cast<void>(broadcaster_->PublishCallSignal(
        *counterpart,
        ports::CallSignal{
            .kind = ports::CallSignalKind::kIceCandidate,
            .call = call,
            .from_session_id = session->Value(),
            .target_session_id = target_session,
            .sdp = std::nullopt,
            .ice_candidate = *parsed_candidate,
            .expires_at = std::nullopt,
            .expiry_seconds = 30,
        }
    ));

    return CallCommandResult{.call = call, .duplicate = false, .ice = std::nullopt};
}

std::size_t ManageCall::SweepExpiredCalls() {
    std::size_t transitioned = 0;
    const auto now = clock_->Now();

    if (auto ringing = calls_->FindExpiredRinging(now - kRingTimeout, kSweepBatchSize)) {
        for (const auto& call : *ringing) {
            auto missed = call.Miss(now);
            if (!missed) {
                continue;
            }
            if (!calls_->Update(*missed)) {
                continue;
            }
            ++transitioned;
            static_cast<void>(runtime_->ReleaseActiveCall(missed->Caller(), missed->Callee(), missed->Id()));
            static_cast<void>(runtime_->ClearCallEphemeral(missed->Id()));

            const ports::CallSignal caller_signal{
                .kind = ports::CallSignalKind::kEnded,
                .call = *missed,
                .from_session_id = {},
                .target_session_id = missed->CallerSession().Value(),
                .sdp = std::nullopt,
                .ice_candidate = std::nullopt,
                .expires_at = std::nullopt,
                .expiry_seconds = 30,
            };
            const ports::CallSignal callee_signal{
                .kind = ports::CallSignalKind::kEnded,
                .call = *missed,
                .from_session_id = {},
                .target_session_id = {},
                .sdp = std::nullopt,
                .ice_candidate = std::nullopt,
                .expires_at = std::nullopt,
                .expiry_seconds = 30,
            };
            static_cast<void>(broadcaster_->PublishCallSignal(missed->Caller(), caller_signal));
            static_cast<void>(broadcaster_->PublishCallSignal(missed->Callee(), callee_signal));
            static_cast<void>(wakeup_->SendWakeup(
                missed->Callee(),
                ports::CallWakeupKind::kCancelled,
                missed->Id(),
                missed->Conversation(),
                missed->Order(),
                missed->Caller(),
                now + std::chrono::seconds{30}
            ));
        }
    }

    if (auto active = calls_->FindExpiredActive(now - kMaxCallDuration, kSweepBatchSize)) {
        for (const auto& call : *active) {
            auto expired = call.ExpireMaxDuration(now);
            if (!expired) {
                continue;
            }
            if (!calls_->Update(*expired)) {
                continue;
            }
            ++transitioned;
            static_cast<void>(runtime_->ReleaseActiveCall(expired->Caller(), expired->Callee(), expired->Id()));
            static_cast<void>(runtime_->ClearCallEphemeral(expired->Id()));

            const ports::CallSignal caller_signal{
                .kind = ports::CallSignalKind::kEnded,
                .call = *expired,
                .from_session_id = {},
                .target_session_id = expired->CallerSession().Value(),
                .sdp = std::nullopt,
                .ice_candidate = std::nullopt,
                .expires_at = std::nullopt,
                .expiry_seconds = 30,
            };
            const ports::CallSignal callee_signal{
                .kind = ports::CallSignalKind::kEnded,
                .call = *expired,
                .from_session_id = {},
                .target_session_id =
                    expired->CalleeSession().has_value() ? expired->CalleeSession()->Value() : std::string(),
                .sdp = std::nullopt,
                .ice_candidate = std::nullopt,
                .expires_at = std::nullopt,
                .expiry_seconds = 30,
            };
            static_cast<void>(broadcaster_->PublishCallSignal(expired->Caller(), caller_signal));
            static_cast<void>(broadcaster_->PublishCallSignal(expired->Callee(), callee_signal));
        }
    }

    return transitioned;
}

}  // namespace communication::app
