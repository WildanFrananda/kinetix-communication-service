#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include "domain/Call.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/IceCandidateData.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::ports {

enum class CallSignalKind : std::uint8_t {
    kIncoming,
    kRinging,
    kAccepted,
    kRejected,
    kCancelled,
    kEnded,
    kIceCandidate,
    kAnsweredElsewhere,
};

struct CallSignal {
    CallSignalKind kind;
    domain::Call call;
    std::string from_session_id;
    std::string target_session_id;
    std::optional<std::string> sdp;
    std::optional<domain::IceCandidateData> ice_candidate;
    std::optional<std::chrono::system_clock::time_point> expires_at;
    std::uint32_t expiry_seconds{0};
};

class ICallSignalingBroadcaster {
  public:
    virtual ~ICallSignalingBroadcaster() = default;

    ICallSignalingBroadcaster(const ICallSignalingBroadcaster&) = delete;
    ICallSignalingBroadcaster& operator=(const ICallSignalingBroadcaster&) = delete;
    ICallSignalingBroadcaster(ICallSignalingBroadcaster&&) = delete;
    ICallSignalingBroadcaster& operator=(ICallSignalingBroadcaster&&) = delete;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> PublishCallSignal(
        const domain::PrincipalId& recipient,
        const CallSignal& signal
    ) = 0;

  protected:
    ICallSignalingBroadcaster() = default;
};

}  // namespace communication::ports
