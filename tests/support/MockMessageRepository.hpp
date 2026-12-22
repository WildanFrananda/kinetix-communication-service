#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <vector>

#include <gmock/gmock.h>

#include "ports/IMessageRepository.hpp"

namespace communication::testing {

class MockMessageRepository : public ports::IMessageRepository {
  public:
    MOCK_METHOD(
        (std::expected<ports::AppendResult, domain::CommunicationError>),
        Append,
        (const domain::Message&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::optional<domain::Message>, domain::CommunicationError>),
        FindInConversation,
        (const domain::ConversationId&, const domain::MessageId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::vector<domain::Message>, domain::CommunicationError>),
        ListIn,
        (const domain::ConversationId&, (const std::optional<domain::MessageId>&), std::size_t),
        (override)
    );
};

}  // namespace communication::testing
