#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>

#include "domain/Call.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/IceCandidateData.hpp"
#include "domain/IceServerConfig.hpp"
#include "ports/ICallRepository.hpp"
#include "ports/ICallRuntimeStore.hpp"
#include "ports/ICallSignalingBroadcaster.hpp"
#include "ports/ICallWakeupNotifier.hpp"
#include "ports/IClock.hpp"
#include "ports/IConversationRepository.hpp"
#include "ports/IIceServerProvider.hpp"
#include "ports/IIdentifierSource.hpp"
#include "ports/IOrderCallAuthorizer.hpp"

namespace communication::app {

struct CallCommandResult {
    domain::Call call;
    bool duplicate{false};
    std::optional<domain::IceServerConfig> ice;
};

class ManageCall {
  public:
    static constexpr std::chrono::seconds kRingTimeout{40};
    static constexpr std::chrono::seconds kMaxCallDuration{1800};
    static constexpr std::chrono::seconds kActiveCallLockTtl{1860};
    static constexpr std::chrono::seconds kOfferEphemeralTtl{45};
    static constexpr std::chrono::seconds kStartRateWindow{60};
    static constexpr std::int64_t kMaxStartsPerWindow = 5;
    static constexpr std::size_t kMaxEarlyIceCandidates = 64;
    static constexpr std::size_t kSweepBatchSize = 50;

    ManageCall(
        std::shared_ptr<ports::IConversationRepository> conversations,
        std::shared_ptr<ports::ICallRepository> calls,
        std::shared_ptr<ports::ICallRuntimeStore> runtime,
        std::shared_ptr<ports::IOrderCallAuthorizer> authorizer,
        std::shared_ptr<ports::IIceServerProvider> ice_provider,
        std::shared_ptr<ports::ICallSignalingBroadcaster> broadcaster,
        std::shared_ptr<ports::ICallWakeupNotifier> wakeup,
        std::shared_ptr<ports::IIdentifierSource> identifiers,
        std::shared_ptr<ports::IClock> clock
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> StartCall(
        std::string_view caller,
        std::string_view conversation_id,
        std::string_view client_call_id,
        std::string_view caller_session_id,
        std::string_view sdp_offer
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> RingCall(
        std::string_view callee,
        std::string_view call_id,
        std::string_view callee_session_id
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> AcceptCall(
        std::string_view callee,
        std::string_view call_id,
        std::string_view callee_session_id,
        std::string_view sdp_answer
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> RejectCall(
        std::string_view callee,
        std::string_view call_id,
        std::string_view callee_session_id
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> CancelCall(
        std::string_view caller,
        std::string_view call_id
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> EndCall(
        std::string_view actor,
        std::string_view call_id,
        domain::CallEndReason reason
    );

    [[nodiscard]] std::expected<CallCommandResult, domain::CommunicationError> RelayIceCandidate(
        std::string_view actor,
        std::string_view call_id,
        std::string_view session_id,
        std::string_view candidate,
        std::string_view sdp_mid,
        std::int32_t sdp_mline_index
    );

    [[nodiscard]] std::size_t SweepExpiredCalls();

  private:
    std::shared_ptr<ports::IConversationRepository> conversations_;
    std::shared_ptr<ports::ICallRepository> calls_;
    std::shared_ptr<ports::ICallRuntimeStore> runtime_;
    std::shared_ptr<ports::IOrderCallAuthorizer> authorizer_;
    std::shared_ptr<ports::IIceServerProvider> ice_provider_;
    std::shared_ptr<ports::ICallSignalingBroadcaster> broadcaster_;
    std::shared_ptr<ports::ICallWakeupNotifier> wakeup_;
    std::shared_ptr<ports::IIdentifierSource> identifiers_;
    std::shared_ptr<ports::IClock> clock_;
};

}  // namespace communication::app
