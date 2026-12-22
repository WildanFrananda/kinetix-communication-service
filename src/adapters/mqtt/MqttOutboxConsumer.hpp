#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <mqtt/sync_client.hpp>

#include "adapters/http/RequestWorkers.hpp"
#include "adapters/mqtt/MqttCommandDispatcher.hpp"
#include "adapters/observability/Metrics.hpp"

namespace communication::adapters::mqtt {

class MqttOutboxConsumer {
  public:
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
    using Client = decltype(::MQTT_NS::make_tls_sync_client(
        std::declval<boost::asio::io_context&>(),
        std::declval<std::string>(),
        std::declval<std::uint16_t>(),
        ::MQTT_NS::protocol_version::v5
    ));
    using PacketId = Client::element_type::packet_id_t;

    void SubscribeAll();
    void ScheduleReconnect();

    Settings settings_;
    std::shared_ptr<MqttCommandDispatcher> dispatcher_;
    std::shared_ptr<http::RequestWorkers> workers_;
    std::shared_ptr<observability::Metrics> metrics_;
    boost::asio::io_context io_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> keep_running_;
    boost::asio::steady_timer reconnect_timer_;
    Client client_;
    std::thread network_;
    std::atomic<bool> connected_{false};
    std::atomic<bool> stopping_{false};
};

}  // namespace communication::adapters::mqtt
