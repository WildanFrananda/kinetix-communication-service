#pragma once

#include <chrono>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "domain/CommunicationError.hpp"
#include "domain/IceServerConfig.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IClock.hpp"
#include "ports/IIceServerProvider.hpp"

namespace communication::adapters::ice {

class CoturnHmacIceProvider final : public ports::IIceServerProvider {
  public:
    struct Config {
        std::vector<std::string> turn_urls;
        std::string shared_secret;
        domain::IceTransportPolicy policy{domain::IceTransportPolicy::kRelay};
        std::chrono::seconds ttl{900};
    };

    CoturnHmacIceProvider(Config config, std::shared_ptr<ports::IClock> clock);

    [[nodiscard]] std::expected<domain::IceServerConfig, domain::CommunicationError> Mint(
        const domain::PrincipalId& principal
    ) override;

  private:
    Config config_;
    std::shared_ptr<ports::IClock> clock_;
};

}  // namespace communication::adapters::ice
