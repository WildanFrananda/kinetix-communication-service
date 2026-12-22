#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "domain/Text.hpp"

namespace communication::domain {

class PrincipalId {
  public:
    static constexpr std::size_t kMaxLength = 64;

    [[nodiscard]] static std::optional<PrincipalId> From(std::string_view raw) {
        auto trimmed = text::Trim(raw);
        if (trimmed.empty() || trimmed.size() > kMaxLength || !text::IsPrintable(trimmed)) {
            return std::nullopt;
        }
        return PrincipalId(std::move(trimmed));
    }

    [[nodiscard]] const std::string& Value() const noexcept {
        return value_;
    }

    [[nodiscard]] bool operator==(const PrincipalId& other) const noexcept = default;

  private:
    explicit PrincipalId(std::string value) : value_(std::move(value)) {}

    std::string value_;
};

}  // namespace communication::domain
