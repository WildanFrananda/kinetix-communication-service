#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "domain/CallId.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/IceCandidateData.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/SdpPayload.hpp"

namespace communication::ports {

enum class CallLockOutcome : std::uint8_t {
    kAcquired,
    kBusy,
};

class ICallRuntimeStore {
  public:
    virtual ~ICallRuntimeStore() = default;

    ICallRuntimeStore(const ICallRuntimeStore&) = delete;
    ICallRuntimeStore& operator=(const ICallRuntimeStore&) = delete;
    ICallRuntimeStore(ICallRuntimeStore&&) = delete;
    ICallRuntimeStore& operator=(ICallRuntimeStore&&) = delete;

    [[nodiscard]] virtual std::expected<CallLockOutcome, domain::CommunicationError>
    AcquireActiveCall(
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee,
        const domain::CallId& call_id,
        std::chrono::seconds ttl
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> ReleaseActiveCall(
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee,
        const domain::CallId& call_id
    ) = 0;

    [[nodiscard]] virtual std::expected<bool, domain::CommunicationError> CheckAndRecordStartRate(
        const domain::PrincipalId& caller,
        std::int64_t max_per_window,
        std::chrono::seconds window
    ) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> StoreOffer(
        const domain::CallId& call_id,
        const domain::SdpPayload& offer,
        std::chrono::seconds ttl
    ) = 0;

    [[nodiscard]] virtual std::expected<std::optional<std::string>, domain::CommunicationError>
    GetOffer(const domain::CallId& call_id) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> AppendEarlyIceCandidate(
        const domain::CallId& call_id,
        const domain::IceCandidateData& candidate,
        std::chrono::seconds ttl,
        std::size_t max_candidates
    ) = 0;

    [[nodiscard]] virtual std::expected<std::vector<domain::IceCandidateData>, domain::CommunicationError>
    GetEarlyIceCandidates(const domain::CallId& call_id) = 0;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> ClearCallEphemeral(
        const domain::CallId& call_id
    ) = 0;

  protected:
    ICallRuntimeStore() = default;
};

}  // namespace communication::ports
