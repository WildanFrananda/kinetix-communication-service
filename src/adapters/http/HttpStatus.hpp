#pragma once

#include <drogon/HttpTypes.h>

#include "domain/CommunicationError.hpp"

namespace communication::adapters::http {

[[nodiscard]] constexpr drogon::HttpStatusCode HttpStatusFor(
    domain::CommunicationError error
) noexcept {
    switch (error) {
        case domain::CommunicationError::kMalformedInput:
        case domain::CommunicationError::kConversationWithSelf:
            return drogon::k400BadRequest;
        case domain::CommunicationError::kNotAuthenticated:
            return drogon::k401Unauthorized;
        case domain::CommunicationError::kCallNotPermitted:
            return drogon::k403Forbidden;
        case domain::CommunicationError::kNotAParticipant:
        case domain::CommunicationError::kConversationNotFound:
        case domain::CommunicationError::kUnknownPrincipal:
        case domain::CommunicationError::kMessageNotFound:
        case domain::CommunicationError::kCallNotFound:
            return drogon::k404NotFound;
        case domain::CommunicationError::kConversationAlreadyExists:
        case domain::CommunicationError::kCalleeBusy:
        case domain::CommunicationError::kInvalidCallState:
            return drogon::k409Conflict;
        case domain::CommunicationError::kRateLimited:
            return drogon::k429TooManyRequests;
        case domain::CommunicationError::kDependencyUnavailable:
            return drogon::k503ServiceUnavailable;
        case domain::CommunicationError::kCorruptRecord:
            return drogon::k500InternalServerError;
    }

    return drogon::k500InternalServerError;
}

}  // namespace communication::adapters::http
