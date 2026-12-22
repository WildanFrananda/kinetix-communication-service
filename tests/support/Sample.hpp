#pragma once

#include <chrono>
#include <optional>
#include <string_view>

#include "domain/ClientMessageId.hpp"
#include "domain/Conversation.hpp"
#include "domain/ConversationId.hpp"
#include "domain/Message.hpp"
#include "domain/MessageBody.hpp"
#include "domain/MessageId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/ReadState.hpp"

namespace communication::testing {

inline constexpr std::chrono::system_clock::time_point kNoon{std::chrono::seconds{1'758'000'000}};

[[nodiscard]] inline domain::PrincipalId Principal(std::string_view raw) {
    return *domain::PrincipalId::From(raw);
}

[[nodiscard]] inline domain::ConversationId ConversationId(std::string_view raw) {
    return *domain::ConversationId::From(raw);
}

[[nodiscard]] inline domain::MessageId MessageId(std::string_view raw) {
    return *domain::MessageId::From(raw);
}

[[nodiscard]] inline domain::ClientMessageId ClientMsgId(std::string_view raw) {
    return *domain::ClientMessageId::From(raw);
}

[[nodiscard]] inline domain::MessageBody Body(std::string_view raw) {
    return *domain::MessageBody::From(raw);
}

[[nodiscard]] inline domain::OrderNumber Order(std::string_view raw) {
    return *domain::OrderNumber::From(raw);
}

[[nodiscard]] inline domain::Conversation Conversation(
    std::string_view id,
    std::string_view first,
    std::string_view second,
    std::optional<domain::OrderNumber> about_order = std::nullopt
) {
    return *domain::Conversation::Between(
        ConversationId(id),
        Principal(first),
        Principal(second),
        std::move(about_order),
        kNoon
    );
}

[[nodiscard]] inline domain::Message Message(
    std::string_view id,
    std::string_view conversation,
    std::string_view sender,
    std::string_view client_msg_id,
    std::string_view body,
    std::chrono::system_clock::time_point sent_at = kNoon
) {
    return domain::Message(
        MessageId(id),
        ConversationId(conversation),
        Principal(sender),
        ClientMsgId(client_msg_id),
        Body(body),
        sent_at
    );
}

}  // namespace communication::testing
