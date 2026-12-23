#pragma once

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "domain/Call.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/IceCandidateData.hpp"
#include "ports/ICallRepository.hpp"
#include "ports/ICallRuntimeStore.hpp"

namespace communication::app {

struct CallView {
    domain::Call call;
    std::optional<std::string> sdp_offer;
    std::vector<domain::IceCandidateData> pending_ice_candidates;
    std::chrono::system_clock::time_point ring_expires_at{};
};

class GetCall {
  public:
    GetCall(
        std::shared_ptr<ports::ICallRepository> calls,
        std::shared_ptr<ports::ICallRuntimeStore> runtime
    );

    [[nodiscard]] std::expected<CallView, domain::CommunicationError> Execute(
        std::string_view requester,
        std::string_view call_id
    );

  private:
    std::shared_ptr<ports::ICallRepository> calls_;
    std::shared_ptr<ports::ICallRuntimeStore> runtime_;
};

}  // namespace communication::app
