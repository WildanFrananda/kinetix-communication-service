#pragma once

#include <chrono>
#include <expected>
#include <vector>

#include <gmock/gmock.h>

#include "ports/IReadStateRepository.hpp"

namespace communication::testing {

class MockReadStateRepository : public ports::IReadStateRepository {
  public:
    MOCK_METHOD(
        (std::expected<ports::ReadAdvanceResult, domain::CommunicationError>),
        Advance,
        (const domain::ConversationId&,
         const domain::PrincipalId&,
         const domain::Message&,
         std::chrono::system_clock::time_point),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        MarkReceiptPublished,
        (const domain::ConversationId&, const domain::PrincipalId&, const domain::MessageId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::vector<ports::ConversationReadSnapshot>, domain::CommunicationError>),
        FindForPrincipal,
        (const domain::PrincipalId&, const std::vector<domain::ConversationId>&),
        (override)
    );
};

}  // namespace communication::testing
