#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <vector>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/Message.hpp"
#include "domain/MessageId.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/ReadState.hpp"

namespace communication::ports {

struct ReadAdvanceResult {
    domain::ReadState state;
    bool advanced{false};
    bool receipt_pending{false};
    std::int64_t unread_count{0};
    std::int64_t last_read_sent_at_ms{0};
};

struct ConversationReadSnapshot {
    domain::ConversationId conversation;
    std::optional<domain::MessageId> last_read_message;
    std::int64_t unread_count{0};
    std::int64_t watermark_ms{0};
};

class IReadStateRepository {
  public:
    virtual ~IReadStateRepository() = default;

    IReadStateRepository(const IReadStateRepository&) = delete;
    IReadStateRepository& operator=(const IReadStateRepository&) = delete;
    IReadStateRepository(IReadStateRepository&&) = delete;
    IReadStateRepository& operator=(IReadStateRepository&&) = delete;

    [[nodiscard]] virtual std::expected<ReadAdvanceResult, domain::CommunicationError> Advance(
        const domain::ConversationId& conversation,
        const domain::PrincipalId& reader,
        const domain::Message& up_to,
        std::chrono::system_clock::time_point updated_at
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> MarkReceiptPublished(
        const domain::ConversationId& conversation,
        const domain::PrincipalId& reader,
        const domain::MessageId& message_id
    ) = 0;

    [[nodiscard]] virtual std::expected<std::vector<ConversationReadSnapshot>, domain::CommunicationError>
    FindForPrincipal(
        const domain::PrincipalId& principal,
        const std::vector<domain::ConversationId>& conversations
    ) = 0;

  protected:
    IReadStateRepository() = default;
};

}  // namespace communication::ports
