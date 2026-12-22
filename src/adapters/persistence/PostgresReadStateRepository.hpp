#pragma once

#include <chrono>
#include <expected>
#include <memory>
#include <vector>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/Message.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IReadStateRepository.hpp"

#include "adapters/persistence/DatabasePool.hpp"

namespace communication::adapters::persistence {

class PostgresReadStateRepository final : public ports::IReadStateRepository {
  public:
    explicit PostgresReadStateRepository(std::shared_ptr<DatabasePool> pool);

    [[nodiscard]] std::expected<ports::ReadAdvanceResult, domain::CommunicationError> Advance(
        const domain::ConversationId& conversation,
        const domain::PrincipalId& reader,
        const domain::Message& up_to,
        std::chrono::system_clock::time_point updated_at
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> MarkReceiptPublished(
        const domain::ConversationId& conversation,
        const domain::PrincipalId& reader,
        const domain::MessageId& message_id
    ) override;

    [[nodiscard]] std::expected<std::vector<ports::ConversationReadSnapshot>, domain::CommunicationError>
    FindForPrincipal(
        const domain::PrincipalId& principal,
        const std::vector<domain::ConversationId>& conversations
    ) override;

  private:
    std::shared_ptr<DatabasePool> pool_;
};

}  // namespace communication::adapters::persistence
