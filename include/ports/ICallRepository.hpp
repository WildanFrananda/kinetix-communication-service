#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <vector>

#include "domain/Call.hpp"
#include "domain/CallId.hpp"
#include "domain/ClientCallId.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::ports {

struct CreateCallResult {
    domain::Call call;
    bool created{false};
};

class ICallRepository {
  public:
    virtual ~ICallRepository() = default;

    ICallRepository(const ICallRepository&) = delete;
    ICallRepository& operator=(const ICallRepository&) = delete;
    ICallRepository(ICallRepository&&) = delete;
    ICallRepository& operator=(ICallRepository&&) = delete;

    [[nodiscard]] virtual std::expected<CreateCallResult, domain::CommunicationError> Create(
        const domain::Call& call
    ) = 0;

    [[nodiscard]] virtual std::expected<std::optional<domain::Call>, domain::CommunicationError>
    FindById(const domain::CallId& id) = 0;

    [[nodiscard]] virtual std::expected<std::optional<domain::Call>, domain::CommunicationError>
    FindByClientId(
        const domain::PrincipalId& caller,
        const domain::ClientCallId& client_call_id
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> Update(
        const domain::Call& call
    ) = 0;

    [[nodiscard]] virtual std::expected<std::vector<domain::Call>, domain::CommunicationError>
    ListInConversation(
        const domain::ConversationId& conversation,
        const std::optional<domain::CallId>& before,
        std::size_t limit
    ) = 0;

    [[nodiscard]] virtual std::expected<std::vector<domain::Call>, domain::CommunicationError>
    FindExpiredRinging(
        std::chrono::system_clock::time_point started_before,
        std::size_t limit
    ) = 0;

    [[nodiscard]] virtual std::expected<std::vector<domain::Call>, domain::CommunicationError>
    FindExpiredActive(
        std::chrono::system_clock::time_point answered_before,
        std::size_t limit
    ) = 0;

  protected:
    ICallRepository() = default;
};

}  // namespace communication::ports
