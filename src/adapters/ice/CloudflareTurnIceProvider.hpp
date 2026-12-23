#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <trantor/net/EventLoopThread.h>

#include "domain/CommunicationError.hpp"
#include "domain/IceServerConfig.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IClock.hpp"
#include "ports/IIceServerProvider.hpp"

namespace communication::adapters::ice {

class CloudflareTurnIceProvider final : public ports::IIceServerProvider {
  public:
    using Fetcher = std::function<std::expected<std::string, domain::CommunicationError>(
        std::string_view path,
        std::string_view body
    )>;

    struct Config {
        std::string api_base_url{"https://rtc.live.cloudflare.com"};
        std::string turn_key_id;
        std::string api_token;
        domain::IceTransportPolicy policy{domain::IceTransportPolicy::kRelay};
        std::chrono::seconds ttl{900};
        std::chrono::milliseconds timeout{3000};
    };

    CloudflareTurnIceProvider(
        Config config,
        std::shared_ptr<ports::IClock> clock,
        Fetcher fetcher = {}
    );

    ~CloudflareTurnIceProvider() override;

    [[nodiscard]] std::expected<domain::IceServerConfig, domain::CommunicationError> Mint(
        const domain::PrincipalId& principal
    ) override;

  private:
    [[nodiscard]] std::expected<std::string, domain::CommunicationError> PostGenerate(
        std::string_view path,
        std::string_view body
    );

    Config config_;
    std::shared_ptr<ports::IClock> clock_;
    Fetcher fetcher_;
    std::unique_ptr<trantor::EventLoopThread> http_loop_;
};

}  // namespace communication::adapters::ice
