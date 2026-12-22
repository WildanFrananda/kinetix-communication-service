#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <openssl/evp.h>
#include <trantor/net/EventLoopThread.h>

#include "domain/CommunicationError.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IClock.hpp"
#include "ports/IPrincipalAuthenticator.hpp"

#include "adapters/observability/Metrics.hpp"

namespace communication::adapters::auth {

class JwksPrincipalAuthenticator final : public ports::IPrincipalAuthenticator {
  public:
    using Fetcher = std::function<std::expected<std::string, domain::CommunicationError>()>;

    struct Config {
        std::string jwks_url;
        std::string issuer;
        std::string audience;
        std::chrono::seconds refresh_interval{300};
        std::chrono::seconds min_forced_refresh_gap{5};
        std::chrono::milliseconds fetch_timeout{2000};
    };

    JwksPrincipalAuthenticator(
        Config config,
        std::shared_ptr<ports::IClock> clock,
        std::shared_ptr<observability::Metrics> metrics,
        Fetcher fetcher = {}
    );

    ~JwksPrincipalAuthenticator() override;

    [[nodiscard]] std::expected<domain::PrincipalId, domain::CommunicationError> Authenticate(
        std::string_view credential
    ) override;

    [[nodiscard]] bool WarmUp();
    [[nodiscard]] bool IsReady() const noexcept;

  private:
    struct EvpPkeyDeleter {
        void operator()(EVP_PKEY* key) const noexcept {
            EVP_PKEY_free(key);
        }
    };

    using KeyPtr = std::shared_ptr<EVP_PKEY>;
    using KeyMap = std::unordered_map<std::string, KeyPtr>;

    [[nodiscard]] std::expected<std::string, domain::CommunicationError> FetchOverHttp();
    [[nodiscard]] std::expected<KeyMap, domain::CommunicationError> ParseJwks(std::string_view json);
    [[nodiscard]] std::expected<void, domain::CommunicationError> RefreshKeys(bool forced);
    [[nodiscard]] std::expected<KeyPtr, domain::CommunicationError> ResolveKey(const std::string& kid);

    Config config_;
    std::shared_ptr<ports::IClock> clock_;
    std::shared_ptr<observability::Metrics> metrics_;
    Fetcher fetcher_;
    std::unique_ptr<trantor::EventLoopThread> http_loop_;
    std::string origin_;
    std::string path_;

    mutable std::shared_mutex mutex_;
    KeyMap keys_;
    bool loaded_once_{false};
    std::chrono::system_clock::time_point last_refresh_{};
    std::chrono::system_clock::time_point last_forced_attempt_{};
};

}  // namespace communication::adapters::auth
