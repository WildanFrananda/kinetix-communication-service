#include "app/OpenConversation.hpp"

#include <optional>
#include <utility>
#include <vector>

#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::CommunicationError;
using domain::Conversation;
using domain::OrderNumber;
using domain::PrincipalId;

OpenConversation::OpenConversation(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::IPrincipalDirectory> directory,
    std::shared_ptr<ports::IReadStateRepository> read_states,
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
    std::shared_ptr<ports::IIdentifierSource> identifiers,
    std::shared_ptr<ports::IClock> clock
) : conversations_(std::move(conversations)),
    directory_(std::move(directory)),
    read_states_(std::move(read_states)),
    presence_unread_(std::move(presence_unread)),
    identifiers_(std::move(identifiers)),
    clock_(std::move(clock)) {}

std::expected<ConversationView, CommunicationError> OpenConversation::Enrich(
    Conversation conversation,
    const PrincipalId& requester,
    bool is_new
) {
    std::int64_t unread = 0;
    std::optional<domain::MessageId> last_read;

    if (!is_new) {
        auto snapshots = read_states_->FindForPrincipal(requester, {conversation.Id()});
        if (!snapshots) {
            return std::unexpected(snapshots.error());
        }
        if (!snapshots->empty()) {
            unread = snapshots->front().unread_count;
            last_read = snapshots->front().last_read_message;
        }
    }

    bool counterpart_online = false;
    if (const auto counterpart = conversation.CounterpartOf(requester)) {
        const auto online = presence_unread_->IsOnline(*counterpart);
        if (online) {
            counterpart_online = *online;
        }
    }

    return ConversationView{
        .conversation = std::move(conversation),
        .unread_count = unread,
        .last_read_message = std::move(last_read),
        .counterpart_online = counterpart_online,
    };
}

std::expected<ConversationView, CommunicationError> OpenConversation::Execute(
    std::string_view requester,
    std::string_view counterpart,
    std::string_view about_order
) {
    const auto asked_by = PrincipalId::From(requester);
    const auto other = PrincipalId::From(counterpart);
    if (!asked_by || !other) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    std::optional<OrderNumber> order;
    if (!about_order.empty()) {
        order = OrderNumber::From(about_order);
        if (!order) {
            return std::unexpected(CommunicationError::kMalformedInput);
        }
    }

    auto existing = conversations_->FindBetween(*asked_by, *other, order);
    if (!existing) {
        return std::unexpected(existing.error());
    }
    if (existing->has_value()) {
        return Enrich(std::move(**existing), *asked_by, false);
    }

    for (const auto& principal : {*asked_by, *other}) {
        auto known = directory_->Exists(principal);
        if (!known) {
            return std::unexpected(known.error());
        }
        if (!*known) {
            return std::unexpected(CommunicationError::kUnknownPrincipal);
        }
    }

    auto conversation = Conversation::Between(
        identifiers_->NewConversationId(),
        *asked_by,
        *other,
        std::move(order),
        clock_->Now()
    );
    if (!conversation) {
        return std::unexpected(conversation.error());
    }

    auto saved = conversations_->Save(*conversation);
    if (saved) {
        return Enrich(std::move(*conversation), *asked_by, true);
    }

    if (saved.error() != CommunicationError::kConversationAlreadyExists) {
        return std::unexpected(saved.error());
    }

    auto theirs = conversations_->FindBetween(*asked_by, *other, conversation->AboutOrder());
    if (!theirs) {
        return std::unexpected(theirs.error());
    }
    if (!theirs->has_value()) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    return Enrich(std::move(**theirs), *asked_by, false);
}

}  // namespace communication::app
