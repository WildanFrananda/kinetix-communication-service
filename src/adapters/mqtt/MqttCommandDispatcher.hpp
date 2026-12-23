#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "ports/IPresenceAndUnreadStore.hpp"

#include "adapters/observability/Metrics.hpp"
#include "app/ManageCall.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/SendMessage.hpp"

namespace communication::adapters::mqtt {

struct ReplyEnvelope {
    std::string topic;
    std::string correlation_data;
    std::string payload;
};

struct DispatchDecision {
    bool send_puback{false};
    std::optional<ReplyEnvelope> reply;
};

class MqttCommandDispatcher {
  public:
    static constexpr std::size_t kMaxOutboxPayloadBytes = 16384;
    static constexpr std::size_t kMaxReadPayloadBytes = 512;
    static constexpr std::size_t kMaxCallPayloadBytes = 16384;
    static constexpr std::size_t kMaxPresencePayloadBytes = 8192;
    static constexpr std::size_t kMaxCorrelationDataBytes = 256;
    static constexpr std::size_t kMaxReplyPayloadBytes = 16384;

    MqttCommandDispatcher(
        std::string topic_prefix,
        std::string service_username,
        std::shared_ptr<app::SendMessage> send_message,
        std::shared_ptr<app::MarkConversationRead> mark_read,
        std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
        std::shared_ptr<observability::Metrics> metrics,
        std::shared_ptr<app::ManageCall> manage_call = nullptr
    );

    [[nodiscard]] DispatchDecision Handle(
        std::string_view topic,
        std::string_view payload,
        bool is_dup,
        std::string_view correlation_data
    );

  private:
    [[nodiscard]] DispatchDecision HandleOutbox(
        std::string_view sender,
        std::string_view payload,
        bool is_dup,
        std::string_view correlation_data
    );

    [[nodiscard]] DispatchDecision HandleRead(
        std::string_view reader,
        std::string_view payload,
        bool is_dup,
        std::string_view correlation_data
    );

    [[nodiscard]] DispatchDecision HandleCall(
        std::string_view actor,
        std::string_view payload,
        bool is_dup,
        std::string_view correlation_data
    );

    [[nodiscard]] DispatchDecision HandlePresence(
        bool connected,
        std::string_view topic_client_id,
        std::string_view payload
    );

    std::string topic_prefix_;
    std::string service_username_;
    std::shared_ptr<app::SendMessage> send_message_;
    std::shared_ptr<app::MarkConversationRead> mark_read_;
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread_;
    std::shared_ptr<observability::Metrics> metrics_;
    std::shared_ptr<app::ManageCall> manage_call_;
};

}  // namespace communication::adapters::mqtt
