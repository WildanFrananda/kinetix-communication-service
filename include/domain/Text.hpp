#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace communication::domain::text {

[[nodiscard]] inline std::string Trim(std::string_view raw) {
    constexpr std::string_view kSpace = " \t\n\v\f\r";

    const auto first = raw.find_first_not_of(kSpace);
    if (first == std::string_view::npos) {
        return {};
    }

    const auto last = raw.find_last_not_of(kSpace);
    return std::string(raw.substr(first, last - first + 1));
}

[[nodiscard]] inline bool IsPrintable(std::string_view value) {
    return std::ranges::none_of(value, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7F;
    });
}

[[nodiscard]] inline bool IsPrintableWithLayout(std::string_view value) {
    return std::ranges::none_of(value, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte == '\t' || byte == '\n') {
            return false;
        }
        return byte < 0x20 || byte == 0x7F;
    });
}

}  // namespace communication::domain::text
