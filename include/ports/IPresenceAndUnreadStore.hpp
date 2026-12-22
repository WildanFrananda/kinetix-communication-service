#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::ports {

class IPresenceAndUnreadStore {
  public:
    virtual ~IPresenceAndUnreadStore() = default;

    IPresenceAndUnreadStore(const IPresenceAndUnreadStore&) = delete;
    IPresenceAndUnreadStore& operator=(const IPresenceAndUnreadStore&) = delete;
    IPresenceAndUnreadStore(IPresenceAndUnreadStore&&) = delete;
    IPresenceAndUnreadStore& operator=(IPresenceAndUnreadStore&&) = delete;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> RecordSessionConnected(
        const domain::PrincipalId& principal,
        std::string_view client_id
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> RecordSessionDisconnected(
        const domain::PrincipalId& principal,
        std::string_view client_id
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> TouchPresence(
        const domain::PrincipalId& principal
    ) = 0;

    [[nodiscard]] virtual std::expected<bool, domain::CommunicationError> IsOnline(
        const domain::PrincipalId& principal
    ) = 0;

    [[nodiscard]] virtual std::expected<std::int64_t, domain::CommunicationError> IncrementUnread(
        const domain::PrincipalId& principal,
        const domain::ConversationId& conversation,
        std::int64_t message_sent_at_ms = 0
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> SetUnread(
        const domain::PrincipalId& principal,
        const domain::ConversationId& conversation,
        std::int64_t count,
        std::int64_t watermark_ms = 0
    ) = 0;

    [[nodiscard]] virtual std::expected<std::optional<std::int64_t>, domain::CommunicationError>
    GetUnread(
        const domain::PrincipalId& principal,
        const domain::ConversationId& conversation
    ) = 0;

  protected:
    IPresenceAndUnreadStore() = default;
};

}  // namespace communication::ports
