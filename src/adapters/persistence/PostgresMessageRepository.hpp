#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/Message.hpp"
#include "domain/MessageId.hpp"
#include "ports/IMessageRepository.hpp"

#include "adapters/persistence/DatabasePool.hpp"

namespace communication::adapters::persistence {

class PostgresMessageRepository final : public ports::IMessageRepository {
  public:
    explicit PostgresMessageRepository(std::shared_ptr<DatabasePool> pool);

    [[nodiscard]] std::expected<ports::AppendResult, domain::CommunicationError> Append(
        const domain::Message& message
    ) override;

    [[nodiscard]] std::expected<std::optional<domain::Message>, domain::CommunicationError>
    FindInConversation(
        const domain::ConversationId& conversation,
        const domain::MessageId& message_id
    ) override;

    [[nodiscard]] std::expected<std::vector<domain::Message>, domain::CommunicationError> ListIn(
        const domain::ConversationId& conversation,
        const std::optional<domain::MessageId>& before,
        std::size_t limit
    ) override;

  private:
    std::shared_ptr<DatabasePool> pool_;
};

}  // namespace communication::adapters::persistence
