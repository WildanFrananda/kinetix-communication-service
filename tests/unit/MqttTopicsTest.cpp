#include <gtest/gtest.h>

#include "adapters/mqtt/MqttTopics.hpp"

namespace communication::adapters::mqtt {
namespace {

TEST(MqttTopicsTest, ParsesOutboxAndReadTopicsStrictly) {
    const auto outbox =
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/buyer-1/outbox");
    ASSERT_TRUE(outbox.has_value());
    EXPECT_EQ(outbox->kind, InboundTopicKind::kOutbox);
    EXPECT_EQ(outbox->identifier, "buyer-1");

    const auto read =
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/buyer-1/read");
    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(read->kind, InboundTopicKind::kRead);
    EXPECT_EQ(read->identifier, "buyer-1");

    const auto call =
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/buyer-1/call");
    ASSERT_TRUE(call.has_value());
    EXPECT_EQ(call->kind, InboundTopicKind::kCall);
    EXPECT_EQ(call->identifier, "buyer-1");
    EXPECT_EQ(
        SharedCallFilter("kinetix/communication"),
        "$share/communication/kinetix/communication/principals/+/call"
    );
    EXPECT_EQ(
        CallsTopic("kinetix/communication", *domain::PrincipalId::From("buyer-1")),
        "kinetix/communication/principals/buyer-1/calls"
    );
}

TEST(MqttTopicsTest, RejectsWildcardsExtraSegmentsAndWrongPrefix) {
    EXPECT_FALSE(
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/+/outbox")
            .has_value()
    );
    EXPECT_FALSE(
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/#/read")
            .has_value()
    );
    EXPECT_FALSE(
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/buyer/outbox/extra")
            .has_value()
    );
    EXPECT_FALSE(
        ParseInboundTopic("kinetix/communication", "other/prefix/principals/buyer/outbox")
            .has_value()
    );
    EXPECT_FALSE(
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals//outbox")
            .has_value()
    );
    EXPECT_FALSE(
        ParseInboundTopic("kinetix/communication", "kinetix/communication/principals/buyer/messages")
            .has_value()
    );
}

TEST(MqttTopicsTest, ParsesEmqxPresenceSystemTopics) {
    const auto connected = ParseInboundTopic(
        "kinetix/communication",
        "$SYS/brokers/emqx@127.0.0.1/clients/mobile-abc/connected"
    );
    ASSERT_TRUE(connected.has_value());
    EXPECT_EQ(connected->kind, InboundTopicKind::kClientConnected);
    EXPECT_EQ(connected->identifier, "mobile-abc");

    const auto disconnected = ParseInboundTopic(
        "kinetix/communication",
        "$SYS/brokers/emqx@127.0.0.1/clients/mobile-abc/disconnected"
    );
    ASSERT_TRUE(disconnected.has_value());
    EXPECT_EQ(disconnected->kind, InboundTopicKind::kClientDisconnected);
    EXPECT_EQ(disconnected->identifier, "mobile-abc");
}

}  // namespace
}  // namespace communication::adapters::mqtt
