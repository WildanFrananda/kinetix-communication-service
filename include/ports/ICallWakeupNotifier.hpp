#pragma once

#include <chrono>
#include <cstdint>
#include <expected>

#include "domain/CallId.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::ports {

enum class CallWakeupKind : std::uint8_t {
    kIncoming,
    kCancelled,
};

class ICallWakeupNotifier {
  public:
    virtual ~ICallWakeupNotifier() = default;

    ICallWakeupNotifier(const ICallWakeupNotifier&) = delete;
    ICallWakeupNotifier& operator=(const ICallWakeupNotifier&) = delete;
    ICallWakeupNotifier(ICallWakeupNotifier&&) = delete;
    ICallWakeupNotifier& operator=(ICallWakeupNotifier&&) = delete;

    [[nodiscard]] virtual std::expected<void, domain::CommunicationError> SendWakeup(
        const domain::PrincipalId& recipient,
        CallWakeupKind kind,
        const domain::CallId& call_id,
        const domain::ConversationId& conversation_id,
        const domain::OrderNumber& order_number,
        const domain::PrincipalId& caller,
        std::chrono::system_clock::time_point expires_at
    ) = 0;

  protected:
    ICallWakeupNotifier() = default;
};

}  // namespace communication::ports
