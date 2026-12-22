#pragma once

#include <expected>
#include <memory>
#include <string_view>

#include "domain/CommunicationError.hpp"
#include "ports/IClock.hpp"
#include "ports/IConversationRepository.hpp"
#include "ports/IIdentifierSource.hpp"
#include "ports/IPresenceAndUnreadStore.hpp"
#include "ports/IPrincipalDirectory.hpp"
#include "ports/IReadStateRepository.hpp"

#include "app/ConversationView.hpp"

namespace communication::app {

class OpenConversation {
  public:
    OpenConversation(
        std::shared_ptr<ports::IConversationRepository> conversations,
        std::shared_ptr<ports::IPrincipalDirectory> directory,
        std::shared_ptr<ports::IReadStateRepository> read_states,
        std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
        std::shared_ptr<ports::IIdentifierSource> identifiers,
        std::shared_ptr<ports::IClock> clock
    );

    [[nodiscard]] std::expected<ConversationView, domain::CommunicationError> Execute(
        std::string_view requester,
        std::string_view counterpart,
        std::string_view about_order
    );

  private:
    [[nodiscard]] std::expected<ConversationView, domain::CommunicationError> Enrich(
        domain::Conversation conversation,
        const domain::PrincipalId& requester,
        bool is_new
    );

    std::shared_ptr<ports::IConversationRepository> conversations_;
    std::shared_ptr<ports::IPrincipalDirectory> directory_;
    std::shared_ptr<ports::IReadStateRepository> read_states_;
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread_;
    std::shared_ptr<ports::IIdentifierSource> identifiers_;
    std::shared_ptr<ports::IClock> clock_;
};

}  // namespace communication::app
