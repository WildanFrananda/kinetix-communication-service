#include <chrono>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <memory>

#include "app/GetCall.hpp"
#include "app/ManageCall.hpp"
#include "app/MintIceServers.hpp"
#include "domain/Conversation.hpp"
#include "support/CountingIdentifierSource.hpp"
#include "support/FixedClock.hpp"
#include "support/MockCallPorts.hpp"
#include "support/MockConversationRepository.hpp"

namespace {

using communication::app::GetCall;
using communication::app::ManageCall;
using communication::app::MintIceServers;
using communication::domain::Call;
using communication::domain::CallEndReason;
using communication::domain::CallId;
using communication::domain::CallState;
using communication::domain::ClientCallId;
using communication::domain::CommunicationError;
using communication::domain::Conversation;
using communication::domain::ConversationId;
using communication::domain::IceServer;
using communication::domain::IceServerConfig;
using communication::domain::IceTransportPolicy;
using communication::domain::OrderNumber;
using communication::domain::PrincipalId;
using communication::domain::SessionId;
using communication::ports::CallLockOutcome;
using communication::ports::CallSignal;
using communication::ports::CallSignalKind;
using communication::ports::CallWakeupKind;
using communication::ports::CreateCallResult;
using communication::testing::CountingIdentifierSource;
using communication::testing::FixedClock;
using communication::testing::MockCallRepository;
using communication::testing::MockCallRuntimeStore;
using communication::testing::MockCallSignalingBroadcaster;
using communication::testing::MockCallWakeupNotifier;
using communication::testing::MockConversationRepository;
using communication::testing::MockIceServerProvider;
using communication::testing::MockOrderCallAuthorizer;
using ::testing::_;
using ::testing::Return;

constexpr const char* kAudioOffer = "v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\n";
constexpr const char* kAudioAnswer = "v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=recvonly\r\n";

Conversation OrderConversation(const std::string& order_num = "ORD-20261223-0042") {
    const auto t0 = std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}};
    std::optional<OrderNumber> order;
    if (!order_num.empty()) {
        order = *OrderNumber::From(order_num);
    }
    return *Conversation::Between(
        *ConversationId::From("conv-1"),
        *PrincipalId::From("buyer-1"),
        *PrincipalId::From("courier-1"),
        std::move(order),
        t0
    );
}

IceServerConfig SampleIce() {
    return IceServerConfig{
        .servers = {IceServer{
            .urls = {"turns:turn.wildanfrananda.my.id:443?transport=tcp"},
            .username = "1798000900:buyer-1",
            .credential = "hmac-cred",
        }},
        .policy = IceTransportPolicy::kRelay,
        .expires_at = std::chrono::system_clock::time_point{std::chrono::seconds{1798000900}},
        .ttl_seconds = 900,
    };
}

TEST(ManageCallTest, RefusesCallOnNonOrderConversation) {
    auto convs = std::make_shared<MockConversationRepository>();
    auto calls = std::make_shared<MockCallRepository>();
    auto runtime = std::make_shared<MockCallRuntimeStore>();
    auto authz = std::make_shared<MockOrderCallAuthorizer>();
    auto ice = std::make_shared<MockIceServerProvider>();
    auto bcast = std::make_shared<MockCallSignalingBroadcaster>();
    auto wakeup = std::make_shared<MockCallWakeupNotifier>();
    auto ids = std::make_shared<CountingIdentifierSource>();
    auto clock = std::make_shared<FixedClock>(std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}});

    EXPECT_CALL(*calls, FindByClientId(_, _)).WillOnce(Return(std::optional<Call>{}));
    EXPECT_CALL(*convs, FindById(_)).WillOnce(Return(std::optional<Conversation>{OrderConversation("")}));

    ManageCall manage(convs, calls, runtime, authz, ice, bcast, wakeup, ids, clock);
    auto res = manage.StartCall("buyer-1", "conv-1", "ccall-1", "sess-1", kAudioOffer);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error(), CommunicationError::kCallNotPermitted);
}

TEST(ManageCallTest, StartsCallBroadcastsIncomingSendsWakeupAndReturnsRelayIce) {
    auto convs = std::make_shared<MockConversationRepository>();
    auto calls = std::make_shared<MockCallRepository>();
    auto runtime = std::make_shared<MockCallRuntimeStore>();
    auto authz = std::make_shared<MockOrderCallAuthorizer>();
    auto ice = std::make_shared<MockIceServerProvider>();
    auto bcast = std::make_shared<MockCallSignalingBroadcaster>();
    auto wakeup = std::make_shared<MockCallWakeupNotifier>();
    auto ids = std::make_shared<CountingIdentifierSource>();
    auto clock = std::make_shared<FixedClock>(std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}});

    EXPECT_CALL(*calls, FindByClientId(_, _)).WillOnce(Return(std::optional<Call>{}));
    EXPECT_CALL(*convs, FindById(_)).WillOnce(Return(std::optional<Conversation>{OrderConversation()}));
    EXPECT_CALL(*authz, IsCallPermitted(_, _, _)).WillOnce(Return(true));
    EXPECT_CALL(*runtime, CheckAndRecordStartRate(_, 5, std::chrono::seconds{60})).WillOnce(Return(true));
    EXPECT_CALL(*runtime, AcquireActiveCall(_, _, _, _)).WillOnce(Return(CallLockOutcome::kAcquired));
    EXPECT_CALL(*calls, Create(_)).WillOnce([](const Call& c) {
        return CreateCallResult{.call = c, .created = true};
    });
    EXPECT_CALL(*runtime, StoreOffer(_, _, std::chrono::seconds{45})).WillOnce(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*bcast, PublishCallSignal(*PrincipalId::From("courier-1"), _))
        .WillOnce([](const PrincipalId&, const CallSignal& sig) {
            EXPECT_EQ(sig.kind, CallSignalKind::kIncoming);
            EXPECT_EQ(sig.expiry_seconds, 40U);
            return std::expected<void, CommunicationError>{};
        });
    EXPECT_CALL(*wakeup, SendWakeup(*PrincipalId::From("courier-1"), CallWakeupKind::kIncoming, _, _, _, _, _))
        .WillOnce(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*ice, Mint(*PrincipalId::From("buyer-1"))).WillOnce(Return(SampleIce()));

    ManageCall manage(convs, calls, runtime, authz, ice, bcast, wakeup, ids, clock);
    auto res = manage.StartCall("buyer-1", "conv-1", "ccall-1", "sess-buyer", kAudioOffer);
    ASSERT_TRUE(res.has_value());
    EXPECT_FALSE(res->duplicate);
    EXPECT_EQ(res->call.State(), CallState::kInitiated);
    ASSERT_TRUE(res->ice.has_value());
    EXPECT_EQ(res->ice->policy, IceTransportPolicy::kRelay);
}

TEST(ManageCallTest, RejectsWhenCalleeBusyOrRateLimited) {
    auto convs = std::make_shared<MockConversationRepository>();
    auto calls = std::make_shared<MockCallRepository>();
    auto runtime = std::make_shared<MockCallRuntimeStore>();
    auto authz = std::make_shared<MockOrderCallAuthorizer>();
    auto ice = std::make_shared<MockIceServerProvider>();
    auto bcast = std::make_shared<MockCallSignalingBroadcaster>();
    auto wakeup = std::make_shared<MockCallWakeupNotifier>();
    auto ids = std::make_shared<CountingIdentifierSource>();
    auto clock = std::make_shared<FixedClock>(std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}});

    EXPECT_CALL(*calls, FindByClientId(_, _)).WillRepeatedly(Return(std::optional<Call>{}));
    EXPECT_CALL(*convs, FindById(_)).WillRepeatedly(Return(std::optional<Conversation>{OrderConversation()}));
    EXPECT_CALL(*authz, IsCallPermitted(_, _, _)).WillRepeatedly(Return(true));
    EXPECT_CALL(*runtime, CheckAndRecordStartRate(_, _, _))
        .WillOnce(Return(false))
        .WillOnce(Return(true));
    EXPECT_CALL(*runtime, AcquireActiveCall(_, _, _, _)).WillOnce(Return(CallLockOutcome::kBusy));

    ManageCall manage(convs, calls, runtime, authz, ice, bcast, wakeup, ids, clock);
    EXPECT_EQ(manage.StartCall("buyer-1", "conv-1", "c1", "s1", kAudioOffer).error(),
              CommunicationError::kRateLimited);
    EXPECT_EQ(manage.StartCall("buyer-1", "conv-1", "c2", "s1", kAudioOffer).error(),
              CommunicationError::kCalleeBusy);
}

TEST(ManageCallTest, AcceptNotifiesCallerAndCalleeOtherDevicesAndSweepMissesExpired) {
    auto convs = std::make_shared<MockConversationRepository>();
    auto calls = std::make_shared<MockCallRepository>();
    auto runtime = std::make_shared<MockCallRuntimeStore>();
    auto authz = std::make_shared<MockOrderCallAuthorizer>();
    auto ice = std::make_shared<MockIceServerProvider>();
    auto bcast = std::make_shared<MockCallSignalingBroadcaster>();
    auto wakeup = std::make_shared<MockCallWakeupNotifier>();
    auto ids = std::make_shared<CountingIdentifierSource>();
    const auto t0 = std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}};
    auto clock = std::make_shared<FixedClock>(t0 + std::chrono::seconds{45});

    auto call = *Call::Start(
        *CallId::From("call-1"),
        *ConversationId::From("conv-1"),
        *OrderNumber::From("ORD-20261223-0042"),
        *PrincipalId::From("buyer-1"),
        *PrincipalId::From("courier-1"),
        *ClientCallId::From("ccall-1"),
        *SessionId::From("sess-buyer"),
        t0
    );

    EXPECT_CALL(*calls, FindById(*CallId::From("call-1"))).WillOnce(Return(std::optional<Call>{call}));
    EXPECT_CALL(*calls, Update(_)).WillRepeatedly(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*runtime, ClearCallEphemeral(_)).WillRepeatedly(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*bcast, PublishCallSignal(*PrincipalId::From("buyer-1"), _))
        .WillRepeatedly(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*bcast, PublishCallSignal(*PrincipalId::From("courier-1"), _))
        .WillRepeatedly(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*ice, Mint(*PrincipalId::From("courier-1"))).WillOnce(Return(SampleIce()));

    ManageCall manage(convs, calls, runtime, authz, ice, bcast, wakeup, ids, clock);
    auto accepted = manage.AcceptCall("courier-1", "call-1", "sess-courier-a", kAudioAnswer);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(accepted->call.State(), CallState::kActive);

    EXPECT_CALL(*calls, FindExpiredRinging(_, _)).WillOnce(Return(std::vector<Call>{call}));
    EXPECT_CALL(*calls, FindExpiredActive(_, _)).WillOnce(Return(std::vector<Call>{}));
    EXPECT_CALL(*runtime, ReleaseActiveCall(_, _, _)).WillOnce(Return(std::expected<void, CommunicationError>{}));
    EXPECT_CALL(*wakeup, SendWakeup(*PrincipalId::From("courier-1"), CallWakeupKind::kCancelled, _, _, _, _, _))
        .WillOnce(Return(std::expected<void, CommunicationError>{}));

    EXPECT_EQ(manage.SweepExpiredCalls(), 1U);
}

TEST(MintIceServersTest, FailsClosedWhenOrderAuthorizerUnavailable) {
    auto convs = std::make_shared<MockConversationRepository>();
    auto calls = std::make_shared<MockCallRepository>();
    auto authz = std::make_shared<MockOrderCallAuthorizer>();
    auto ice = std::make_shared<MockIceServerProvider>();

    EXPECT_CALL(*convs, FindById(_)).WillOnce(Return(std::optional<Conversation>{OrderConversation()}));
    EXPECT_CALL(*authz, IsCallPermitted(_, _, _))
        .WillOnce(Return(std::unexpected(CommunicationError::kDependencyUnavailable)));

    MintIceServers mint(convs, calls, authz, ice);
    auto res = mint.Execute("buyer-1", "conv-1", "");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error(), CommunicationError::kDependencyUnavailable);
}

}  // namespace
