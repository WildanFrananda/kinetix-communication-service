#pragma once

#include <cstdint>
#include <expected>

#include <gmock/gmock.h>

#include "ports/IMessageBroadcaster.hpp"

namespace communication::testing {

class MockMessageBroadcaster : public ports::IMessageBroadcaster {
  public:
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        Publish,
        (const domain::Conversation&, const domain::Message&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        PublishReadReceipt,
        (const domain::Conversation&, const domain::ReadState&, std::int64_t),
        (override)
    );
};

}  // namespace communication::testing
