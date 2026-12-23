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

[[nodiscard]] std::vector<std::string> SplitCsv(std::string_view raw) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto comma = raw.find(',', start);
        const auto piece = comma == std::string_view::npos
                               ? raw.substr(start)
                               : raw.substr(start, comma - start);
        std::size_t left = 0;
        while (left < piece.size() && (piece[left] == ' ' || piece[left] == '\t')) {
            ++left;
        }
        std::size_t right = piece.size();
        while (right > left && (piece[right - 1] == ' ' || piece[right - 1] == '\t')) {
            --right;
        }
        if (right > left) {
            out.emplace_back(piece.substr(left, right - left));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return out;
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
    RequireString("COMMUNICATION_ORDER_ENDPOINT", settings.order_endpoint, errors);
    RequireString("COMMUNICATION_MATCHING_ENDPOINT", settings.matching_endpoint, errors);
    RequireString("COMMUNICATION_NOTIFICATION_ENDPOINT", settings.notification_endpoint, errors);
    RequireString("COMMUNICATION_ICE_PROVIDER", settings.ice_provider, errors);
    RequireString("IDENTITY_JWKS_URL", settings.identity_jwks_url, errors);
    RequireString("JWT_ISSUER", settings.jwt_issuer, errors);
    RequireString("JWT_AUDIENCE", settings.jwt_audience, errors);
    RequireString("COMMUNICATION_MQTT_HOST", settings.mqtt_host, errors);
    RequireString("COMMUNICATION_MQTT_CLIENT_ID", settings.mqtt_client_id, errors);
    RequireString("COMMUNICATION_MQTT_TOPIC_PREFIX", settings.mqtt_topic_prefix, errors);
    RequireString("COMMUNICATION_REDIS_URL", settings.redis_url, errors);
    RequireString("KINETIX_PKI_DIR", settings.pki_directory, errors);

    if (settings.ice_provider == "coturn") {
        std::string urls_raw;
        RequireString("COMMUNICATION_TURN_URLS", urls_raw, errors);
        settings.turn_urls = SplitCsv(urls_raw);
        if (!urls_raw.empty() && settings.turn_urls.empty()) {
            errors.emplace_back("COMMUNICATION_TURN_URLS must contain at least one TURN URL");
        }
        RequireString("COMMUNICATION_TURN_SECRET", settings.turn_secret, errors);
    } else if (settings.ice_provider == "cloudflare") {
        RequireString(
            "COMMUNICATION_CLOUDFLARE_TURN_KEY_ID",
            settings.cloudflare_turn_key_id,
            errors
        );
        RequireString(
            "COMMUNICATION_CLOUDFLARE_TURN_API_TOKEN",
            settings.cloudflare_turn_api_token,
            errors
        );
        if (const auto base = Read("COMMUNICATION_CLOUDFLARE_TURN_API_BASE"); !base.empty()) {
            settings.cloudflare_turn_api_base = base;
        }
    } else if (!settings.ice_provider.empty()) {
        errors.emplace_back("COMMUNICATION_ICE_PROVIDER must be 'coturn' or 'cloudflare'");
    }

    if (const auto policy_raw = Read("COMMUNICATION_ICE_TRANSPORT_POLICY"); !policy_raw.empty()) {
        if (policy_raw == "relay") {
            settings.ice_transport_policy = domain::IceTransportPolicy::kRelay;
        } else if (policy_raw == "all") {
            settings.ice_transport_policy = domain::IceTransportPolicy::kAll;
        } else {
            errors.emplace_back("COMMUNICATION_ICE_TRANSPORT_POLICY must be 'relay' or 'all'");
        }
    }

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

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_CALL_GRPC_DEADLINE_MS", 1500, 100, 30000)) {
        settings.call_grpc_deadline = std::chrono::milliseconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed =
            ReadOptionalInt("COMMUNICATION_CLOUDFLARE_TURN_TIMEOUT_MS", 3000, 200, 15000)) {
        settings.cloudflare_turn_timeout = std::chrono::milliseconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_TURN_TTL_SECONDS", 900, 60, 3600)) {
        settings.turn_ttl = std::chrono::seconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_COURIER_GRACE_SECONDS", 1800, 0, 86400)) {
        settings.courier_grace_window = std::chrono::seconds(*parsed);
    } else {
        errors.push_back(parsed.error());
    }

    if (const auto parsed = ReadOptionalInt("COMMUNICATION_CALL_SWEEP_INTERVAL_SECONDS", 5, 1, 60)) {
        settings.call_sweep_interval = std::chrono::seconds(*parsed);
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
