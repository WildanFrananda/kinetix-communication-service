#pragma once

#include <expected>

#include "domain/CommunicationError.hpp"
#include "domain/IceServerConfig.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::ports {

class IIceServerProvider {
  public:
    virtual ~IIceServerProvider() = default;

    IIceServerProvider(const IIceServerProvider&) = delete;
    IIceServerProvider& operator=(const IIceServerProvider&) = delete;
    IIceServerProvider(IIceServerProvider&&) = delete;
    IIceServerProvider& operator=(IIceServerProvider&&) = delete;

    [[nodiscard]] virtual std::expected<domain::IceServerConfig, domain::CommunicationError> Mint(
        const domain::PrincipalId& principal
    ) = 0;

  protected:
    IIceServerProvider() = default;
};

}  // namespace communication::ports
