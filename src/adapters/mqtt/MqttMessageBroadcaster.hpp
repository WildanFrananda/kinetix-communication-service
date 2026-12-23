#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <mqtt/client.hpp>

#include "domain/CommunicationError.hpp"
#include "domain/Conversation.hpp"
#include "domain/Message.hpp"
#include "domain/ReadState.hpp"
#include "ports/ICallSignalingBroadcaster.hpp"
#include "ports/IMessageBroadcaster.hpp"

#include "adapters/observability/Metrics.hpp"

namespace communication::adapters::mqtt {

class MqttMessageBroadcaster final : public ports::IMessageBroadcaster,
                                     public ports::ICallSignalingBroadcaster {
  public:
    static constexpr std::chrono::seconds kConnectTimeout{10};

    struct Settings {
        std::string host;
        std::uint16_t port;
        std::string client_id;
        std::string topic_prefix;
        std::string pki_directory;
        std::chrono::milliseconds acknowledgement_timeout;
    };

    MqttMessageBroadcaster(
        Settings settings,
        std::shared_ptr<observability::Metrics> metrics
    );

    ~MqttMessageBroadcaster() override;

    [[nodiscard]] bool Start();
    void Stop();
    [[nodiscard]] bool IsConnected() const noexcept;

    [[nodiscard]] std::expected<void, domain::CommunicationError> Publish(
        const domain::Conversation& conversation,
        const domain::Message& message
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> PublishReadReceipt(
        const domain::Conversation& conversation,
        const domain::ReadState& read_state,
        std::int64_t reader_unread_count
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> PublishCallSignal(
        const domain::PrincipalId& recipient,
        const ports::CallSignal& signal
    ) override;

  private:
    using Client = decltype(::MQTT_NS::make_tls_client(
        std::declval<boost::asio::io_context&>(),
        std::declval<std::string>(),
        std::declval<std::uint16_t>(),
        ::MQTT_NS::protocol_version::v5
    ));
    using Socket = ::MQTT_NS::tcp_endpoint<
        ::MQTT_NS::tls::stream<boost::asio::ip::tcp::socket>,
        ::MQTT_NS::strand>;
    using PacketId = Client::element_type::packet_id_t;

    void StartAsyncConnect();
    void AbortPendingConnect();
    void ScheduleReconnect();
    void FailPendingLocked();
    [[nodiscard]] std::future<bool> PublishTo(
        std::string topic,
        std::string payload,
        std::uint32_t expiry_seconds = 0
    );

    Settings settings_;
    std::shared_ptr<observability::Metrics> metrics_;
    boost::asio::io_context io_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> keep_running_;
    boost::asio::ip::tcp::resolver resolver_;
    boost::asio::steady_timer reconnect_timer_;
    boost::asio::steady_timer connect_deadline_;
    Client client_;
    std::shared_ptr<Socket> pending_socket_;
    std::unordered_map<PacketId, std::shared_ptr<std::promise<bool>>> awaiting_;
    std::uint64_t connect_attempt_{0};
    bool connecting_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> stopping_{false};
    std::thread network_;
};

}  // namespace communication::adapters::mqtt
