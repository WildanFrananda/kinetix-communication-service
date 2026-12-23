#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include "ports/ICallRepository.hpp"

#include "adapters/persistence/DatabasePool.hpp"

namespace communication::adapters::persistence {

class PostgresCallRepository final : public ports::ICallRepository {
  public:
    explicit PostgresCallRepository(std::shared_ptr<DatabasePool> pool);

    [[nodiscard]] std::expected<ports::CreateCallResult, domain::CommunicationError> Create(
        const domain::Call& call
    ) override;

    [[nodiscard]] std::expected<std::optional<domain::Call>, domain::CommunicationError> FindById(
        const domain::CallId& id
    ) override;

    [[nodiscard]] std::expected<std::optional<domain::Call>, domain::CommunicationError>
    FindByClientId(
        const domain::PrincipalId& caller,
        const domain::ClientCallId& client_call_id
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> Update(
        const domain::Call& call
    ) override;

    [[nodiscard]] std::expected<std::vector<domain::Call>, domain::CommunicationError>
    ListInConversation(
        const domain::ConversationId& conversation,
        const std::optional<domain::CallId>& before,
        std::size_t limit
    ) override;

    [[nodiscard]] std::expected<std::vector<domain::Call>, domain::CommunicationError>
    FindExpiredRinging(
        std::chrono::system_clock::time_point started_before,
        std::size_t limit
    ) override;

    [[nodiscard]] std::expected<std::vector<domain::Call>, domain::CommunicationError>
    FindExpiredActive(
        std::chrono::system_clock::time_point answered_before,
        std::size_t limit
    ) override;

  private:
    std::shared_ptr<DatabasePool> pool_;
};

}  // namespace communication::adapters::persistence
