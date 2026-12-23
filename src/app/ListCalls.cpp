#include "app/ListCalls.hpp"

#include <algorithm>
#include <optional>
#include <utility>

#include "domain/CallId.hpp"
#include "domain/ConversationId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::Call;
using domain::CallId;
using domain::CommunicationError;
using domain::ConversationId;
using domain::PrincipalId;

ListCalls::ListCalls(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::ICallRepository> calls
) : conversations_(std::move(conversations)), calls_(std::move(calls)) {}

std::expected<std::vector<Call>, CommunicationError> ListCalls::Execute(
    std::string_view requester,
    std::string_view conversation_id,
    std::string_view before,
    std::size_t limit
) {
    const auto who = PrincipalId::From(requester);
    const auto where = ConversationId::From(conversation_id);
    if (!who || !where) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    std::optional<CallId> cursor;
    if (!before.empty()) {
        cursor = CallId::From(before);
        if (!cursor) {
            return std::unexpected(CommunicationError::kMalformedInput);
        }
    }

    auto found = conversations_->FindById(*where);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value()) {
        return std::unexpected(CommunicationError::kConversationNotFound);
    }
    if (!(*found)->Includes(*who)) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }

    const std::size_t page = limit == 0 ? kDefaultPage : std::min(limit, kMaxPage);
    return calls_->ListInConversation(*where, cursor, page);
}

}  // namespace communication::app
