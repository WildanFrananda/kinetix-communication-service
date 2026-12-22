#pragma once

#include <chrono>
#include <utility>

#include "domain/ClientMessageId.hpp"
#include "domain/ConversationId.hpp"
#include "domain/MessageBody.hpp"
#include "domain/MessageId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::domain {

class Message {
  public:
    using TimePoint = std::chrono::system_clock::time_point;

    Message(
        MessageId id,
        ConversationId conversation,
        PrincipalId sender,
        ClientMessageId client_msg_id,
        MessageBody body,
        TimePoint sent_at
    ) : id_(std::move(id)),
        conversation_(std::move(conversation)),
        sender_(std::move(sender)),
        client_msg_id_(std::move(client_msg_id)),
        body_(std::move(body)),
        sent_at_(sent_at) {}

    [[nodiscard]] const MessageId& Id() const noexcept {
        return id_;
    }

    [[nodiscard]] const ConversationId& BelongsTo() const noexcept {
        return conversation_;
    }

    [[nodiscard]] const PrincipalId& Sender() const noexcept {
        return sender_;
    }

    [[nodiscard]] const ClientMessageId& ClientId() const noexcept {
        return client_msg_id_;
    }

    [[nodiscard]] const MessageBody& Body() const noexcept {
        return body_;
    }

    [[nodiscard]] TimePoint SentAt() const noexcept {
        return sent_at_;
    }

    [[nodiscard]] bool operator==(const Message& other) const noexcept = default;

  private:
    MessageId id_;
    ConversationId conversation_;
    PrincipalId sender_;
    ClientMessageId client_msg_id_;
    MessageBody body_;
    TimePoint sent_at_;
};

}  // namespace communication::domain
