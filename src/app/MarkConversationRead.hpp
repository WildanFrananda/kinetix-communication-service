#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

#include "domain/CommunicationError.hpp"
#include "domain/ReadState.hpp"
#include "ports/IClock.hpp"
#include "ports/IConversationRepository.hpp"
#include "ports/IMessageBroadcaster.hpp"
#include "ports/IMessageRepository.hpp"
#include "ports/IPresenceAndUnreadStore.hpp"
#include "ports/IReadStateRepository.hpp"

namespace communication::app {

struct MarkedRead {
    domain::ReadState state;
    std::int64_t unread_count;
    bool advanced;
    bool receipt_broadcast;
};

class MarkConversationRead {
  public:
    MarkConversationRead(
        std::shared_ptr<ports::IConversationRepository> conversations,
        std::shared_ptr<ports::IMessageRepository> messages,
        std::shared_ptr<ports::IReadStateRepository> read_states,
        std::shared_ptr<ports::IMessageBroadcaster> broadcaster,
        std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
        std::shared_ptr<ports::IClock> clock
    );

    [[nodiscard]] std::expected<MarkedRead, domain::CommunicationError> Execute(
        std::string_view reader,
        std::string_view conversation,
        std::string_view last_read_message_id
    );

  private:
    std::shared_ptr<ports::IConversationRepository> conversations_;
    std::shared_ptr<ports::IMessageRepository> messages_;
    std::shared_ptr<ports::IReadStateRepository> read_states_;
    std::shared_ptr<ports::IMessageBroadcaster> broadcaster_;
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread_;
    std::shared_ptr<ports::IClock> clock_;
};

}  // namespace communication::app
