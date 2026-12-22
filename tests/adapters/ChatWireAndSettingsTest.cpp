#include <gtest/gtest.h>
#include <future>

#include "communication/v1/chat.pb.h"

#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"
#include "adapters/http/RequestWorkers.hpp"
#include "adapters/observability/Metrics.hpp"
#include "adapters/wire/ChatWire.hpp"
#include "support/Sample.hpp"

namespace communication::adapters::wire {
namespace {

TEST(ChatWireTest, SerializesHttpResponsesAsProtoJsonCamelCase) {
    const app::ConversationView view{
        .conversation = communication::testing::Conversation(
            "conv-1",
            "buyer",
            "merchant",
            communication::testing::Order("KNX-100")
        ),
        .unread_count = 2,
        .last_read_message = communication::testing::MessageId("msg-9"),
        .counterpart_online = true,
    };

    ::communication::v1::OpenConversationResponse response;
    *response.mutable_conversation() = ToProto(view, communication::testing::Principal("buyer"));

    const auto json = ToProtoJson(response);
    ASSERT_TRUE(json.has_value());
    EXPECT_NE(json->find("\"orderNumber\":\"KNX-100\""), std::string::npos);
    EXPECT_NE(json->find("\"unreadCount\":\"2\""), std::string::npos);
    EXPECT_NE(json->find("\"lastReadMessageId\":\"msg-9\""), std::string::npos);
    EXPECT_NE(json->find("\"counterpartOnline\":true"), std::string::npos);
}

TEST(ChatWireTest, ParsesOpenConversationRequestAndRejectsUnknownFields) {
    const auto parsed = ParseOpenConversationJson(
        R"({"counterpart":"merchant-1","orderNumber":"KNX-2026"})"
    );
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->counterpart(), "merchant-1");
    ASSERT_TRUE(parsed->has_order_number());
    EXPECT_EQ(parsed->order_number(), "KNX-2026");

    EXPECT_FALSE(ParseOpenConversationJson(R"({"counterpart":"m","evil":1})").has_value());
    EXPECT_FALSE(ParseOpenConversationJson("").has_value());
}

TEST(RedisUrlTest, ParsesPlainAndTlsRedisUrls) {
    const auto plain = cache::ParseRedisUrl("redis://communication:secret@kinetix-redis:6379/2");
    ASSERT_TRUE(plain.has_value());
    EXPECT_FALSE(plain->use_tls);
    EXPECT_EQ(plain->username, "communication");
    EXPECT_EQ(plain->password, "secret");
    EXPECT_EQ(plain->host, "kinetix-redis");
    EXPECT_EQ(plain->port, 6379);
    EXPECT_EQ(plain->db, 2);

    const auto tls = cache::ParseRedisUrl("rediss://:pass@redis.internal:6380");
    ASSERT_TRUE(tls.has_value());
    EXPECT_TRUE(tls->use_tls);
    EXPECT_EQ(tls->password, "pass");
    EXPECT_EQ(tls->port, 6380);

    EXPECT_FALSE(cache::ParseRedisUrl("http://localhost:6379").has_value());
    EXPECT_FALSE(cache::ParseRedisUrl("redis://localhost:99999").has_value());
}

TEST(MetricsTest, RendersPrometheusCountersAndGauges) {
    observability::Metrics metrics;
    metrics.IncOutboxAccepted();
    metrics.IncOutboxRefused();
    metrics.IncOutboxRedelivered();
    metrics.IncReadAccepted();
    metrics.SetMqttBroadcasterUp(true);
    metrics.SetMqttConsumerUp(true);

    const std::string output = metrics.RenderPrometheus();
    EXPECT_NE(output.find("communication_outbox_messages_total{outcome=\"accepted\"} 1"), std::string::npos);
    EXPECT_NE(output.find("communication_outbox_messages_total{outcome=\"refused\"} 1"), std::string::npos);
    EXPECT_NE(output.find("communication_outbox_messages_total{outcome=\"redelivered\"} 1"), std::string::npos);
    EXPECT_NE(output.find("communication_read_commands_total{outcome=\"accepted\"} 1"), std::string::npos);
    EXPECT_NE(output.find("communication_mqtt_connected{role=\"consumer\"} 1"), std::string::npos);
}

TEST(RequestWorkersTest, RejectsSubmissionsWhenQueueCapacityIsExhausted) {
    std::promise<void> started;
    std::promise<void> release;
    auto release_fut = release.get_future().share();
    http::RequestWorkers workers(1, 1);

    ASSERT_TRUE(workers.Submit([&started, release_fut] {
        started.set_value();
        release_fut.wait();
    }));
    started.get_future().wait();

    ASSERT_TRUE(workers.Submit([] {}));
    EXPECT_FALSE(workers.Submit([] {}));

    release.set_value();
}

}  // namespace
}  // namespace communication::adapters::wire
