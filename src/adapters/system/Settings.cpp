#include "adapters/system/Settings.hpp"

#include <charconv>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace communication::adapters::system {
namespace {

[[nodiscard]] std::string Read(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

[[nodiscard]] std::expected<long long, std::string> ParseStrictInt(
    const char* name,
    std::string_view raw,
    long long min_value,
    long long max_value
) {
    long long parsed = 0;
    const char* begin = raw.data();
    const char* end = raw.data() + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || parsed < min_value || parsed > max_value) {
        return std::unexpected(
            std::string(name) + " must be an integer between " + std::to_string(min_value) +
            " and " + std::to_string(max_value)
        );
    }
    return parsed;
}

[[nodiscard]] std::expected<long long, std::string> ReadOptionalInt(
    const char* name,
    long long fallback,
    long long min_value,
    long long max_value
) {
    const auto raw = Read(name);
    if (raw.empty()) {
        return fallback;
    }
    return ParseStrictInt(name, raw, min_value, max_value);
}

void RequireString(
    const char* name,
    std::string& target,
    std::vector<std::string>& errors
) {
    target = Read(name);
    if (target.empty()) {
        errors.emplace_back(std::string(name) + " is required");
    }
}

[[nodiscard]] std::string FormatErrors(const std::vector<std::string>& errors) {
    std::string complaint = "invalid environment configuration:";
    for (const auto& item : errors) {
        complaint += "\n  ";
        complaint += item;
    }
    return complaint;
}

}  // namespace

std::expected<MigrationSettings, std::string> MigrationSettings::FromEnvironment() {
    MigrationSettings settings;
    std::vector<std::string> errors;

    RequireString("COMMUNICATION_DATABASE_URL", settings.database_url, errors);
    RequireString("COMMUNICATION_MIGRATIONS_DIR", settings.migrations_directory, errors);

    if (!errors.empty()) {
        return std::unexpected(FormatErrors(errors));
    }
    return settings;
}

std::expected<Settings, std::string> Settings::FromEnvironment() {
    Settings settings;
    std::vector<std::string> errors;

    RequireString("COMMUNICATION_DATABASE_URL", settings.database_url, errors);
    RequireString("COMMUNICATION_IDENTITY_ENDPOINT", settings.identity_endpoint, errors);
    RequireString("IDENTITY_JWKS_URL", settings.identity_jwks_url, errors);
    RequireString("JWT_ISSUER", settings.jwt_issuer, errors);
    RequireString("JWT_AUDIENCE", settings.jwt_audience, errors);
    RequireString("COMMUNICATION_MQTT_HOST", settings.mqtt_host, errors);
    RequireString("COMMUNICATION_MQTT_CLIENT_ID", settings.mqtt_client_id, errors);
    RequireString("COMMUNICATION_MQTT_TOPIC_PREFIX", settings.mqtt_topic_prefix, errors);
    RequireString("COMMUNICATION_REDIS_URL", settings.redis_url, errors);
    RequireString("KINETIX_PKI_DIR", settings.pki_directory, errors);

    const auto mqtt_port_raw = Read("COMMUNICATION_MQTT_PORT");
    if (mqtt_port_raw.empty()) {
        errors.emplace_back("COMMUNICATION_MQTT_PORT is required");
    } else if (const auto parsed = ParseStrictInt("COMMUNICATION_MQTT_PORT", mqtt_port_raw, 1, 65535)) {
        settings.mqtt_port = static_cast<std::uint16_t>(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_IDENTITY_DEADLINE_MS", 1500, 100, 30000)) {
        settings.identity_deadline = std::chrono::milliseconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_JWKS_REFRESH_SECONDS", 300, 10, 86400)) {
        settings.jwks_refresh_interval = std::chrono::seconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_MQTT_ACK_TIMEOUT_MS", 2000, 100, 30000)) {
        settings.mqtt_acknowledgement_timeout = std::chrono::milliseconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_REDIS_TIMEOUT_MS", 1000, 50, 15000)) {
        settings.redis_timeout = std::chrono::milliseconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_PRESENCE_TTL_SECONDS", 300, 30, 86400)) {
        settings.presence_ttl = std::chrono::seconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_UNREAD_TTL_SECONDS", 2592000, 60, 31536000)) {
        settings.unread_ttl = std::chrono::seconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_HTTP_PORT", 8087, 1, 65535)) {
        settings.http_port = static_cast<std::uint16_t>(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_WORKER_THREADS", 16, 1, 256)) {
        settings.worker_threads = static_cast<std::size_t>(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (!errors.empty()) {
        return std::unexpected(FormatErrors(errors));
    }

    return settings;
}

}  // namespace communication::adapters::system
