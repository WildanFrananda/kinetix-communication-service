#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "domain/Text.hpp"

namespace communication::domain {

class SdpPayload {
  public:
    static constexpr std::size_t kMaxLength = 12288;

    [[nodiscard]] static std::optional<SdpPayload> From(std::string_view raw) {
        auto trimmed = text::Trim(raw);
        if (trimmed.empty() || trimmed.size() > kMaxLength || !IsValidSdpChars(trimmed)) {
            return std::nullopt;
        }

        bool has_version = false;
        bool has_audio = false;
        std::size_t pos = 0;
        while (pos < trimmed.size()) {
            const auto eol = trimmed.find('\n', pos);
            std::string_view line = eol == std::string_view::npos
                                        ? std::string_view(trimmed).substr(pos)
                                        : std::string_view(trimmed).substr(pos, eol - pos);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            if (line == "v=0") {
                has_version = true;
            }
            if (StartsWithIgnoreCase(line, "m=audio ")) {
                has_audio = true;
            }
            if (StartsWithIgnoreCase(line, "m=video ") || StartsWithIgnoreCase(line, "m=video\t") ||
                EqualsIgnoreCase(line, "m=video")) {
                return std::nullopt;
            }
            if (eol == std::string_view::npos) {
                break;
            }
            pos = eol + 1;
        }

        if (!has_version || !has_audio) {
            return std::nullopt;
        }
        return SdpPayload(std::move(trimmed));
    }

    [[nodiscard]] const std::string& Value() const noexcept {
        return value_;
    }

    [[nodiscard]] bool operator==(const SdpPayload& other) const noexcept = default;

  private:
    explicit SdpPayload(std::string value) : value_(std::move(value)) {}

    [[nodiscard]] static bool IsValidSdpChars(std::string_view value) {
        return std::ranges::none_of(value, [](char c) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte == '\r' || byte == '\n' || byte == '\t') {
                return false;
            }
            return byte < 0x20 || byte == 0x7F;
        });
    }

    [[nodiscard]] static bool StartsWithIgnoreCase(std::string_view haystack, std::string_view prefix) {
        if (haystack.size() < prefix.size()) {
            return false;
        }
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(haystack[i])) !=
                std::tolower(static_cast<unsigned char>(prefix[i]))) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] static bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
        return a.size() == b.size() && StartsWithIgnoreCase(a, b);
    }

    std::string value_;
};

}  // namespace communication::domain
