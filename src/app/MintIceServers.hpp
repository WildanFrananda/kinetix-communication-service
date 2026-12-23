#pragma once

#include <expected>
#include <memory>
#include <string_view>

#include "domain/CommunicationError.hpp"
#include "domain/IceServerConfig.hpp"
#include "ports/ICallRepository.hpp"
#include "ports/IConversationRepository.hpp"
#include "ports/IIceServerProvider.hpp"
#include "ports/IOrderCallAuthorizer.hpp"

namespace communication::app {

class MintIceServers {
  public:
    MintIceServers(
        std::shared_ptr<ports::IConversationRepository> conversations,
        std::shared_ptr<ports::ICallRepository> calls,
        std::shared_ptr<ports::IOrderCallAuthorizer> authorizer,
        std::shared_ptr<ports::IIceServerProvider> ice_provider
    );

    [[nodiscard]] std::expected<domain::IceServerConfig, domain::CommunicationError> Execute(
        std::string_view requester,
        std::string_view conversation_id,
        std::string_view call_id
    );

  private:
    std::shared_ptr<ports::IConversationRepository> conversations_;
    std::shared_ptr<ports::ICallRepository> calls_;
    std::shared_ptr<ports::IOrderCallAuthorizer> authorizer_;
    std::shared_ptr<ports::IIceServerProvider> ice_provider_;
};

}  // namespace communication::app
