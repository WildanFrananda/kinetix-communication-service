#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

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
