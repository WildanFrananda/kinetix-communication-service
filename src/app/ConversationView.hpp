#pragma once

#include <cstdint>
#include <optional>

#include "domain/Conversation.hpp"
#include "domain/MessageId.hpp"

namespace communication::app {

struct ConversationView {
    domain::Conversation conversation;
    std::int64_t unread_count{0};
    std::optional<domain::MessageId> last_read_message;
    bool counterpart_online{false};
};

}  // namespace communication::app
