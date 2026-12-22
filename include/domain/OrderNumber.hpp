#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "domain/Text.hpp"

namespace communication::domain {

class OrderNumber {
  public:
    static constexpr std::size_t kMaxLength = 64;

    [[nodiscard]] static std::optional<OrderNumber> From(std::string_view raw) {
        auto trimmed = text::Trim(raw);
        if (trimmed.empty() || trimmed.size() > kMaxLength || !text::IsPrintable(trimmed)) {
            return std::nullopt;
        }
        return OrderNumber(std::move(trimmed));
    }

    [[nodiscard]] const std::string& Value() const noexcept {
        return value_;
    }

    [[nodiscard]] bool operator==(const OrderNumber& other) const noexcept = default;

  private:
    explicit OrderNumber(std::string value) : value_(std::move(value)) {}

    std::string value_;
};

}  // namespace communication::domain
