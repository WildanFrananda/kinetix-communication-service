#include "adapters/ice/CoturnHmacIceProvider.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <utility>

#include <openssl/evp.h>
#include <openssl/hmac.h>

namespace communication::adapters::ice {
namespace {

using domain::CommunicationError;

[[nodiscard]] std::string Base64Encode(const unsigned char* data, std::size_t length) {
    if (length == 0) {
        return {};
    }
    const std::size_t encoded_len = 4 * ((length + 2) / 3);
    std::string out(encoded_len, '\0');
    const int written = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(out.data()),
        data,
        static_cast<int>(length)
    );
    if (written < 0) {
        return {};
    }
    out.resize(static_cast<std::size_t>(written));
    return out;
}

}  // namespace

CoturnHmacIceProvider::CoturnHmacIceProvider(
    Config config,
    std::shared_ptr<ports::IClock> clock
) : config_(std::move(config)), clock_(std::move(clock)) {}

std::expected<domain::IceServerConfig, CommunicationError> CoturnHmacIceProvider::Mint(
    const domain::PrincipalId& principal
) {
    if (config_.turn_urls.empty() || config_.shared_secret.empty() || config_.ttl.count() <= 0) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    const auto now = clock_->Now();
    const auto expires_at = now + config_.ttl;
    const auto exp_epoch =
        std::chrono::duration_cast<std::chrono::seconds>(expires_at.time_since_epoch()).count();
    const std::string username = std::to_string(exp_epoch) + ":" + principal.Value();

    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_len = 0;
    const unsigned char* mac = HMAC(
        EVP_sha1(),
        config_.shared_secret.data(),
        static_cast<int>(config_.shared_secret.size()),
        reinterpret_cast<const unsigned char*>(username.data()),
        username.size(),
        digest.data(),
        &digest_len
    );
    if (mac == nullptr || digest_len == 0) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    std::string credential = Base64Encode(digest.data(), digest_len);
    if (credential.empty()) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    domain::IceServer server{
        .urls = config_.turn_urls,
        .username = username,
        .credential = std::move(credential),
    };

    return domain::IceServerConfig{
        .servers = {std::move(server)},
        .policy = config_.policy,
        .expires_at = expires_at,
        .ttl_seconds = static_cast<std::int32_t>(config_.ttl.count()),
    };
}

}  // namespace communication::adapters::ice
