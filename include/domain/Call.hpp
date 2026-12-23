#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>
#include <utility>

#include "domain/CallId.hpp"
#include "domain/ClientCallId.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/SessionId.hpp"

namespace communication::domain {

enum class CallState : std::uint8_t {
    kInitiated,
    kRinging,
    kActive,
    kEnded,
    kRejected,
    kCancelled,
    kMissed,
    kBusy,
    kFailed,
};

enum class CallEndReason : std::uint8_t {
    kNone,
    kHangup,
    kRejected,
    kCancelled,
    kMissed,
    kBusy,
    kFailed,
    kMaxDuration,
};

[[nodiscard]] constexpr bool IsTerminal(CallState state) noexcept {
    switch (state) {
        case CallState::kInitiated:
        case CallState::kRinging:
        case CallState::kActive:
            return false;
        case CallState::kEnded:
        case CallState::kRejected:
        case CallState::kCancelled:
        case CallState::kMissed:
        case CallState::kBusy:
        case CallState::kFailed:
            return true;
    }
    return true;
}

[[nodiscard]] constexpr std::string_view ToString(CallState state) noexcept {
    switch (state) {
        case CallState::kInitiated:
            return "initiated";
        case CallState::kRinging:
            return "ringing";
        case CallState::kActive:
            return "active";
        case CallState::kEnded:
            return "ended";
        case CallState::kRejected:
            return "rejected";
        case CallState::kCancelled:
            return "cancelled";
        case CallState::kMissed:
            return "missed";
        case CallState::kBusy:
            return "busy";
        case CallState::kFailed:
            return "failed";
    }
    return "failed";
}

[[nodiscard]] constexpr std::optional<CallState> ParseCallState(std::string_view raw) noexcept {
    if (raw == "initiated") {
        return CallState::kInitiated;
    }
    if (raw == "ringing") {
        return CallState::kRinging;
    }
    if (raw == "active") {
        return CallState::kActive;
    }
    if (raw == "ended") {
        return CallState::kEnded;
    }
    if (raw == "rejected") {
        return CallState::kRejected;
    }
    if (raw == "cancelled") {
        return CallState::kCancelled;
    }
    if (raw == "missed") {
        return CallState::kMissed;
    }
    if (raw == "busy") {
        return CallState::kBusy;
    }
    if (raw == "failed") {
        return CallState::kFailed;
    }
    return std::nullopt;
}

[[nodiscard]] constexpr std::string_view ToString(CallEndReason reason) noexcept {
    switch (reason) {
        case CallEndReason::kNone:
            return "";
        case CallEndReason::kHangup:
            return "hangup";
        case CallEndReason::kRejected:
            return "rejected";
        case CallEndReason::kCancelled:
            return "cancelled";
        case CallEndReason::kMissed:
            return "missed";
        case CallEndReason::kBusy:
            return "busy";
        case CallEndReason::kFailed:
            return "failed";
        case CallEndReason::kMaxDuration:
            return "max_duration";
    }
    return "";
}

[[nodiscard]] constexpr std::optional<CallEndReason> ParseCallEndReason(std::string_view raw) noexcept {
    if (raw.empty()) {
        return CallEndReason::kNone;
    }
    if (raw == "hangup") {
        return CallEndReason::kHangup;
    }
    if (raw == "rejected") {
        return CallEndReason::kRejected;
    }
    if (raw == "cancelled") {
        return CallEndReason::kCancelled;
    }
    if (raw == "missed") {
        return CallEndReason::kMissed;
    }
    if (raw == "busy") {
        return CallEndReason::kBusy;
    }
    if (raw == "failed") {
        return CallEndReason::kFailed;
    }
    if (raw == "max_duration") {
        return CallEndReason::kMaxDuration;
    }
    return std::nullopt;
}

class Call {
  public:
    using Timestamp = std::chrono::system_clock::time_point;

    [[nodiscard]] static std::expected<Call, CommunicationError> Start(
        CallId id,
        ConversationId conversation,
        OrderNumber order_number,
        PrincipalId caller,
        PrincipalId callee,
        ClientCallId client_call_id,
        SessionId caller_session,
        Timestamp started_at
    ) {
        if (caller == callee) {
            return std::unexpected(CommunicationError::kConversationWithSelf);
        }
        return Call(
            std::move(id),
            std::move(conversation),
            std::move(order_number),
            std::move(caller),
            std::move(callee),
            CallState::kInitiated,
            CallEndReason::kNone,
            std::move(client_call_id),
            std::move(caller_session),
            std::nullopt,
            started_at,
            std::nullopt,
            std::nullopt,
            0
        );
    }

    [[nodiscard]] static std::expected<Call, CommunicationError> Rehydrate(
        CallId id,
        ConversationId conversation,
        OrderNumber order_number,
        PrincipalId caller,
        PrincipalId callee,
        CallState state,
        CallEndReason end_reason,
        ClientCallId client_call_id,
        SessionId caller_session,
        std::optional<SessionId> callee_session,
        Timestamp started_at,
        std::optional<Timestamp> answered_at,
        std::optional<Timestamp> ended_at,
        std::int32_t duration_seconds
    ) {
        if (caller == callee || duration_seconds < 0) {
            return std::unexpected(CommunicationError::kCorruptRecord);
        }
        return Call(
            std::move(id),
            std::move(conversation),
            std::move(order_number),
            std::move(caller),
            std::move(callee),
            state,
            end_reason,
            std::move(client_call_id),
            std::move(caller_session),
            std::move(callee_session),
            started_at,
            answered_at,
            ended_at,
            duration_seconds
        );
    }

    [[nodiscard]] std::expected<Call, CommunicationError> MarkRinging() const {
        if (state_ == CallState::kRinging) {
            return *this;
        }
        if (state_ != CallState::kInitiated) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        Call next = *this;
        next.state_ = CallState::kRinging;
        return next;
    }

    [[nodiscard]] std::expected<Call, CommunicationError> Accept(
        SessionId callee_session,
        Timestamp answered_at
    ) const {
        if (state_ != CallState::kInitiated && state_ != CallState::kRinging) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        Call next = *this;
        next.state_ = CallState::kActive;
        next.callee_session_ = std::move(callee_session);
        next.answered_at_ = answered_at;
        return next;
    }

    [[nodiscard]] std::expected<Call, CommunicationError> Reject(Timestamp ended_at) const {
        if (state_ != CallState::kInitiated && state_ != CallState::kRinging) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        Call next = *this;
        next.state_ = CallState::kRejected;
        next.end_reason_ = CallEndReason::kRejected;
        next.ended_at_ = ended_at;
        next.duration_seconds_ = 0;
        return next;
    }

    [[nodiscard]] std::expected<Call, CommunicationError> Cancel(Timestamp ended_at) const {
        if (state_ != CallState::kInitiated && state_ != CallState::kRinging) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        Call next = *this;
        next.state_ = CallState::kCancelled;
        next.end_reason_ = CallEndReason::kCancelled;
        next.ended_at_ = ended_at;
        next.duration_seconds_ = 0;
        return next;
    }

    [[nodiscard]] std::expected<Call, CommunicationError> Miss(Timestamp ended_at) const {
        if (state_ != CallState::kInitiated && state_ != CallState::kRinging) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        Call next = *this;
        next.state_ = CallState::kMissed;
        next.end_reason_ = CallEndReason::kMissed;
        next.ended_at_ = ended_at;
        next.duration_seconds_ = 0;
        return next;
    }

    [[nodiscard]] std::expected<Call, CommunicationError> End(
        CallEndReason reason,
        Timestamp ended_at
    ) const {
        if (IsTerminal(state_)) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        Call next = *this;
        const CallEndReason effective_reason =
            reason == CallEndReason::kNone ? CallEndReason::kHangup : reason;
        next.state_ = effective_reason == CallEndReason::kFailed ? CallState::kFailed : CallState::kEnded;
        next.end_reason_ = effective_reason;
        next.ended_at_ = ended_at;
        next.duration_seconds_ = ComputeDurationSeconds(answered_at_, ended_at);
        return next;
    }

    [[nodiscard]] std::expected<Call, CommunicationError> ExpireMaxDuration(Timestamp ended_at) const {
        if (state_ != CallState::kActive) {
            return std::unexpected(CommunicationError::kInvalidCallState);
        }
        return End(CallEndReason::kMaxDuration, ended_at);
    }

    [[nodiscard]] const CallId& Id() const noexcept { return id_; }
    [[nodiscard]] const ConversationId& Conversation() const noexcept { return conversation_; }
    [[nodiscard]] const OrderNumber& Order() const noexcept { return order_number_; }
    [[nodiscard]] const PrincipalId& Caller() const noexcept { return caller_; }
    [[nodiscard]] const PrincipalId& Callee() const noexcept { return callee_; }
    [[nodiscard]] CallState State() const noexcept { return state_; }
    [[nodiscard]] CallEndReason EndReason() const noexcept { return end_reason_; }
    [[nodiscard]] const ClientCallId& ClientId() const noexcept { return client_call_id_; }
    [[nodiscard]] const SessionId& CallerSession() const noexcept { return caller_session_; }
    [[nodiscard]] const std::optional<SessionId>& CalleeSession() const noexcept { return callee_session_; }
    [[nodiscard]] Timestamp StartedAt() const noexcept { return started_at_; }
    [[nodiscard]] const std::optional<Timestamp>& AnsweredAt() const noexcept { return answered_at_; }
    [[nodiscard]] const std::optional<Timestamp>& EndedAt() const noexcept { return ended_at_; }
    [[nodiscard]] std::int32_t DurationSeconds() const noexcept { return duration_seconds_; }

    [[nodiscard]] bool Includes(const PrincipalId& who) const noexcept {
        return caller_ == who || callee_ == who;
    }

    [[nodiscard]] std::optional<PrincipalId> CounterpartOf(const PrincipalId& who) const {
        if (caller_ == who) {
            return callee_;
        }
        if (callee_ == who) {
            return caller_;
        }
        return std::nullopt;
    }

  private:
    Call(
        CallId id,
        ConversationId conversation,
        OrderNumber order_number,
        PrincipalId caller,
        PrincipalId callee,
        CallState state,
        CallEndReason end_reason,
        ClientCallId client_call_id,
        SessionId caller_session,
        std::optional<SessionId> callee_session,
        Timestamp started_at,
        std::optional<Timestamp> answered_at,
        std::optional<Timestamp> ended_at,
        std::int32_t duration_seconds
    ) : id_(std::move(id)),
        conversation_(std::move(conversation)),
        order_number_(std::move(order_number)),
        caller_(std::move(caller)),
        callee_(std::move(callee)),
        state_(state),
        end_reason_(end_reason),
        client_call_id_(std::move(client_call_id)),
        caller_session_(std::move(caller_session)),
        callee_session_(std::move(callee_session)),
        started_at_(started_at),
        answered_at_(answered_at),
        ended_at_(ended_at),
        duration_seconds_(duration_seconds) {}

    [[nodiscard]] static std::int32_t ComputeDurationSeconds(
        const std::optional<Timestamp>& answered_at,
        Timestamp ended_at
    ) noexcept {
        if (!answered_at.has_value() || ended_at <= *answered_at) {
            return 0;
        }
        const auto secs = std::chrono::duration_cast<std::chrono::seconds>(ended_at - *answered_at).count();
        return static_cast<std::int32_t>(std::min<long long>(secs, 86400));
    }

    CallId id_;
    ConversationId conversation_;
    OrderNumber order_number_;
    PrincipalId caller_;
    PrincipalId callee_;
    CallState state_;
    CallEndReason end_reason_;
    ClientCallId client_call_id_;
    SessionId caller_session_;
    std::optional<SessionId> callee_session_;
    Timestamp started_at_;
    std::optional<Timestamp> answered_at_;
    std::optional<Timestamp> ended_at_;
    std::int32_t duration_seconds_;
};

}  // namespace communication::domain
