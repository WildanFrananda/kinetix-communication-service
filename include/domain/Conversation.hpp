#pragma once

#include <array>
#include <chrono>
#include <expected>
#include <optional>
#include <utility>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::domain {

class Conversation {
  public:
    using TimePoint = std::chrono::system_clock::time_point;

    [[nodiscard]] static std::expected<Conversation, CommunicationError> Between(
        ConversationId id,
        PrincipalId first,
        PrincipalId second,
        std::optional<OrderNumber> about_order,
        TimePoint started_at
    ) {
        if (first == second) {
            return std::unexpected(CommunicationError::kConversationWithSelf);
        }

        return Conversation(
            std::move(id),
            std::move(first),
            std::move(second),
            std::move(about_order),
            started_at
        );
    }

    [[nodiscard]] const ConversationId& Id() const noexcept {
        return id_;
    }

    [[nodiscard]] const PrincipalId& First() const noexcept {
        return first_;
    }

    [[nodiscard]] const PrincipalId& Second() const noexcept {
        return second_;
    }

    [[nodiscard]] const std::optional<OrderNumber>& AboutOrder() const noexcept {
        return about_order_;
    }

    [[nodiscard]] TimePoint StartedAt() const noexcept {
        return started_at_;
    }

    [[nodiscard]] bool Includes(const PrincipalId& principal) const noexcept {
        return principal == first_ || principal == second_;
    }

    [[nodiscard]] std::optional<PrincipalId> CounterpartOf(const PrincipalId& principal) const {
        if (principal == first_) {
            return second_;
        }
        if (principal == second_) {
            return first_;
        }
        return std::nullopt;
    }

    [[nodiscard]] static std::array<PrincipalId, 2> InCanonicalOrder(
        const PrincipalId& first,
        const PrincipalId& second
    ) {
        if (first.Value() <= second.Value()) {
            return {first, second};
        }
        return {second, first};
    }

  private:
    Conversation(
        ConversationId id,
        PrincipalId first,
        PrincipalId second,
        std::optional<OrderNumber> about_order,
        TimePoint started_at
    ) : id_(std::move(id)),
        first_(std::move(first)),
        second_(std::move(second)),
        about_order_(std::move(about_order)),
        started_at_(started_at) {}

    ConversationId id_;
    PrincipalId first_;
    PrincipalId second_;
    std::optional<OrderNumber> about_order_;
    TimePoint started_at_;
};

}  // namespace communication::domain
