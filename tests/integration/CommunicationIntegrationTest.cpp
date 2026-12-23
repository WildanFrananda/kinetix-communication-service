#include <QCoreApplication>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <gtest/gtest.h>
#include <mqtt/sync_client.hpp>
#include <orm/databaseconnection.hpp>

#include "communication/v1/chat.pb.h"

#include "adapters/auth/JwksPrincipalAuthenticator.hpp"
#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"
#include "adapters/http/RequestWorkers.hpp"
#include "adapters/mqtt/MqttCommandDispatcher.hpp"
#include "adapters/mqtt/MqttMessageBroadcaster.hpp"
#include "adapters/mqtt/MqttOutboxConsumer.hpp"
#include "adapters/observability/Metrics.hpp"
#include "adapters/persistence/DatabasePool.hpp"
#include "adapters/persistence/PostgresConversationRepository.hpp"
#include "adapters/persistence/PostgresMessageRepository.hpp"
#include "adapters/persistence/PostgresReadStateRepository.hpp"
#include "adapters/persistence/SqlMigrator.hpp"
#include "adapters/system/SystemClock.hpp"
#include "adapters/system/UuidIdentifierSource.hpp"
#include "adapters/wire/ChatWire.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/SendMessage.hpp"

namespace communication::integration {
namespace {

std::string RequireEnv(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        ADD_FAILURE() << "missing required integration environment variable: " << name
                      << " (integration suite must fail, never skip, when dependencies are absent)";
        return {};
    }
    return std::string(value);
}

struct MqttJwtClient {
    boost::asio::io_context io;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> guard;
    decltype(::MQTT_NS::make_tls_sync_client(
        std::declval<boost::asio::io_context&>(),
        std::declval<std::string>(),
        std::declval<std::uint16_t>(),
        ::MQTT_NS::protocol_version::v5
    )) client;
    std::thread thread;
    std::promise<bool> connected;
    std::atomic<bool> settled{false};

    MqttJwtClient(
        const std::string& host,
        std::uint16_t port,
        const std::string& ca_cert_path,
        const std::string& client_id,
        const std::string& username,
        const std::string& jwt
    ) : guard(boost::asio::make_work_guard(io)),
        client(::MQTT_NS::make_tls_sync_client(io, host, port, ::MQTT_NS::protocol_version::v5)) {
        client->get_ssl_context().load_verify_file(ca_cert_path);
        client->get_ssl_context().set_verify_mode(boost::asio::ssl::verify_peer);
        client->get_ssl_context().set_verify_callback(
            boost::asio::ssl::host_name_verification(host)
        );
        client->set_client_id(client_id);
        client->set_user_name(username);
        client->set_password(jwt);
        client->set_clean_start(true);
        client->set_v5_connack_handler(
            [this](bool, ::MQTT_NS::v5::connect_reason_code code, ::MQTT_NS::v5::properties) {
                if (!settled.exchange(true)) {
                    connected.set_value(code == ::MQTT_NS::v5::connect_reason_code::success);
                }
                return code == ::MQTT_NS::v5::connect_reason_code::success;
            }
        );
        client->set_error_handler([this](const ::MQTT_NS::error_code&) {
            if (!settled.exchange(true)) {
                connected.set_value(false);
            }
        });
        client->set_close_handler([this] {
            if (!settled.exchange(true)) {
                connected.set_value(false);
            }
        });
    }

    ~MqttJwtClient() {
        std::promise<void> closed;
        auto fut = closed.get_future();
        if (thread.joinable()) {
            boost::asio::post(io, [this, &closed] {
                try {
                    client->disconnect(std::chrono::milliseconds(500));
                } catch (...) {
                }
                try {
                    client->force_disconnect();
                } catch (...) {
                }
                closed.set_value();
            });
            static_cast<void>(fut.wait_for(std::chrono::seconds(2)));
        }
        guard.reset();
        io.stop();
        if (thread.joinable()) {
            thread.join();
        }
    }

    bool Connect() {
        client->connect();
        thread = std::thread([this] { io.run(); });
        auto fut = connected.get_future();
        return fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready && fut.get();
    }
};

TEST(CommunicationIntegrationTest, EndToEndMqttOutboxReadReceiptDeduplicationAndAcl) {
    const std::string db_url = RequireEnv("INTEGRATION_DATABASE_URL");
    const std::string migrations_dir = RequireEnv("INTEGRATION_MIGRATIONS_DIR");
    const std::string mqtt_host = RequireEnv("INTEGRATION_MQTT_HOST");
    const std::string mqtt_mtls_port_str = RequireEnv("INTEGRATION_MQTT_MTLS_PORT");
    const std::string mqtt_client_port_str = RequireEnv("INTEGRATION_MQTT_CLIENT_PORT");
    const std::string pki_dir = RequireEnv("INTEGRATION_PKI_DIR");
    const std::string redis_url = RequireEnv("INTEGRATION_REDIS_URL");
    const std::string prefix = RequireEnv("INTEGRATION_MQTT_TOPIC_PREFIX");
    const std::string buyer_id = RequireEnv("INTEGRATION_BUYER_ID");
    const std::string buyer_jwt = RequireEnv("INTEGRATION_BUYER_JWT");
    const std::string merchant_id = RequireEnv("INTEGRATION_MERCHANT_ID");
    const std::string merchant_jwt = RequireEnv("INTEGRATION_MERCHANT_JWT");
    const std::string stranger_id = RequireEnv("INTEGRATION_STRANGER_ID");
    const std::string stranger_jwt = RequireEnv("INTEGRATION_STRANGER_JWT");
    const std::string refresh_jwt = RequireEnv("INTEGRATION_REFRESH_JWT");
    const std::string jwks_url = RequireEnv("INTEGRATION_JWKS_URL");
    ASSERT_FALSE(::testing::Test::HasFailure());

    const auto mtls_port = static_cast<std::uint16_t>(std::stoi(mqtt_mtls_port_str));
    const auto client_port = static_cast<std::uint16_t>(std::stoi(mqtt_client_port_str));

    auto pool = adapters::persistence::DatabasePool::FromUrl(db_url);
    ASSERT_TRUE(pool.has_value()) << pool.error();

    adapters::persistence::SqlMigrator migrator(*pool);
    const auto applied = migrator.ApplyAll(migrations_dir);
    ASSERT_TRUE(applied.has_value()) << applied.error();
    ASSERT_TRUE((*pool)->CheckReady());
    (*pool)->Connection().unprepared(
        "TRUNCATE TABLE calls, conversation_read_states, messages, conversations CASCADE"
    );

    auto redis_ep = adapters::cache::ParseRedisUrl(redis_url);
    ASSERT_TRUE(redis_ep.has_value()) << redis_ep.error();

    auto metrics = std::make_shared<adapters::observability::Metrics>();
    auto clock = std::make_shared<adapters::system::SystemClock>();
    auto ids = std::make_shared<adapters::system::UuidIdentifierSource>();

    // Verify live HTTP JWKS verifier accepts access JWT and rejects refresh JWT.
    adapters::auth::JwksPrincipalAuthenticator jwks_auth(
        adapters::auth::JwksPrincipalAuthenticator::Config{
            .jwks_url = jwks_url,
            .issuer = "https://identity.ci.invalid",
            .audience = "kinetix",
        },
        clock,
        metrics
    );
    ASSERT_TRUE(jwks_auth.WarmUp());
    const auto authed = jwks_auth.Authenticate(buyer_jwt);
    ASSERT_TRUE(authed.has_value());
    EXPECT_EQ(authed->Value(), buyer_id);
    const auto rejected_refresh = jwks_auth.Authenticate(refresh_jwt);
    ASSERT_FALSE(rejected_refresh.has_value());
    EXPECT_EQ(rejected_refresh.error(), domain::CommunicationError::kNotAuthenticated);

    auto conversations = std::make_shared<adapters::persistence::PostgresConversationRepository>(*pool);
    auto messages = std::make_shared<adapters::persistence::PostgresMessageRepository>(*pool);
    auto read_states = std::make_shared<adapters::persistence::PostgresReadStateRepository>(*pool);
    auto redis = std::make_shared<adapters::cache::RedisPresenceAndUnreadStore>(
        adapters::cache::RedisPresenceAndUnreadStore::Config{
            .endpoint = *redis_ep,
            .ca_cert_path = pki_dir + "/ca.pem",
        },
        metrics
    );
    ASSERT_TRUE(redis->Ping());

    auto broadcaster = std::make_shared<adapters::mqtt::MqttMessageBroadcaster>(
        adapters::mqtt::MqttMessageBroadcaster::Settings{
            .host = mqtt_host,
            .port = mtls_port,
            .client_id = "it-comm",
            .topic_prefix = prefix,
            .pki_directory = pki_dir,
            .acknowledgement_timeout = std::chrono::seconds(3),
        },
        metrics
    );
    ASSERT_TRUE(broadcaster->Start());

    auto send = std::make_shared<app::SendMessage>(
        conversations,
        messages,
        broadcaster,
        redis,
        ids,
        clock
    );
    auto mark_read = std::make_shared<app::MarkConversationRead>(
        conversations,
        messages,
        read_states,
        broadcaster,
        redis,
        clock
    );
    auto workers = std::make_shared<adapters::http::RequestWorkers>(4);
    auto dispatcher = std::make_shared<adapters::mqtt::MqttCommandDispatcher>(
        prefix,
        "communication",
        send,
        mark_read,
        redis,
        metrics
    );
    auto consumer = std::make_shared<adapters::mqtt::MqttOutboxConsumer>(
        adapters::mqtt::MqttOutboxConsumer::Settings{
            .host = mqtt_host,
            .port = mtls_port,
            .client_id = "it-comm",
            .topic_prefix = prefix,
            .pki_directory = pki_dir,
        },
        dispatcher,
        workers,
        metrics
    );
    ASSERT_TRUE(consumer->Start());

    for (int i = 0; i < 50 && (!broadcaster->IsConnected() || !consumer->IsConnected()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ASSERT_TRUE(broadcaster->IsConnected());
    ASSERT_TRUE(consumer->IsConnected());

    // EMQX must refuse refresh tokens and mismatched sub != username claims.
    {
        MqttJwtClient refresh_client(
            mqtt_host,
            client_port,
            pki_dir + "/ca.pem",
            "it-refresh-1",
            buyer_id,
            refresh_jwt
        );
        EXPECT_FALSE(refresh_client.Connect());

        MqttJwtClient spoofed_client(
            mqtt_host,
            client_port,
            pki_dir + "/ca.pem",
            "it-spoof-1",
            merchant_id,
            buyer_jwt
        );
        EXPECT_FALSE(spoofed_client.Connect());
    }

    const auto conv = domain::Conversation::Between(
        ids->NewConversationId(),
        *domain::PrincipalId::From(buyer_id),
        *domain::PrincipalId::From(merchant_id),
        std::nullopt,
        clock->Now()
    );
    ASSERT_TRUE(conv.has_value());
    ASSERT_TRUE(conversations->Save(*conv).has_value());
    ASSERT_TRUE(redis->SetUnread(*domain::PrincipalId::From(merchant_id), conv->Id(), 0).has_value());

    MqttJwtClient buyer(mqtt_host, client_port, pki_dir + "/ca.pem", "it-buyer-1", buyer_id, buyer_jwt);
    MqttJwtClient merchant(
        mqtt_host,
        client_port,
        pki_dir + "/ca.pem",
        "it-merchant-1",
        merchant_id,
        merchant_jwt
    );
    MqttJwtClient stranger(
        mqtt_host,
        client_port,
        pki_dir + "/ca.pem",
        "it-stranger-1",
        stranger_id,
        stranger_jwt
    );
    ASSERT_TRUE(buyer.Connect());
    ASSERT_TRUE(merchant.Connect());
    ASSERT_TRUE(stranger.Connect());

    // Verify ACL refuses buyer subscribing to merchant's messages topic (either SUBACK not_authorized or disconnect).
    {
        MqttJwtClient acl_probe(
            mqtt_host,
            client_port,
            pki_dir + "/ca.pem",
            "it-acl-probe-1",
            buyer_id,
            buyer_jwt
        );
        ASSERT_TRUE(acl_probe.Connect());

        std::promise<bool> acl_refused;
        std::atomic<bool> acl_done{false};
        auto mark_denied = [&] {
            if (!acl_done.exchange(true)) {
                acl_refused.set_value(true);
            }
        };
        boost::asio::post(acl_probe.io, [&] {
            acl_probe.client->set_v5_suback_handler(
                [&](auto, std::vector<::MQTT_NS::v5::suback_reason_code> reasons, auto) {
                    if (!acl_done.exchange(true)) {
                        const bool denied =
                            reasons.empty() ||
                            reasons.front() == ::MQTT_NS::v5::suback_reason_code::not_authorized;
                        acl_refused.set_value(denied);
                    }
                    return true;
                }
            );
            acl_probe.client->set_v5_disconnect_handler(
                [&](::MQTT_NS::v5::disconnect_reason_code, ::MQTT_NS::v5::properties) {
                    mark_denied();
                }
            );
            acl_probe.client->set_close_handler([&] { mark_denied(); });
            acl_probe.client->set_error_handler([&](const ::MQTT_NS::error_code&) { mark_denied(); });
            acl_probe.client->subscribe(
                prefix + "/principals/" + merchant_id + "/messages",
                ::MQTT_NS::qos::at_least_once
            );
        });
        auto acl_fut = acl_refused.get_future();
        ASSERT_EQ(acl_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        EXPECT_TRUE(acl_fut.get());
    }

    // Subscribe to own replies/messages/receipts.
    std::promise<::communication::v1::CommandReply> send_reply_promise;
    std::promise<::communication::v1::CommandReply> dup_reply_promise;
    std::atomic<int> send_replies_seen{0};
    std::promise<::communication::v1::ChatMessage> merchant_msg_promise;
    std::atomic<bool> merchant_msg_seen{false};
    std::promise<::communication::v1::CommandReply> merchant_read_reply_promise;
    std::promise<::communication::v1::ReadReceiptEvent> buyer_receipt_promise;
    std::promise<::communication::v1::CommandReply> stranger_read_reply_promise;

    buyer.client->set_v5_publish_handler(
        [&](auto, auto, ::MQTT_NS::buffer topic, ::MQTT_NS::buffer body, auto) {
            const std::string t(topic.data(), topic.size());
            if (t.ends_with("/replies")) {
                ::communication::v1::CommandReply r;
                if (r.ParseFromArray(body.data(), static_cast<int>(body.size())) &&
                    r.has_send_message()) {
                    const int count = send_replies_seen.fetch_add(1);
                    if (count == 0) {
                        send_reply_promise.set_value(std::move(r));
                    } else if (count == 1) {
                        dup_reply_promise.set_value(std::move(r));
                    }
                }
            } else if (t.ends_with("/receipts")) {
                ::communication::v1::ReadReceiptEvent ev;
                if (ev.ParseFromArray(body.data(), static_cast<int>(body.size()))) {
                    buyer_receipt_promise.set_value(std::move(ev));
                }
            }
            return true;
        }
    );

    merchant.client->set_v5_publish_handler(
        [&](auto, auto, ::MQTT_NS::buffer topic, ::MQTT_NS::buffer body, auto) {
            const std::string t(topic.data(), topic.size());
            if (t.ends_with("/messages")) {
                ::communication::v1::ChatMessage m;
                if (m.ParseFromArray(body.data(), static_cast<int>(body.size())) &&
                    !merchant_msg_seen.exchange(true)) {
                    merchant_msg_promise.set_value(std::move(m));
                }
            } else if (t.ends_with("/replies")) {
                ::communication::v1::CommandReply r;
                if (r.ParseFromArray(body.data(), static_cast<int>(body.size())) &&
                    r.has_mark_read()) {
                    merchant_read_reply_promise.set_value(std::move(r));
                }
            }
            return true;
        }
    );

    stranger.client->set_v5_publish_handler(
        [&](auto, auto, ::MQTT_NS::buffer topic, ::MQTT_NS::buffer body, auto) {
            const std::string t(topic.data(), topic.size());
            if (t.ends_with("/replies")) {
                ::communication::v1::CommandReply r;
                if (r.ParseFromArray(body.data(), static_cast<int>(body.size())) &&
                    r.has_mark_read()) {
                    stranger_read_reply_promise.set_value(std::move(r));
                }
            }
            return true;
        }
    );

    buyer.client->subscribe(prefix + "/principals/" + buyer_id + "/replies", ::MQTT_NS::qos::at_least_once);
    buyer.client->subscribe(prefix + "/principals/" + buyer_id + "/receipts", ::MQTT_NS::qos::at_least_once);
    merchant.client->subscribe(prefix + "/principals/" + merchant_id + "/messages", ::MQTT_NS::qos::at_least_once);
    merchant.client->subscribe(prefix + "/principals/" + merchant_id + "/replies", ::MQTT_NS::qos::at_least_once);
    stranger.client->subscribe(prefix + "/principals/" + stranger_id + "/replies", ::MQTT_NS::qos::at_least_once);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));

    // Send binary SendMessageCommand over MQTT using a unique per-run client_msg_id.
    const std::string run_client_msg_id = "it-cmsg-" + ids->NewMessageId().Value();
    ::communication::v1::SendMessageCommand send_cmd;
    send_cmd.set_client_msg_id(run_client_msg_id);
    send_cmd.set_conversation_id(conv->Id().Value());
    send_cmd.set_body("Real EMQX integration test");

    ::MQTT_NS::v5::properties props;
    props.push_back(
        ::MQTT_NS::v5::property::correlation_data(::MQTT_NS::allocate_buffer(run_client_msg_id))
    );
    buyer.client->publish(
        prefix + "/principals/" + buyer_id + "/outbox",
        adapters::wire::SerializeBinary(send_cmd),
        ::MQTT_NS::qos::at_least_once,
        std::move(props)
    );

    auto reply_fut = send_reply_promise.get_future();
    ASSERT_EQ(reply_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    const auto reply = reply_fut.get();
    EXPECT_EQ(reply.send_message().status(), ::communication::v1::COMMAND_STATUS_ACCEPTED);
    EXPECT_FALSE(reply.send_message().duplicate());
    const std::string sent_msg_id = reply.send_message().message().id();

    auto msg_fut = merchant_msg_promise.get_future();
    ASSERT_EQ(msg_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_EQ(msg_fut.get().id(), sent_msg_id);

    // Duplicate SendMessageCommand with identical client_msg_id must deduplicate without double unread.
    ::MQTT_NS::v5::properties dup_props;
    dup_props.push_back(
        ::MQTT_NS::v5::property::correlation_data(::MQTT_NS::allocate_buffer(run_client_msg_id))
    );
    buyer.client->publish(
        prefix + "/principals/" + buyer_id + "/outbox",
        adapters::wire::SerializeBinary(send_cmd),
        ::MQTT_NS::qos::at_least_once,
        std::move(dup_props)
    );
    auto dup_fut = dup_reply_promise.get_future();
    ASSERT_EQ(dup_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    const auto dup_reply = dup_fut.get();
    EXPECT_EQ(dup_reply.send_message().status(), ::communication::v1::COMMAND_STATUS_ACCEPTED);
    EXPECT_TRUE(dup_reply.send_message().duplicate());
    EXPECT_EQ(dup_reply.send_message().message().id(), sent_msg_id);

    const auto unread_before_read =
        redis->GetUnread(*domain::PrincipalId::From(merchant_id), conv->Id());
    ASSERT_TRUE(unread_before_read.has_value());
    ASSERT_TRUE(unread_before_read->has_value());
    EXPECT_EQ(**unread_before_read, 1);

    // Non-participant mark-read must be rejected with privacy-preserving conversation_not_found.
    ::communication::v1::MarkReadCommand stranger_cmd;
    stranger_cmd.set_client_req_id("it-stranger-read-1");
    stranger_cmd.set_conversation_id(conv->Id().Value());
    stranger_cmd.set_last_read_message_id(sent_msg_id);
    ::MQTT_NS::v5::properties stranger_props;
    stranger_props.push_back(
        ::MQTT_NS::v5::property::correlation_data(::MQTT_NS::allocate_buffer("it-stranger-read-1"))
    );
    stranger.client->publish(
        prefix + "/principals/" + stranger_id + "/read",
        adapters::wire::SerializeBinary(stranger_cmd),
        ::MQTT_NS::qos::at_least_once,
        std::move(stranger_props)
    );
    auto stranger_fut = stranger_read_reply_promise.get_future();
    ASSERT_EQ(stranger_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    const auto stranger_reply = stranger_fut.get();
    EXPECT_EQ(stranger_reply.mark_read().status(), ::communication::v1::COMMAND_STATUS_REFUSED);
    EXPECT_EQ(stranger_reply.mark_read().error(), "conversation_not_found");

    // Merchant marks message read over MQTT principals/{me}/read -> merchant receives reply & buyer receives receipt.
    ::communication::v1::MarkReadCommand read_cmd;
    read_cmd.set_client_req_id("it-read-1");
    read_cmd.set_conversation_id(conv->Id().Value());
    read_cmd.set_last_read_message_id(sent_msg_id);

    ::MQTT_NS::v5::properties read_props;
    read_props.push_back(
        ::MQTT_NS::v5::property::correlation_data(::MQTT_NS::allocate_buffer("it-read-1"))
    );
    merchant.client->publish(
        prefix + "/principals/" + merchant_id + "/read",
        adapters::wire::SerializeBinary(read_cmd),
        ::MQTT_NS::qos::at_least_once,
        std::move(read_props)
    );

    auto read_reply_fut = merchant_read_reply_promise.get_future();
    ASSERT_EQ(read_reply_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    const auto read_reply = read_reply_fut.get();
    EXPECT_EQ(read_reply.mark_read().status(), ::communication::v1::COMMAND_STATUS_ACCEPTED);
    EXPECT_EQ(read_reply.mark_read().unread_count(), 0);

    auto receipt_fut = buyer_receipt_promise.get_future();
    ASSERT_EQ(receipt_fut.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_EQ(receipt_fut.get().read_state().last_read_message_id(), sent_msg_id);

    const auto unread_after_read =
        redis->GetUnread(*domain::PrincipalId::From(merchant_id), conv->Id());
    ASSERT_TRUE(unread_after_read.has_value());
    ASSERT_TRUE(unread_after_read->has_value());
    EXPECT_EQ(**unread_after_read, 0);

    consumer->Stop();
    broadcaster->Stop();
}

}  // namespace
}  // namespace communication::integration

int main(int argc, char** argv) {
    QCoreApplication qt(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
