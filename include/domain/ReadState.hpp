#pragma once

#include <chrono>
#include <utility>

#include "domain/ConversationId.hpp"
#include "domain/MessageId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::domain {

class ReadState {
  public:
    using TimePoint = std::chrono::system_clock::time_point;

    ReadState(
        ConversationId conversation,
        PrincipalId reader,
        MessageId last_read_message,
        TimePoint updated_at
    ) : conversation_(std::move(conversation)),
        reader_(std::move(reader)),
        last_read_message_(std::move(last_read_message)),
        updated_at_(updated_at) {}

    [[nodiscard]] const ConversationId& Conversation() const noexcept {
        return conversation_;
    }

    [[nodiscard]] const PrincipalId& Reader() const noexcept {
        return reader_;
    }

    [[nodiscard]] const MessageId& LastReadMessage() const noexcept {
        return last_read_message_;
    }

    [[nodiscard]] TimePoint UpdatedAt() const noexcept {
        return updated_at_;
    }

    [[nodiscard]] bool operator==(const ReadState& other) const noexcept = default;

  private:
    ConversationId conversation_;
    PrincipalId reader_;
    MessageId last_read_message_;
    TimePoint updated_at_;
};

}  // namespace communication::domain
