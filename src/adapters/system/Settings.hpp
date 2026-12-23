#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "domain/IceServerConfig.hpp"

namespace communication::adapters::system {

struct MigrationSettings {
    std::string database_url;
    std::string migrations_directory;

    [[nodiscard]] static std::expected<MigrationSettings, std::string> FromEnvironment();
};

struct Settings {
    std::string database_url;
    std::string identity_endpoint;
    std::chrono::milliseconds identity_deadline{1500};
    std::string order_endpoint;
    std::string matching_endpoint;
    std::string notification_endpoint;
    std::chrono::milliseconds call_grpc_deadline{1500};
    std::string ice_provider;
    domain::IceTransportPolicy ice_transport_policy{domain::IceTransportPolicy::kRelay};
    std::vector<std::string> turn_urls;
    std::string turn_secret;
    std::string cloudflare_turn_key_id;
    std::string cloudflare_turn_api_token;
    std::string cloudflare_turn_api_base{"https://rtc.live.cloudflare.com"};
    std::chrono::milliseconds cloudflare_turn_timeout{3000};
    std::chrono::seconds turn_ttl{900};
    std::chrono::seconds courier_grace_window{1800};
    std::chrono::seconds call_sweep_interval{5};
    std::string identity_jwks_url;
    std::string jwt_issuer;
    std::string jwt_audience;
    std::chrono::seconds jwks_refresh_interval{300};
    std::string mqtt_host;
    std::uint16_t mqtt_port{0};
    std::string mqtt_client_id;
    std::string mqtt_topic_prefix;
    std::chrono::milliseconds mqtt_acknowledgement_timeout{2000};
    std::string redis_url;
    std::chrono::milliseconds redis_timeout{1000};
    std::chrono::seconds presence_ttl{300};
    std::chrono::seconds unread_ttl{2592000};
    std::uint16_t http_port{8087};
    std::size_t worker_threads{16};
    std::string pki_directory;

    [[nodiscard]] static std::expected<Settings, std::string> FromEnvironment();
};

}  // namespace communication::adapters::system
