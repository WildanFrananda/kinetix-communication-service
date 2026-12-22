#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <mqtt/client.hpp>

#include "adapters/http/RequestWorkers.hpp"
#include "adapters/mqtt/MqttCommandDispatcher.hpp"
#include "adapters/observability/Metrics.hpp"

namespace communication::adapters::mqtt {

class MqttOutboxConsumer {
  public:
    static constexpr std::chrono::seconds kConnectTimeout{10};
    static constexpr std::uint32_t kSessionExpiryIntervalSec{300};
    static constexpr std::chrono::seconds kRecoveryDelay{2};

    struct Settings {
        std::string host;
        std::uint16_t port;
        std::string client_id;
        std::string topic_prefix;
        std::string pki_directory;
    };

    MqttOutboxConsumer(
        Settings settings,
        std::shared_ptr<MqttCommandDispatcher> dispatcher,
        std::shared_ptr<http::RequestWorkers> workers,
        std::shared_ptr<observability::Metrics> metrics
    );

    ~MqttOutboxConsumer();

    [[nodiscard]] bool Start();
    void Stop();
    [[nodiscard]] bool IsConnected() const noexcept;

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
    void SubscribeAll();
    void ScheduleReconnect();
    void ScheduleRecoveryReconnect(std::uint64_t expected_generation);

    Settings settings_;
    std::shared_ptr<MqttCommandDispatcher> dispatcher_;
    std::shared_ptr<http::RequestWorkers> workers_;
    std::shared_ptr<observability::Metrics> metrics_;
    boost::asio::io_context io_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> keep_running_;
    boost::asio::ip::tcp::resolver resolver_;
    boost::asio::steady_timer reconnect_timer_;
    boost::asio::steady_timer connect_deadline_;
    boost::asio::steady_timer recovery_timer_;
    Client client_;
    std::shared_ptr<Socket> pending_socket_;
    std::uint64_t connect_attempt_{0};
    bool connecting_{false};
    bool recovery_scheduled_{false};
    std::atomic<std::uint64_t> connection_generation_{0};
    std::atomic<bool> connected_{false};
    std::atomic<bool> stopping_{false};
    std::thread network_;
};

}  // namespace communication::adapters::mqtt
