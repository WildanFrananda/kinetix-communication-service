#pragma once

#include <cstdint>
#include <string_view>

namespace communication::domain {

enum class CommunicationError : std::uint8_t {
    kMalformedInput,
    kNotAuthenticated,
    kConversationNotFound,
    kNotAParticipant,
    kConversationWithSelf,
    kUnknownPrincipal,
    kMessageNotFound,
    kDependencyUnavailable,
    kConversationAlreadyExists,
    kCorruptRecord,
    kCallNotFound,
    kCallNotPermitted,
    kCalleeBusy,
    kInvalidCallState,
    kRateLimited,
};

[[nodiscard]] constexpr std::string_view Describe(CommunicationError error) noexcept {
    switch (error) {
        case CommunicationError::kMalformedInput:
            return "malformed_input";
        case CommunicationError::kNotAuthenticated:
            return "not_authenticated";
        case CommunicationError::kConversationNotFound:
            return "conversation_not_found";
        case CommunicationError::kNotAParticipant:
            return "not_a_participant";
        case CommunicationError::kConversationWithSelf:
            return "conversation_with_self";
        case CommunicationError::kUnknownPrincipal:
            return "unknown_principal";
        case CommunicationError::kMessageNotFound:
            return "message_not_found";
        case CommunicationError::kDependencyUnavailable:
            return "dependency_unavailable";
        case CommunicationError::kConversationAlreadyExists:
            return "conversation_already_exists";
        case CommunicationError::kCorruptRecord:
            return "corrupt_record";
        case CommunicationError::kCallNotFound:
            return "call_not_found";
        case CommunicationError::kCallNotPermitted:
            return "call_not_permitted";
        case CommunicationError::kCalleeBusy:
            return "callee_busy";
        case CommunicationError::kInvalidCallState:
            return "invalid_call_state";
        case CommunicationError::kRateLimited:
            return "rate_limited";
    }
    return "unknown";
}

}  // namespace communication::domain
