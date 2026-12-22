#include "app/ListConversations.hpp"

#include <algorithm>
#include <unordered_map>
#include <utility>

#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::CommunicationError;
using domain::ConversationId;
using domain::PrincipalId;

ListConversations::ListConversations(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::IReadStateRepository> read_states,
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread
) : conversations_(std::move(conversations)),
    read_states_(std::move(read_states)),
    presence_unread_(std::move(presence_unread)) {}

std::expected<std::vector<ConversationView>, CommunicationError> ListConversations::Execute(
    std::string_view requester,
    std::size_t limit
) {
    const auto asked_by = PrincipalId::From(requester);
    if (!asked_by) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    const std::size_t page = limit == 0 ? kDefaultPage : std::min(limit, kMaxPage);
    auto listed = conversations_->ListFor(*asked_by, page);
    if (!listed) {
        return std::unexpected(listed.error());
    }

    if (listed->empty()) {
        return std::vector<ConversationView>{};
    }

    std::vector<ConversationId> ids;
    ids.reserve(listed->size());
    for (const auto& conversation : *listed) {
        ids.push_back(conversation.Id());
    }

    auto snapshots = read_states_->FindForPrincipal(*asked_by, ids);
    if (!snapshots) {
        return std::unexpected(snapshots.error());
    }

    std::unordered_map<std::string, ports::ConversationReadSnapshot> by_conversation;
    by_conversation.reserve(snapshots->size());
    for (auto& snapshot : *snapshots) {
        auto key = snapshot.conversation.Value();
        by_conversation.emplace(std::move(key), std::move(snapshot));
    }

    std::vector<ConversationView> views;
    views.reserve(listed->size());
    for (auto& conversation : *listed) {
        std::int64_t unread = 0;
        std::optional<domain::MessageId> last_read;

        if (const auto found = by_conversation.find(conversation.Id().Value());
            found != by_conversation.end()) {
            unread = found->second.unread_count;
            last_read = found->second.last_read_message;
        }

        const auto cached = presence_unread_->GetUnread(*asked_by, conversation.Id());
        if (cached && !cached->has_value()) {
            static_cast<void>(presence_unread_->SetUnread(*asked_by, conversation.Id(), unread));
        } else if (cached && cached->has_value() && **cached != unread) {
            static_cast<void>(presence_unread_->SetUnread(*asked_by, conversation.Id(), unread));
        }

        bool counterpart_online = false;
        if (const auto counterpart = conversation.CounterpartOf(*asked_by)) {
            const auto online = presence_unread_->IsOnline(*counterpart);
            if (online) {
                counterpart_online = *online;
            }
        }

        views.push_back(ConversationView{
            .conversation = std::move(conversation),
            .unread_count = unread,
            .last_read_message = std::move(last_read),
            .counterpart_online = counterpart_online,
        });
    }

    return views;
}

}  // namespace communication::app
