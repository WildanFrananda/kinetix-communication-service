#pragma once

#include <expected>

#include "domain/CommunicationError.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::ports {

class IOrderCallAuthorizer {
  public:
    virtual ~IOrderCallAuthorizer() = default;

    IOrderCallAuthorizer(const IOrderCallAuthorizer&) = delete;
    IOrderCallAuthorizer& operator=(const IOrderCallAuthorizer&) = delete;
    IOrderCallAuthorizer(IOrderCallAuthorizer&&) = delete;
    IOrderCallAuthorizer& operator=(IOrderCallAuthorizer&&) = delete;

    [[nodiscard]] virtual std::expected<bool, domain::CommunicationError> IsCallPermitted(
        const domain::OrderNumber& order_number,
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee
    ) = 0;

  protected:
    IOrderCallAuthorizer() = default;
};

}  // namespace communication::ports
