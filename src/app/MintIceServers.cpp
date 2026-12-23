#include "app/MintIceServers.hpp"

#include <utility>

#include "domain/CallId.hpp"
#include "domain/ConversationId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::CallId;
using domain::CommunicationError;
using domain::ConversationId;
using domain::IceServerConfig;
using domain::PrincipalId;

MintIceServers::MintIceServers(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::ICallRepository> calls,
    std::shared_ptr<ports::IOrderCallAuthorizer> authorizer,
    std::shared_ptr<ports::IIceServerProvider> ice_provider
) : conversations_(std::move(conversations)),
    calls_(std::move(calls)),
    authorizer_(std::move(authorizer)),
    ice_provider_(std::move(ice_provider)) {}

std::expected<IceServerConfig, CommunicationError> MintIceServers::Execute(
    std::string_view requester,
    std::string_view conversation_id,
    std::string_view call_id
) {
    const auto who = PrincipalId::From(requester);
    const auto conv_id = ConversationId::From(conversation_id);
    if (!who || !conv_id) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found_conv = conversations_->FindById(*conv_id);
    if (!found_conv) {
        return std::unexpected(found_conv.error());
    }
    if (!found_conv->has_value()) {
        return std::unexpected(CommunicationError::kConversationNotFound);
    }
    const auto& conversation = **found_conv;
    if (!conversation.Includes(*who)) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }
    if (!conversation.AboutOrder().has_value()) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    const auto counterpart = conversation.CounterpartOf(*who);
    if (!counterpart) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }

    if (!call_id.empty()) {
        const auto parsed_call_id = CallId::From(call_id);
        if (!parsed_call_id) {
            return std::unexpected(CommunicationError::kMalformedInput);
        }
        auto found_call = calls_->FindById(*parsed_call_id);
        if (!found_call) {
            return std::unexpected(found_call.error());
        }
        if (!found_call->has_value() || !(*found_call)->Includes(*who) ||
            (*found_call)->Conversation() != conversation.Id()) {
            return std::unexpected(CommunicationError::kCallNotFound);
        }
        if (domain::IsTerminal((*found_call)->State())) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        return ice_provider_->Mint(*who);
    }

    auto permitted = authorizer_->IsCallPermitted(*conversation.AboutOrder(), *who, *counterpart);
    if (!permitted) {
        return std::unexpected(permitted.error());
    }
    if (!*permitted) {
        return std::unexpected(CommunicationError::kCallNotPermitted);
    }

    return ice_provider_->Mint(*who);
}

}  // namespace communication::app
