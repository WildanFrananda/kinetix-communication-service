#include <memory>
#include <optional>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "communication/v1/chat.pb.h"

#include "adapters/mqtt/MqttCommandDispatcher.hpp"
#include "adapters/observability/Metrics.hpp"
#include "adapters/wire/ChatWire.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/SendMessage.hpp"
#include "support/CountingIdentifierSource.hpp"
#include "support/FixedClock.hpp"
#include "support/MockConversationRepository.hpp"
#include "support/MockMessageBroadcaster.hpp"
#include "support/MockMessageRepository.hpp"
#include "support/MockPresenceAndUnreadStore.hpp"
#include "support/MockReadStateRepository.hpp"
#include "support/Sample.hpp"

namespace communication::adapters::mqtt {
namespace {

using communication::testing::kNoon;
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

class MqttCommandDispatcherTest : public ::testing::Test {
  protected:
    std::shared_ptr<NiceMock<communication::testing::MockConversationRepository>> conversations_ =
        std::make_shared<NiceMock<communication::testing::MockConversationRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockMessageRepository>> messages_ =
        std::make_shared<NiceMock<communication::testing::MockMessageRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockReadStateRepository>> read_states_ =
        std::make_shared<NiceMock<communication::testing::MockReadStateRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockMessageBroadcaster>> broadcaster_ =
        std::make_shared<NiceMock<communication::testing::MockMessageBroadcaster>>();
    std::shared_ptr<NiceMock<communication::testing::MockPresenceAndUnreadStore>> presence_unread_ =
        std::make_shared<NiceMock<communication::testing::MockPresenceAndUnreadStore>>();
    std::shared_ptr<communication::testing::CountingIdentifierSource> identifiers_ =
        std::make_shared<communication::testing::CountingIdentifierSource>();
    std::shared_ptr<communication::testing::FixedClock> clock_ =
        std::make_shared<communication::testing::FixedClock>(kNoon);
    std::shared_ptr<observability::Metrics> metrics_ = std::make_shared<observability::Metrics>();

    MqttCommandDispatcher Subject() {
        auto send = std::make_shared<app::SendMessage>(
            conversations_,
            messages_,
            broadcaster_,
            presence_unread_,
            identifiers_,
            clock_
        );
        auto mark_read = std::make_shared<app::MarkConversationRead>(
            conversations_,
            messages_,
            read_states_,
            broadcaster_,
            presence_unread_,
            clock_
        );
        return MqttCommandDispatcher(
            "kinetix/communication",
            "communication",
            std::move(send),
            std::move(mark_read),
            presence_unread_,
            metrics_
        );
    }

    void ConversationExists() {
        ON_CALL(*conversations_, FindById(_))
            .WillByDefault(Return(std::optional<domain::Conversation>{
                communication::testing::Conversation("conv-1", "buyer", "merchant")
            }));
    }
};

TEST_F(MqttCommandDispatcherTest, AcceptsValidBinaryOutboxAndPublishesCorrelatedReply) {
    ConversationExists();
    ON_CALL(*messages_, Append(_))
        .WillByDefault([](const domain::Message& candidate) {
            return std::expected<ports::AppendResult, domain::CommunicationError>{
                ports::AppendResult{.message = candidate, .created = true}
            };
        });
    ON_CALL(*broadcaster_, Publish(_, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*presence_unread_, TouchPresence(_))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*presence_unread_, IncrementUnread(_, _, _))
        .WillByDefault(Return(std::expected<std::int64_t, domain::CommunicationError>{1}));

    ::communication::v1::SendMessageCommand cmd;
    cmd.set_client_msg_id("cmsg-42");
    cmd.set_conversation_id("conv-1");
    cmd.set_body("Hello merchant");

    const auto decision = Subject().Handle(
        "kinetix/communication/principals/buyer/outbox",
        wire::SerializeBinary(cmd),
        false,
        "corr-42"
    );

    EXPECT_TRUE(decision.send_puback);
    ASSERT_TRUE(decision.reply.has_value());
    EXPECT_EQ(decision.reply->topic, "kinetix/communication/principals/buyer/replies");
    EXPECT_EQ(decision.reply->correlation_data, "corr-42");

    ::communication::v1::CommandReply reply;
    ASSERT_TRUE(reply.ParseFromString(decision.reply->payload));
    EXPECT_EQ(reply.correlation_id(), "corr-42");
    ASSERT_TRUE(reply.has_send_message());
    EXPECT_EQ(reply.send_message().status(), ::communication::v1::COMMAND_STATUS_ACCEPTED);
    EXPECT_EQ(reply.send_message().message().client_msg_id(), "cmsg-42");
    EXPECT_FALSE(reply.send_message().duplicate());
    EXPECT_TRUE(reply.send_message().delivered_live());
}

TEST_F(MqttCommandDispatcherTest, WithholdsPubackOnOutboxDependencyOutage) {
    ConversationExists();
    ON_CALL(*messages_, Append(_))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    ::communication::v1::SendMessageCommand cmd;
    cmd.set_client_msg_id("cmsg-42");
    cmd.set_conversation_id("conv-1");
    cmd.set_body("Hello");

    const auto decision = Subject().Handle(
        "kinetix/communication/principals/buyer/outbox",
        wire::SerializeBinary(cmd),
        true,
        "corr-42"
    );

    EXPECT_FALSE(decision.send_puback);
    EXPECT_FALSE(decision.reply.has_value());
}

TEST_F(MqttCommandDispatcherTest, HandlesMarkReadSecurityPrivacyAndFeedback) {
    ConversationExists();

    ::communication::v1::MarkReadCommand cmd;
    cmd.set_client_req_id("req-9");
    cmd.set_conversation_id("conv-1");
    cmd.set_last_read_message_id("msg-5");

    // Non-participant must receive collapsed conversation_not_found + PUBACK.
    const auto stranger_decision = Subject().Handle(
        "kinetix/communication/principals/stranger/read",
        wire::SerializeBinary(cmd),
        false,
        "req-9"
    );
    EXPECT_TRUE(stranger_decision.send_puback);
    ASSERT_TRUE(stranger_decision.reply.has_value());
    EXPECT_EQ(stranger_decision.reply->topic, "kinetix/communication/principals/stranger/replies");

    ::communication::v1::CommandReply refused;
    ASSERT_TRUE(refused.ParseFromString(stranger_decision.reply->payload));
    ASSERT_TRUE(refused.has_mark_read());
    EXPECT_EQ(refused.mark_read().status(), ::communication::v1::COMMAND_STATUS_REFUSED);
    EXPECT_EQ(refused.mark_read().error(), "conversation_not_found");

    // Valid participant advances cursor and receives exact unread count reply.
    ON_CALL(*messages_, FindInConversation(_, _))
        .WillByDefault(Return(std::optional<domain::Message>{
            communication::testing::Message("msg-5", "conv-1", "merchant", "cmsg-5", "shipped")
        }));
    const domain::ReadState state(
        communication::testing::ConversationId("conv-1"),
        communication::testing::Principal("buyer"),
        communication::testing::MessageId("msg-5"),
        kNoon
    );
    ON_CALL(*read_states_, Advance(_, _, _, kNoon))
        .WillByDefault(Return(ports::ReadAdvanceResult{
            .state = state,
            .advanced = true,
            .receipt_pending = true,
            .unread_count = 1,
            .last_read_sent_at_ms = 1'700'000'000'000,
        }));
    ON_CALL(*read_states_, MarkReceiptPublished(_, _, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*presence_unread_, TouchPresence(_))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*presence_unread_, SetUnread(_, _, _, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    ON_CALL(*broadcaster_, PublishReadReceipt(_, _, _))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));

    const auto ok_decision = Subject().Handle(
        "kinetix/communication/principals/buyer/read",
        wire::SerializeBinary(cmd),
        false,
        "req-9"
    );
    EXPECT_TRUE(ok_decision.send_puback);
    ASSERT_TRUE(ok_decision.reply.has_value());

    ::communication::v1::CommandReply accepted;
    ASSERT_TRUE(accepted.ParseFromString(ok_decision.reply->payload));
    ASSERT_TRUE(accepted.has_mark_read());
    EXPECT_EQ(accepted.mark_read().status(), ::communication::v1::COMMAND_STATUS_ACCEPTED);
    EXPECT_EQ(accepted.mark_read().unread_count(), 1);
    EXPECT_TRUE(accepted.mark_read().advanced());
    EXPECT_EQ(accepted.mark_read().read_state().last_read_message_id(), "msg-5");
}

TEST_F(MqttCommandDispatcherTest, RejectsOversizedReadPayloadWithoutCrashing) {
    const std::string bomb(MqttCommandDispatcher::kMaxReadPayloadBytes + 1, 'x');
    const auto decision = Subject().Handle(
        "kinetix/communication/principals/buyer/read",
        bomb,
        false,
        "req-bomb"
    );

    EXPECT_TRUE(decision.send_puback);
    ASSERT_TRUE(decision.reply.has_value());
    ::communication::v1::CommandReply reply;
    ASSERT_TRUE(reply.ParseFromString(decision.reply->payload));
    ASSERT_TRUE(reply.has_mark_read());
    EXPECT_EQ(reply.mark_read().status(), ::communication::v1::COMMAND_STATUS_REFUSED);
    EXPECT_EQ(reply.mark_read().error(), "malformed_input");
}

TEST_F(MqttCommandDispatcherTest, RejectsOversizedCorrelationDataWithBoundedRefusal) {
    ConversationExists();
    ::communication::v1::MarkReadCommand cmd;
    cmd.set_client_req_id("req-1");
    cmd.set_conversation_id("conv-1");
    cmd.set_last_read_message_id("msg-5");

    const std::string huge_corr(MqttCommandDispatcher::kMaxCorrelationDataBytes + 512, 'c');
    const auto decision = Subject().Handle(
        "kinetix/communication/principals/buyer/read",
        wire::SerializeBinary(cmd),
        false,
        huge_corr
    );

    EXPECT_TRUE(decision.send_puback);
    ASSERT_TRUE(decision.reply.has_value());
    EXPECT_LE(decision.reply->correlation_data.size(), MqttCommandDispatcher::kMaxCorrelationDataBytes);
    EXPECT_LE(decision.reply->payload.size(), MqttCommandDispatcher::kMaxReplyPayloadBytes);
    ::communication::v1::CommandReply reply;
    ASSERT_TRUE(reply.ParseFromString(decision.reply->payload));
    ASSERT_TRUE(reply.has_mark_read());
    EXPECT_EQ(reply.mark_read().status(), ::communication::v1::COMMAND_STATUS_REFUSED);
    EXPECT_EQ(reply.mark_read().error(), "malformed_input");
}

TEST_F(MqttCommandDispatcherTest, TracksMultiDevicePresenceAndIgnoresServiceOwnConnections) {
    EXPECT_CALL(
        *presence_unread_,
        RecordSessionConnected(communication::testing::Principal("buyer"), "android-1")
    )
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));
    EXPECT_CALL(
        *presence_unread_,
        RecordSessionDisconnected(communication::testing::Principal("buyer"), "android-1")
    )
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));

    const auto conn = Subject().Handle(
        "$SYS/brokers/emqx@node1/clients/android-1/connected",
        R"({"username":"buyer","clientid":"android-1"})",
        false,
        ""
    );
    EXPECT_TRUE(conn.send_puback);

    const auto disc = Subject().Handle(
        "$SYS/brokers/emqx@node1/clients/android-1/disconnected",
        R"({"username":"buyer","clientid":"android-1"})",
        false,
        ""
    );
    EXPECT_TRUE(disc.send_puback);

    const auto self_conn = Subject().Handle(
        "$SYS/brokers/emqx@node1/clients/kinetix-communication-in/connected",
        R"({"username":"communication","clientid":"kinetix-communication-in"})",
        false,
        ""
    );
    EXPECT_TRUE(self_conn.send_puback);
}

}  // namespace
}  // namespace communication::adapters::mqtt
