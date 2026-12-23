#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <string_view>
#include <vector>

#include "domain/Call.hpp"
#include "domain/CommunicationError.hpp"
#include "ports/ICallRepository.hpp"
#include "ports/IConversationRepository.hpp"

namespace communication::app {

class ListCalls {
  public:
    static constexpr std::size_t kMaxPage = 100;
    static constexpr std::size_t kDefaultPage = 50;

    ListCalls(
        std::shared_ptr<ports::IConversationRepository> conversations,
        std::shared_ptr<ports::ICallRepository> calls
    );

    [[nodiscard]] std::expected<std::vector<domain::Call>, domain::CommunicationError> Execute(
        std::string_view requester,
        std::string_view conversation_id,
        std::string_view before,
        std::size_t limit
    );

  private:
    std::shared_ptr<ports::IConversationRepository> conversations_;
    std::shared_ptr<ports::ICallRepository> calls_;
};

}  // namespace communication::app
