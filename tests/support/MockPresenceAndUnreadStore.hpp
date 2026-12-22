#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include <gmock/gmock.h>

#include "ports/IPresenceAndUnreadStore.hpp"

namespace communication::testing {

class MockPresenceAndUnreadStore : public ports::IPresenceAndUnreadStore {
  public:
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        RecordSessionConnected,
        (const domain::PrincipalId&, std::string_view),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        RecordSessionDisconnected,
        (const domain::PrincipalId&, std::string_view),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        TouchPresence,
        (const domain::PrincipalId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<bool, domain::CommunicationError>),
        IsOnline,
        (const domain::PrincipalId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::int64_t, domain::CommunicationError>),
        IncrementUnread,
        (const domain::PrincipalId&, const domain::ConversationId&, std::int64_t),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        SetUnread,
        (const domain::PrincipalId&, const domain::ConversationId&, std::int64_t, std::int64_t),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::optional<std::int64_t>, domain::CommunicationError>),
        GetUnread,
        (const domain::PrincipalId&, const domain::ConversationId&),
        (override)
    );
};

}  // namespace communication::testing
