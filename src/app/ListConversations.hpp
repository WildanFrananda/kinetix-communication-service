#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <string_view>
#include <vector>

#include "domain/CommunicationError.hpp"
#include "ports/IConversationRepository.hpp"
#include "ports/IPresenceAndUnreadStore.hpp"
#include "ports/IReadStateRepository.hpp"

#include "app/ConversationView.hpp"

namespace communication::app {

class ListConversations {
  public:
    static constexpr std::size_t kMaxPage = 100;
    static constexpr std::size_t kDefaultPage = 50;

    ListConversations(
        std::shared_ptr<ports::IConversationRepository> conversations,
        std::shared_ptr<ports::IReadStateRepository> read_states,
        std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread
    );

    [[nodiscard]] std::expected<std::vector<ConversationView>, domain::CommunicationError> Execute(
        std::string_view requester,
        std::size_t limit
    );

  private:
    std::shared_ptr<ports::IConversationRepository> conversations_;
    std::shared_ptr<ports::IReadStateRepository> read_states_;
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread_;
};

}  // namespace communication::app
