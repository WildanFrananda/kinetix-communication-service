#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "communication/v1/call.pb.h"
#include "communication/v1/chat.pb.h"

#include "adapters/grpc/GrpcOrderCallAuthorizer.hpp"
#include "adapters/ice/CloudflareTurnIceProvider.hpp"
#include "adapters/ice/CoturnHmacIceProvider.hpp"
#include "adapters/mqtt/MqttCommandDispatcher.hpp"
#include "adapters/observability/Metrics.hpp"
#include "adapters/wire/ChatWire.hpp"
#include "app/ManageCall.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/SendMessage.hpp"
#include "support/CountingIdentifierSource.hpp"
#include "support/FixedClock.hpp"
#include "support/MockCallPorts.hpp"
#include "support/MockConversationRepository.hpp"
#include "support/MockMessageBroadcaster.hpp"
#include "support/MockMessageRepository.hpp"
#include "support/MockPresenceAndUnreadStore.hpp"
#include "support/MockReadStateRepository.hpp"
#include "support/Sample.hpp"

namespace communication::adapters {
namespace {

using communication::testing::kNoon;
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

constexpr const char* kAudioOfferSdp =
    "v=0\r\n"
    "o=- 1 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
    "a=rtpmap:111 opus/48000/2\r\n";

TEST(CoturnHmacIceProviderTest, MintsDeterministicRfc8489RelayCredentials) {
    auto clock = std::make_shared<communication::testing::FixedClock>(
        std::chrono::system_clock::time_point{std::chrono::seconds{1700000000}}
    );
    ice::CoturnHmacIceProvider provider(
        ice::CoturnHmacIceProvider::Config{
            .turn_urls =
                {
                    "turns:turn.wildanfrananda.my.id:443?transport=tcp",
                    "turn:turn.wildanfrananda.my.id:3478?transport=udp",
                },
            .shared_secret = "unit-test-shared-secret",
            .policy = domain::IceTransportPolicy::kRelay,
            .ttl = std::chrono::seconds{900},
        },
        clock
    );

    const auto minted = provider.Mint(communication::testing::Principal("buyer-1"));
    ASSERT_TRUE(minted.has_value());
    EXPECT_EQ(minted->policy, domain::IceTransportPolicy::kRelay);
    EXPECT_EQ(minted->ttl_seconds, 900);
    EXPECT_EQ(
        minted->expires_at,
        std::chrono::system_clock::time_point{std::chrono::seconds{1700000900}}
    );
    ASSERT_EQ(minted->servers.size(), 1u);
    EXPECT_EQ(minted->servers[0].urls.size(), 2u);
    EXPECT_EQ(minted->servers[0].username, "1700000900:buyer-1");
    EXPECT_EQ(minted->servers[0].credential.size(), 28u);

    const auto repeated = provider.Mint(communication::testing::Principal("buyer-1"));
    ASSERT_TRUE(repeated.has_value());
    EXPECT_EQ(repeated->servers[0].credential, minted->servers[0].credential);

    const auto other = provider.Mint(communication::testing::Principal("courier-9"));
    ASSERT_TRUE(other.has_value());
    EXPECT_NE(other->servers[0].credential, minted->servers[0].credential);
}

TEST(CoturnHmacIceProviderTest, FailsClosedWhenSecretOrUrlsMissing) {
    auto clock = std::make_shared<communication::testing::FixedClock>(kNoon);
    ice::CoturnHmacIceProvider missing_secret(
        ice::CoturnHmacIceProvider::Config{
            .turn_urls = {"turns:turn.example.invalid:443?transport=tcp"},
            .shared_secret = {},
            .policy = domain::IceTransportPolicy::kRelay,
            .ttl = std::chrono::seconds{900},
        },
        clock
    );
    const auto failed = missing_secret.Mint(communication::testing::Principal("buyer-1"));
    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error(), domain::CommunicationError::kDependencyUnavailable);
}

TEST(CloudflareTurnIceProviderTest, CallsGenerateEndpointParsesResponseAndAppliesPolicy) {
    auto clock = std::make_shared<communication::testing::FixedClock>(kNoon);
    std::string seen_path;
    std::string seen_body;

    ice::CloudflareTurnIceProvider provider(
        ice::CloudflareTurnIceProvider::Config{
            .turn_key_id = "cf-key-123",
            .api_token = "cf-secret-token",
            .policy = domain::IceTransportPolicy::kRelay,
            .ttl = std::chrono::seconds{600},
        },
        clock,
        [&](std::string_view path, std::string_view body)
            -> std::expected<std::string, domain::CommunicationError> {
            seen_path = std::string(path);
            seen_body = std::string(body);
            return std::string(
                R"({"iceServers":[{"urls":["turns:turn.cloudflare.com:5349?transport=tcp"],"username":"u1","credential":"c1"}]})"
            );
        }
    );

    const auto minted = provider.Mint(communication::testing::Principal("buyer-1"));
    ASSERT_TRUE(minted.has_value());
    EXPECT_EQ(seen_path, "/v1/turn/keys/cf-key-123/credentials/generate-ice-servers");
    EXPECT_EQ(seen_body, R"({"ttl":600})");
    EXPECT_EQ(minted->policy, domain::IceTransportPolicy::kRelay);
    EXPECT_EQ(minted->ttl_seconds, 600);
    ASSERT_EQ(minted->servers.size(), 1u);
    EXPECT_EQ(minted->servers[0].username, "u1");
    EXPECT_EQ(minted->servers[0].credential, "c1");
}

TEST(GrpcOrderCallAuthorizerTest, EnforcesActiveOrderEligibilityAcrossAllThreePairsAndGraceWindow) {
    using grpc::DispatchCallContext;
    using grpc::GrpcOrderCallAuthorizer;
    using grpc::OrderCallContext;

    const auto buyer = communication::testing::Principal("buyer-1");
    const auto seller = communication::testing::Principal("seller-1");
    const auto courier = communication::testing::Principal("courier-1");
    const auto stranger = communication::testing::Principal("stranger-1");

    const OrderCallContext active_order{
        .found = true,
        .status = ::common::v1::ORDER_STATUS_IN_TRANSIT,
        .customer_principal_id = "buyer-1",
        .merchant_principal_id = "seller-1",
    };

    // Buyer <-> Seller active order allowed in both directions.
    EXPECT_TRUE(GrpcOrderCallAuthorizer::EvaluateBuyerSellerEligibility(active_order, buyer, seller));
    EXPECT_TRUE(GrpcOrderCallAuthorizer::EvaluateBuyerSellerEligibility(active_order, seller, buyer));
    EXPECT_FALSE(GrpcOrderCallAuthorizer::EvaluateBuyerSellerEligibility(active_order, buyer, courier));
    EXPECT_FALSE(GrpcOrderCallAuthorizer::EvaluateBuyerSellerEligibility(active_order, buyer, stranger));

    // Non-active order statuses are refused.
    for (const auto blocked_status : {
             ::common::v1::ORDER_STATUS_PENDING_PAYMENT,
             ::common::v1::ORDER_STATUS_COMPLETED,
             ::common::v1::ORDER_STATUS_CANCELLED,
             ::common::v1::ORDER_STATUS_REFUNDED,
             ::common::v1::ORDER_STATUS_UNSPECIFIED,
         }) {
        OrderCallContext inactive = active_order;
        inactive.status = blocked_status;
        EXPECT_FALSE(GrpcOrderCallAuthorizer::EvaluateBuyerSellerEligibility(inactive, buyer, seller));
    }

    // Buyer <-> Courier and Seller <-> Courier allowed while ASSIGNED or PICKED_UP.
    const DispatchCallContext assigned_dispatch{
        .found = true,
        .status = ::fleet::v1::DISPATCH_CALL_STATUS_ASSIGNED,
        .courier_principal_id = "courier-1",
        .delivered_at = std::nullopt,
    };
    EXPECT_TRUE(GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
        active_order, assigned_dispatch, buyer, courier, kNoon, std::chrono::seconds{1800}
    ));
    EXPECT_TRUE(GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
        active_order, assigned_dispatch, courier, seller, kNoon, std::chrono::seconds{1800}
    ));
    EXPECT_FALSE(GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
        active_order, assigned_dispatch, stranger, courier, kNoon, std::chrono::seconds{1800}
    ));

    // Delivered courier allowed within 30m grace window and refused 1s after.
    OrderCallContext delivered_order = active_order;
    delivered_order.status = ::common::v1::ORDER_STATUS_DELIVERED;
    const DispatchCallContext delivered_dispatch{
        .found = true,
        .status = ::fleet::v1::DISPATCH_CALL_STATUS_DELIVERED,
        .courier_principal_id = "courier-1",
        .delivered_at = kNoon,
    };
    EXPECT_TRUE(GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
        delivered_order,
        delivered_dispatch,
        buyer,
        courier,
        kNoon + std::chrono::seconds{1800},
        std::chrono::seconds{1800}
    ));
    EXPECT_FALSE(GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
        delivered_order,
        delivered_dispatch,
        buyer,
        courier,
        kNoon + std::chrono::seconds{1801},
        std::chrono::seconds{1800}
    ));
    EXPECT_FALSE(GrpcOrderCallAuthorizer::EvaluateCourierEligibility(
        delivered_order,
        DispatchCallContext{
            .found = true,
            .status = ::fleet::v1::DISPATCH_CALL_STATUS_CANCELLED,
            .courier_principal_id = "courier-1",
            .delivered_at = std::nullopt,
        },
        buyer,
        courier,
        kNoon,
        std::chrono::seconds{1800}
    ));
}

TEST(ChatWireCallTest, SerializesCallResponsesAndParsesMintIceRequest) {
    const auto parsed = wire::ParseMintIceServersJson(
        R"({"conversationId":"conv-1","callId":"call-9"})"
    );
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->conversation_id(), "conv-1");
    ASSERT_TRUE(parsed->has_call_id());
    EXPECT_EQ(parsed->call_id(), "call-9");

    EXPECT_FALSE(wire::ParseMintIceServersJson(R"({"conversationId":"conv-1","evil":true})").has_value());
    EXPECT_FALSE(wire::ParseMintIceServersJson("").has_value());

    const auto call = domain::Call::Start(
        *domain::CallId::From("call-1"),
        communication::testing::ConversationId("conv-1"),
        communication::testing::Order("KNX-100"),
        communication::testing::Principal("buyer"),
        communication::testing::Principal("courier"),
        *domain::ClientCallId::From("cc-1"),
        *domain::SessionId::From("sess-caller"),
        kNoon
    );
    ASSERT_TRUE(call.has_value());

    const app::CallView view{
        .call = *call,
        .sdp_offer = std::string(kAudioOfferSdp),
        .pending_ice_candidates =
            {
                *domain::IceCandidateData::From("candidate:1 1 udp 2122 10.0.0.1 5000 typ relay", "0", 0),
            },
        .ring_expires_at = kNoon + std::chrono::seconds{40},
    };
    const auto json = wire::ToProtoJson(wire::ToProto(view));
    ASSERT_TRUE(json.has_value());
    EXPECT_NE(json->find("\"orderNumber\":\"KNX-100\""), std::string::npos);
    EXPECT_NE(json->find("\"sdpOffer\""), std::string::npos);
    EXPECT_NE(json->find("\"pendingIceCandidates\""), std::string::npos);
}

TEST(MqttCallCommandDispatcherTest, DispatchesStartCallAndWithholdsPubackOnOutage) {
    auto conversations = std::make_shared<NiceMock<communication::testing::MockConversationRepository>>();
    auto messages = std::make_shared<NiceMock<communication::testing::MockMessageRepository>>();
    auto read_states = std::make_shared<NiceMock<communication::testing::MockReadStateRepository>>();
    auto broadcaster = std::make_shared<NiceMock<communication::testing::MockMessageBroadcaster>>();
    auto presence_unread = std::make_shared<NiceMock<communication::testing::MockPresenceAndUnreadStore>>();
    auto calls = std::make_shared<NiceMock<communication::testing::MockCallRepository>>();
    auto runtime = std::make_shared<NiceMock<communication::testing::MockCallRuntimeStore>>();
    auto authorizer = std::make_shared<NiceMock<communication::testing::MockOrderCallAuthorizer>>();
    auto ice = std::make_shared<NiceMock<communication::testing::MockIceServerProvider>>();
    auto call_broadcaster = std::make_shared<NiceMock<communication::testing::MockCallSignalingBroadcaster>>();
    auto wakeup = std::make_shared<NiceMock<communication::testing::MockCallWakeupNotifier>>();
    auto ids = std::make_shared<communication::testing::CountingIdentifierSource>();
    auto clock = std::make_shared<communication::testing::FixedClock>(kNoon);
    auto metrics = std::make_shared<observability::Metrics>();

    auto send = std::make_shared<app::SendMessage>(
        conversations, messages, broadcaster, presence_unread, ids, clock
    );
    auto mark_read = std::make_shared<app::MarkConversationRead>(
        conversations, messages, read_states, broadcaster, presence_unread, clock
    );
    auto manage_call = std::make_shared<app::ManageCall>(
        conversations, calls, runtime, authorizer, ice, call_broadcaster, wakeup, ids, clock
    );

    mqtt::MqttCommandDispatcher dispatcher(
        "kinetix/communication",
        "communication",
        send,
        mark_read,
        presence_unread,
        metrics,
        manage_call
    );

    ON_CALL(*conversations, FindById(_))
        .WillByDefault(Return(std::optional<domain::Conversation>{
            communication::testing::Conversation(
                "conv-1", "buyer", "courier", communication::testing::Order("KNX-555")
            )
        }));
    ON_CALL(*calls, FindByClientId(_, _))
        .WillByDefault(Return(std::optional<domain::Call>{}));
    ON_CALL(*authorizer, IsCallPermitted(_, _, _)).WillByDefault(Return(true));
    ON_CALL(*runtime, CheckAndRecordStartRate(_, _, _)).WillByDefault(Return(true));
    ON_CALL(*runtime, AcquireActiveCall(_, _, _, _))
        .WillByDefault(Return(ports::CallLockOutcome::kAcquired));
    ON_CALL(*calls, Create(_))
        .WillByDefault([](const domain::Call& c) {
            return std::expected<ports::CreateCallResult, domain::CommunicationError>{
                ports::CreateCallResult{.call = c, .created = true}
            };
        });
    ON_CALL(*runtime, StoreOffer(_, _, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*ice, Mint(_))
        .WillByDefault(Return(domain::IceServerConfig{
            .servers = {{.urls = {"turns:turn.example:443?transport=tcp"}, .username = "u", .credential = "p"}},
            .policy = domain::IceTransportPolicy::kRelay,
            .expires_at = kNoon + std::chrono::seconds{900},
            .ttl_seconds = 900,
        }));
    ON_CALL(*call_broadcaster, PublishCallSignal(_, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*wakeup, SendWakeup(_, _, _, _, _, _, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));

    ::communication::v1::CallCommand cmd;
    cmd.set_client_req_id("req-call-1");
    auto* start = cmd.mutable_start();
    start->set_client_call_id("cc-1");
    start->set_conversation_id("conv-1");
    start->set_caller_session_id("sess-buyer-1");
    start->set_sdp_offer(kAudioOfferSdp);

    const auto accepted = dispatcher.Handle(
        "kinetix/communication/principals/buyer/call",
        wire::SerializeBinary(cmd),
        false,
        "req-call-1"
    );
    EXPECT_TRUE(accepted.send_puback);
    ASSERT_TRUE(accepted.reply.has_value());
    EXPECT_EQ(accepted.reply->topic, "kinetix/communication/principals/buyer/replies");

    ::communication::v1::CommandReply reply;
    ASSERT_TRUE(reply.ParseFromString(accepted.reply->payload));
    ASSERT_TRUE(reply.has_call());
    EXPECT_EQ(reply.call().status(), ::communication::v1::CALL_COMMAND_STATUS_ACCEPTED);
    EXPECT_EQ(reply.call().call().order_number(), "KNX-555");
    ASSERT_TRUE(reply.call().has_ice());
    EXPECT_EQ(
        reply.call().ice().transport_policy(),
        ::communication::v1::ICE_TRANSPORT_POLICY_RELAY
    );

    // Dependency outage must withhold PUBACK.
    EXPECT_CALL(*authorizer, IsCallPermitted(_, _, _))
        .WillOnce(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));
    const auto transient = dispatcher.Handle(
        "kinetix/communication/principals/buyer/call",
        wire::SerializeBinary(cmd),
        true,
        "req-call-2"
    );
    EXPECT_FALSE(transient.send_puback);
    EXPECT_FALSE(transient.reply.has_value());

    // Stranger calling StartCall collapses kNotAParticipant -> conversation_not_found.
    const auto stranger = dispatcher.Handle(
        "kinetix/communication/principals/stranger/call",
        wire::SerializeBinary(cmd),
        false,
        "req-call-3"
    );
    EXPECT_TRUE(stranger.send_puback);
    ASSERT_TRUE(stranger.reply.has_value());
    ::communication::v1::CommandReply stranger_reply;
    ASSERT_TRUE(stranger_reply.ParseFromString(stranger.reply->payload));
    ASSERT_TRUE(stranger_reply.has_call());
    EXPECT_EQ(stranger_reply.call().status(), ::communication::v1::CALL_COMMAND_STATUS_REFUSED);
    EXPECT_EQ(stranger_reply.call().error(), "conversation_not_found");
}

}  // namespace
}  // namespace communication::adapters
