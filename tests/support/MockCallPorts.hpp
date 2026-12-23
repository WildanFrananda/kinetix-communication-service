#pragma once

#include <gmock/gmock.h>

#include "ports/ICallRepository.hpp"
#include "ports/ICallRuntimeStore.hpp"
#include "ports/ICallSignalingBroadcaster.hpp"
#include "ports/ICallWakeupNotifier.hpp"
#include "ports/IIceServerProvider.hpp"
#include "ports/IOrderCallAuthorizer.hpp"

namespace communication::testing {

class MockCallRepository : public ports::ICallRepository {
  public:
    MOCK_METHOD(
        (std::expected<ports::CreateCallResult, domain::CommunicationError>),
        Create,
        (const domain::Call&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::optional<domain::Call>, domain::CommunicationError>),
        FindById,
        (const domain::CallId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::optional<domain::Call>, domain::CommunicationError>),
        FindByClientId,
        (const domain::PrincipalId&, const domain::ClientCallId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        Update,
        (const domain::Call&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::vector<domain::Call>, domain::CommunicationError>),
        ListInConversation,
        (const domain::ConversationId&, const std::optional<domain::CallId>&, std::size_t),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::vector<domain::Call>, domain::CommunicationError>),
        FindExpiredRinging,
        (std::chrono::system_clock::time_point, std::size_t),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::vector<domain::Call>, domain::CommunicationError>),
        FindExpiredActive,
        (std::chrono::system_clock::time_point, std::size_t),
        (override)
    );
};

class MockCallRuntimeStore : public ports::ICallRuntimeStore {
  public:
    MOCK_METHOD(
        (std::expected<ports::CallLockOutcome, domain::CommunicationError>),
        AcquireActiveCall,
        (const domain::PrincipalId&,
         const domain::PrincipalId&,
         const domain::CallId&,
         std::chrono::seconds),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        ReleaseActiveCall,
        (const domain::PrincipalId&, const domain::PrincipalId&, const domain::CallId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<bool, domain::CommunicationError>),
        CheckAndRecordStartRate,
        (const domain::PrincipalId&, std::int64_t, std::chrono::seconds),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        StoreOffer,
        (const domain::CallId&, const domain::SdpPayload&, std::chrono::seconds),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::optional<std::string>, domain::CommunicationError>),
        GetOffer,
        (const domain::CallId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        AppendEarlyIceCandidate,
        (const domain::CallId&, const domain::IceCandidateData&, std::chrono::seconds, std::size_t),
        (override)
    );
    MOCK_METHOD(
        (std::expected<std::vector<domain::IceCandidateData>, domain::CommunicationError>),
        GetEarlyIceCandidates,
        (const domain::CallId&),
        (override)
    );
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        ClearCallEphemeral,
        (const domain::CallId&),
        (override)
    );
};

class MockOrderCallAuthorizer : public ports::IOrderCallAuthorizer {
  public:
    MOCK_METHOD(
        (std::expected<bool, domain::CommunicationError>),
        IsCallPermitted,
        (const domain::OrderNumber&, const domain::PrincipalId&, const domain::PrincipalId&),
        (override)
    );
};

class MockIceServerProvider : public ports::IIceServerProvider {
  public:
    MOCK_METHOD(
        (std::expected<domain::IceServerConfig, domain::CommunicationError>),
        Mint,
        (const domain::PrincipalId&),
        (override)
    );
};

class MockCallSignalingBroadcaster : public ports::ICallSignalingBroadcaster {
  public:
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        PublishCallSignal,
        (const domain::PrincipalId&, const ports::CallSignal&),
        (override)
    );
};

class MockCallWakeupNotifier : public ports::ICallWakeupNotifier {
  public:
    MOCK_METHOD(
        (std::expected<void, domain::CommunicationError>),
        SendWakeup,
        (const domain::PrincipalId&,
         ports::CallWakeupKind,
         const domain::CallId&,
         const domain::ConversationId&,
         const domain::OrderNumber&,
         const domain::PrincipalId&,
         std::chrono::system_clock::time_point),
        (override)
    );
};

}  // namespace communication::testing
