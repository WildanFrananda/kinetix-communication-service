#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include "domain/CommunicationError.hpp"
#include "domain/Conversation.hpp"
#include "domain/ConversationId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IConversationRepository.hpp"

#include "adapters/persistence/DatabasePool.hpp"

namespace communication::adapters::persistence {

class PostgresConversationRepository final : public ports::IConversationRepository {
  public:
    explicit PostgresConversationRepository(std::shared_ptr<DatabasePool> pool);

    [[nodiscard]] std::expected<void, domain::CommunicationError> Save(
        const domain::Conversation& conversation
    ) override;

    [[nodiscard]] std::expected<std::optional<domain::Conversation>, domain::CommunicationError>
    FindById(const domain::ConversationId& id) override;

    [[nodiscard]] std::expected<std::optional<domain::Conversation>, domain::CommunicationError>
    FindBetween(
        const domain::PrincipalId& first,
        const domain::PrincipalId& second,
        const std::optional<domain::OrderNumber>& about_order
    ) override;

    [[nodiscard]] std::expected<std::vector<domain::Conversation>, domain::CommunicationError>
    ListFor(const domain::PrincipalId& principal, std::size_t limit) override;

  private:
    std::shared_ptr<DatabasePool> pool_;
};

}  // namespace communication::adapters::persistence
