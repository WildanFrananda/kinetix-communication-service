#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "domain/Text.hpp"

namespace communication::domain {

struct IceCandidateData {
    static constexpr std::size_t kMaxCandidateLength = 1024;
    static constexpr std::size_t kMaxMidLength = 64;
    static constexpr std::int32_t kMaxMlineIndex = 16;

    std::string candidate;
    std::string sdp_mid;
    std::int32_t sdp_mline_index{0};

    [[nodiscard]] static std::optional<IceCandidateData> From(
        std::string_view raw_candidate,
        std::string_view raw_mid,
        std::int32_t mline_index
    ) {
        auto cleaned_candidate = text::Trim(raw_candidate);
        auto cleaned_mid = text::Trim(raw_mid);
        if (cleaned_candidate.empty() || cleaned_candidate.size() > kMaxCandidateLength ||
            !text::IsPrintable(cleaned_candidate)) {
            return std::nullopt;
        }
        if (cleaned_mid.size() > kMaxMidLength || !text::IsPrintable(cleaned_mid)) {
            return std::nullopt;
        }
        if (mline_index < 0 || mline_index > kMaxMlineIndex) {
            return std::nullopt;
        }
        return IceCandidateData{
            .candidate = std::move(cleaned_candidate),
            .sdp_mid = std::move(cleaned_mid),
            .sdp_mline_index = mline_index,
        };
    }

    [[nodiscard]] bool operator==(const IceCandidateData& other) const noexcept = default;
};

}  // namespace communication::domain
