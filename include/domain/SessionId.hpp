#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "domain/Text.hpp"

namespace communication::domain {

class SessionId {
  public:
    static constexpr std::size_t kMaxLength = 128;

    [[nodiscard]] static std::optional<SessionId> From(std::string_view raw) {
        auto trimmed = text::Trim(raw);
        if (trimmed.empty() || trimmed.size() > kMaxLength || !text::IsPrintable(trimmed)) {
            return std::nullopt;
        }
        return SessionId(std::move(trimmed));
    }

    [[nodiscard]] const std::string& Value() const noexcept {
        return value_;
    }

    [[nodiscard]] bool operator==(const SessionId& other) const noexcept = default;

  private:
    explicit SessionId(std::string value) : value_(std::move(value)) {}

    std::string value_;
};

}  // namespace communication::domain
