#include <QCoreApplication>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

#include <drogon/drogon.h>
#include <grpcpp/create_channel.h>
#include <grpcpp/security/credentials.h>

#include "adapters/auth/JwksPrincipalAuthenticator.hpp"
#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"
#include "adapters/grpc/GrpcPrincipalDirectory.hpp"
#include "adapters/http/CommunicationController.hpp"
#include "adapters/http/HealthController.hpp"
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
#include "adapters/system/Settings.hpp"
#include "adapters/system/SystemClock.hpp"
#include "adapters/system/UuidIdentifierSource.hpp"
#include "app/ListConversations.hpp"
#include "app/ListMessages.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/OpenConversation.hpp"
#include "app/SendMessage.hpp"

namespace {

[[nodiscard]] std::string ReadFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    return contents.str();
}

[[nodiscard]] std::shared_ptr<grpc::Channel> IdentityChannel(
    const communication::adapters::system::Settings& settings
) {
    grpc::SslCredentialsOptions tls;
    tls.pem_root_certs = ReadFile(settings.pki_directory + "/ca.pem");
    tls.pem_cert_chain = ReadFile(settings.pki_directory + "/tls.crt");
    tls.pem_private_key = ReadFile(settings.pki_directory + "/tls.key");

    if (tls.pem_root_certs.empty() || tls.pem_cert_chain.empty() || tls.pem_private_key.empty()) {
        LOG_FATAL << "the PKI directory " << settings.pki_directory
                  << " does not hold ca.pem, tls.crt and tls.key";
        return nullptr;
    }

    return grpc::CreateChannel(settings.identity_endpoint, grpc::SslCredentials(tls));
}

[[nodiscard]] int RunMigrations() {
    const auto settings = communication::adapters::system::MigrationSettings::FromEnvironment();
    if (!settings) {
        LOG_FATAL << settings.error();
        return EXIT_FAILURE;
    }

    const auto pool = communication::adapters::persistence::DatabasePool::FromUrl(
        settings->database_url
    );
    if (!pool) {
        LOG_FATAL << pool.error();
        return EXIT_FAILURE;
    }

    communication::adapters::persistence::SqlMigrator migrator(*pool);
    const auto applied = migrator.ApplyAll(settings->migrations_directory);
    if (!applied) {
        LOG_FATAL << applied.error();
        return EXIT_FAILURE;
    }

    LOG_INFO << "applied " << *applied << " database migration(s)";
    return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char* argv[]) {
    const QCoreApplication qt(argc, argv);

    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--migrate") {
            return RunMigrations();
        }
    }

    const auto settings = communication::adapters::system::Settings::FromEnvironment();
    if (!settings) {
        LOG_FATAL << settings.error();
        return EXIT_FAILURE;
    }

    const auto pool = communication::adapters::persistence::DatabasePool::FromUrl(
        settings->database_url
    );
    if (!pool) {
        LOG_FATAL << pool.error();
        return EXIT_FAILURE;
    }

    const auto redis_endpoint =
        communication::adapters::cache::ParseRedisUrl(settings->redis_url);
    if (!redis_endpoint) {
        LOG_FATAL << redis_endpoint.error();
        return EXIT_FAILURE;
    }

    const auto identity = IdentityChannel(*settings);
    if (!identity) {
        return EXIT_FAILURE;
    }

    auto metrics = std::make_shared<communication::adapters::observability::Metrics>();
    auto clock = std::make_shared<communication::adapters::system::SystemClock>();
    auto identifiers = std::make_shared<communication::adapters::system::UuidIdentifierSource>();

    auto conversations =
        std::make_shared<communication::adapters::persistence::PostgresConversationRepository>(
            *pool
        );
    auto messages =
        std::make_shared<communication::adapters::persistence::PostgresMessageRepository>(*pool);
    auto read_states =
        std::make_shared<communication::adapters::persistence::PostgresReadStateRepository>(*pool);

    auto presence_unread =
        std::make_shared<communication::adapters::cache::RedisPresenceAndUnreadStore>(
            communication::adapters::cache::RedisPresenceAndUnreadStore::Config{
                .endpoint = *redis_endpoint,
                .ca_cert_path = settings->pki_directory + "/ca.pem",
                .timeout = settings->redis_timeout,
                .presence_ttl = settings->presence_ttl,
                .unread_ttl = settings->unread_ttl,
            },
            metrics
        );

    presence_unread->StartPresenceRefresher();

    auto directory = std::make_shared<communication::adapters::grpc::GrpcPrincipalDirectory>(
        identity,
        settings->identity_deadline
    );

    auto authenticator =
        std::make_shared<communication::adapters::auth::JwksPrincipalAuthenticator>(
            communication::adapters::auth::JwksPrincipalAuthenticator::Config{
                .jwks_url = settings->identity_jwks_url,
                .issuer = settings->jwt_issuer,
                .audience = settings->jwt_audience,
                .refresh_interval = settings->jwks_refresh_interval,
            },
            clock,
            metrics
        );
    static_cast<void>(authenticator->WarmUp());
    authenticator->StartBackgroundRefresh();

    auto broadcaster = std::make_shared<communication::adapters::mqtt::MqttMessageBroadcaster>(
        communication::adapters::mqtt::MqttMessageBroadcaster::Settings{
            .host = settings->mqtt_host,
            .port = settings->mqtt_port,
            .client_id = settings->mqtt_client_id,
            .topic_prefix = settings->mqtt_topic_prefix,
            .pki_directory = settings->pki_directory,
            .acknowledgement_timeout = settings->mqtt_acknowledgement_timeout,
        },
        metrics
    );

    if (!broadcaster->Start()) {
        return EXIT_FAILURE;
    }

    auto open = std::make_shared<communication::app::OpenConversation>(
        conversations,
        directory,
        read_states,
        presence_unread,
        identifiers,
        clock
    );
    auto send = std::make_shared<communication::app::SendMessage>(
        conversations,
        messages,
        broadcaster,
        presence_unread,
        identifiers,
        clock
    );
    auto mark_read = std::make_shared<communication::app::MarkConversationRead>(
        conversations,
        messages,
        read_states,
        broadcaster,
        presence_unread,
        clock
    );
    auto list_messages =
        std::make_shared<communication::app::ListMessages>(conversations, messages);
    auto list_conversations = std::make_shared<communication::app::ListConversations>(
        conversations,
        read_states,
        presence_unread
    );

    auto http_workers = std::make_shared<communication::adapters::http::RequestWorkers>(
        settings->worker_threads,
        communication::adapters::http::RequestWorkers::kDefaultMaxQueued
    );
    auto mqtt_workers = std::make_shared<communication::adapters::http::RequestWorkers>(
        settings->worker_threads,
        communication::adapters::http::RequestWorkers::kDefaultMaxQueued
    );

    auto dispatcher = std::make_shared<communication::adapters::mqtt::MqttCommandDispatcher>(
        settings->mqtt_topic_prefix,
        "communication",
        send,
        mark_read,
        presence_unread,
        metrics
    );

    auto consumer = std::make_shared<communication::adapters::mqtt::MqttOutboxConsumer>(
        communication::adapters::mqtt::MqttOutboxConsumer::Settings{
            .host = settings->mqtt_host,
            .port = settings->mqtt_port,
            .client_id = settings->mqtt_client_id,
            .topic_prefix = settings->mqtt_topic_prefix,
            .pki_directory = settings->pki_directory,
        },
        dispatcher,
        mqtt_workers,
        metrics
    );

    if (!consumer->Start()) {
        broadcaster->Stop();
        return EXIT_FAILURE;
    }

    auto controller = std::make_shared<communication::adapters::http::CommunicationController>(
        authenticator,
        open,
        list_messages,
        list_conversations,
        http_workers
    );

    auto health = std::make_shared<communication::adapters::http::HealthController>(
        [db_pool = *pool, authenticator, broadcaster, consumer, presence_unread]() {
            return communication::adapters::http::ReadinessSnapshot{
                .postgres = db_pool->CheckReady(),
                .jwks = authenticator->IsReady(),
                .mqtt_broadcaster = broadcaster->IsConnected(),
                .mqtt_consumer = consumer->IsConnected(),
                .redis = presence_unread->Ping(),
            };
        },
        metrics,
        http_workers
    );

    drogon::app()
        .setLogLevel(trantor::Logger::kInfo)
        .addListener("0.0.0.0", settings->http_port)
        .setThreadNum(0)
        .registerController(controller)
        .registerController(health)
        .registerBeginningAdvice([port = settings->http_port] {
            LOG_INFO << "kinetix-communication-service listening on " << port;
        });

    drogon::app().run();

    consumer->Stop();
    broadcaster->Stop();
    return EXIT_SUCCESS;
}
