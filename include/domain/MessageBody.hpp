#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "domain/Text.hpp"

namespace communication::domain {

class MessageBody {
  public:
    static constexpr std::size_t kMaxLength = 4000;

    [[nodiscard]] static std::optional<MessageBody> From(std::string_view raw) {
        auto trimmed = text::Trim(raw);
        if (
            trimmed.empty() ||
            trimmed.size() > kMaxLength ||
            !text::IsPrintableWithLayout(trimmed)
        ) {
            return std::nullopt;
        }
        return MessageBody(std::move(trimmed));
    }

    [[nodiscard]] const std::string& Value() const noexcept {
        return value_;
    }

    [[nodiscard]] bool operator==(const MessageBody& other) const noexcept = default;

  private:
    explicit MessageBody(std::string value) : value_(std::move(value)) {}

    std::string value_;
};

}  // namespace communication::domain
