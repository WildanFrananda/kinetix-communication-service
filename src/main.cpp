#include <QCoreApplication>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#include <drogon/drogon.h>
#include <grpcpp/create_channel.h>
#include <grpcpp/security/credentials.h>

#include "adapters/auth/JwksPrincipalAuthenticator.hpp"
#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"
#include "adapters/grpc/GrpcCallWakeupNotifier.hpp"
#include "adapters/grpc/GrpcOrderCallAuthorizer.hpp"
#include "adapters/grpc/GrpcPrincipalDirectory.hpp"
#include "adapters/http/CommunicationController.hpp"
#include "adapters/http/HealthController.hpp"
#include "adapters/http/RequestWorkers.hpp"
#include "adapters/ice/CloudflareTurnIceProvider.hpp"
#include "adapters/ice/CoturnHmacIceProvider.hpp"
#include "adapters/mqtt/MqttCommandDispatcher.hpp"
#include "adapters/mqtt/MqttMessageBroadcaster.hpp"
#include "adapters/mqtt/MqttOutboxConsumer.hpp"
#include "adapters/observability/Metrics.hpp"
#include "adapters/persistence/DatabasePool.hpp"
#include "adapters/persistence/PostgresCallRepository.hpp"
#include "adapters/persistence/PostgresConversationRepository.hpp"
#include "adapters/persistence/PostgresMessageRepository.hpp"
#include "adapters/persistence/PostgresReadStateRepository.hpp"
#include "adapters/persistence/SqlMigrator.hpp"
#include "adapters/system/Settings.hpp"
#include "adapters/system/SystemClock.hpp"
#include "adapters/system/UuidIdentifierSource.hpp"
#include "app/GetCall.hpp"
#include "app/ListCalls.hpp"
#include "app/ListConversations.hpp"
#include "app/ListMessages.hpp"
#include "app/ManageCall.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/MintIceServers.hpp"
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

[[nodiscard]] std::shared_ptr<grpc::ChannelCredentials> MutualTlsCredentials(
    const std::string& pki_directory
) {
    grpc::SslCredentialsOptions tls;
    tls.pem_root_certs = ReadFile(pki_directory + "/ca.pem");
    tls.pem_cert_chain = ReadFile(pki_directory + "/tls.crt");
    tls.pem_private_key = ReadFile(pki_directory + "/tls.key");

    if (tls.pem_root_certs.empty() || tls.pem_cert_chain.empty() || tls.pem_private_key.empty()) {
        LOG_FATAL << "the PKI directory " << pki_directory
                  << " does not hold ca.pem, tls.crt and tls.key";
        return nullptr;
    }

    return grpc::SslCredentials(tls);
}

[[nodiscard]] std::shared_ptr<communication::ports::IIceServerProvider> BuildIceProvider(
    const communication::adapters::system::Settings& settings,
    std::shared_ptr<communication::ports::IClock> clock
) {
    if (settings.ice_provider == "cloudflare") {
        return std::make_shared<communication::adapters::ice::CloudflareTurnIceProvider>(
            communication::adapters::ice::CloudflareTurnIceProvider::Config{
                .api_base_url = settings.cloudflare_turn_api_base,
                .turn_key_id = settings.cloudflare_turn_key_id,
                .api_token = settings.cloudflare_turn_api_token,
                .policy = settings.ice_transport_policy,
                .ttl = settings.turn_ttl,
                .timeout = settings.cloudflare_turn_timeout,
            },
            std::move(clock)
        );
    }

    return std::make_shared<communication::adapters::ice::CoturnHmacIceProvider>(
        communication::adapters::ice::CoturnHmacIceProvider::Config{
            .turn_urls = settings.turn_urls,
            .shared_secret = settings.turn_secret,
            .policy = settings.ice_transport_policy,
            .ttl = settings.turn_ttl,
        },
        std::move(clock)
    );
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

    const auto grpc_creds = MutualTlsCredentials(settings->pki_directory);
    if (!grpc_creds) {
        return EXIT_FAILURE;
    }
    const auto identity = grpc::CreateChannel(settings->identity_endpoint, grpc_creds);
    const auto order_channel = grpc::CreateChannel(settings->order_endpoint, grpc_creds);
    const auto matching_channel = grpc::CreateChannel(settings->matching_endpoint, grpc_creds);
    const auto notification_channel =
        grpc::CreateChannel(settings->notification_endpoint, grpc_creds);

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
    auto calls =
        std::make_shared<communication::adapters::persistence::PostgresCallRepository>(*pool);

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
    auto call_authorizer = std::make_shared<communication::adapters::grpc::GrpcOrderCallAuthorizer>(
        order_channel,
        matching_channel,
        clock,
        settings->call_grpc_deadline,
        settings->courier_grace_window
    );
    auto call_wakeup = std::make_shared<communication::adapters::grpc::GrpcCallWakeupNotifier>(
        notification_channel,
        settings->call_grpc_deadline
    );
    auto ice_provider = BuildIceProvider(*settings, clock);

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
    auto manage_call = std::make_shared<communication::app::ManageCall>(
        conversations,
        calls,
        presence_unread,
        call_authorizer,
        ice_provider,
        broadcaster,
        call_wakeup,
        identifiers,
        clock
    );
    auto mint_ice_servers = std::make_shared<communication::app::MintIceServers>(
        conversations,
        calls,
        call_authorizer,
        ice_provider
    );
    auto get_call = std::make_shared<communication::app::GetCall>(calls, presence_unread);
    auto list_calls = std::make_shared<communication::app::ListCalls>(conversations, calls);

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
        metrics,
        manage_call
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
        mint_ice_servers,
        get_call,
        list_calls,
        http_workers
    );

    std::atomic<bool> sweeper_stop{false};
    std::mutex sweeper_mutex;
    std::condition_variable sweeper_cv;
    std::thread call_sweeper([&] {
        std::unique_lock lock(sweeper_mutex);
        while (!sweeper_stop.load(std::memory_order_acquire)) {
            if (sweeper_cv.wait_for(lock, settings->call_sweep_interval, [&] {
                    return sweeper_stop.load(std::memory_order_acquire);
                })) {
                break;
            }
            lock.unlock();
            const std::size_t swept = manage_call->SweepExpiredCalls();
            if (swept > 0) {
                metrics->AddCallsSwept(static_cast<std::uint64_t>(swept));
            }
            lock.lock();
        }
    });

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

    sweeper_stop.store(true, std::memory_order_release);
    sweeper_cv.notify_all();
    if (call_sweeper.joinable()) {
        call_sweeper.join();
    }
    consumer->Stop();
    broadcaster->Stop();
    return EXIT_SUCCESS;
}
