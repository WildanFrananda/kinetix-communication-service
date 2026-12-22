#include "adapters/mqtt/MqttOutboxConsumer.hpp"

#include <chrono>
#include <optional>
#include <utility>

#include <boost/asio/post.hpp>
#include <trantor/utils/Logger.h>

#include "adapters/mqtt/MqttTls.hpp"
#include "adapters/mqtt/MqttTopics.hpp"

namespace communication::adapters::mqtt {
namespace {

[[nodiscard]] std::string ExtractCorrelationData(const ::MQTT_NS::v5::properties& props) {
    for (const auto& prop : props) {
        if (const auto* corr = std::get_if<::MQTT_NS::v5::property::correlation_data>(&prop)) {
            return std::string(corr->val());
        }
    }
    return {};
}

}  // namespace

MqttOutboxConsumer::MqttOutboxConsumer(
    Settings settings,
    std::shared_ptr<MqttCommandDispatcher> dispatcher,
    std::shared_ptr<http::RequestWorkers> workers,
    std::shared_ptr<observability::Metrics> metrics
) : settings_(std::move(settings)),
    dispatcher_(std::move(dispatcher)),
    workers_(std::move(workers)),
    metrics_(std::move(metrics)),
    keep_running_(boost::asio::make_work_guard(io_)),
    reconnect_timer_(io_),
    client_(::MQTT_NS::make_tls_sync_client(
        io_,
        settings_.host,
        settings_.port,
        ::MQTT_NS::protocol_version::v5
    )) {}

MqttOutboxConsumer::~MqttOutboxConsumer() {
    Stop();
}

bool MqttOutboxConsumer::IsConnected() const noexcept {
    return connected_.load(std::memory_order_acquire);
}

void MqttOutboxConsumer::SubscribeAll() {
    client_->subscribe(SharedOutboxFilter(settings_.topic_prefix), ::MQTT_NS::qos::at_least_once);
    client_->subscribe(SharedReadFilter(settings_.topic_prefix), ::MQTT_NS::qos::at_least_once);
    client_->subscribe(SharedConnectedFilter(), ::MQTT_NS::qos::at_most_once);
    client_->subscribe(SharedDisconnectedFilter(), ::MQTT_NS::qos::at_most_once);
}

void MqttOutboxConsumer::ScheduleReconnect() {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    reconnect_timer_.expires_after(std::chrono::seconds(2));
    reconnect_timer_.async_wait([this](const boost::system::error_code& ec) {
        if (ec || stopping_.load(std::memory_order_acquire)) {
            return;
        }
        try {
            client_->connect();
        } catch (const std::exception& e) {
            LOG_WARN << "mqtt consumer reconnect failed: " << e.what();
            ScheduleReconnect();
        }
    });
}

bool MqttOutboxConsumer::Start() {
    if (!ConfigureMutualTls(client_->get_ssl_context(), settings_.pki_directory)) {
        return false;
    }

    client_->set_client_id(settings_.client_id + "-in");
    client_->set_clean_start(false);
    client_->set_keep_alive_sec(30);
    client_->set_auto_pub_response(false);

    client_->set_v5_connack_handler(
        [this](bool session_present, ::MQTT_NS::v5::connect_reason_code code, ::MQTT_NS::v5::properties) {
            if (code != ::MQTT_NS::v5::connect_reason_code::success) {
                connected_.store(false, std::memory_order_release);
                if (metrics_) {
                    metrics_->SetMqttConsumerUp(false);
                }
                LOG_ERROR << "mqtt consumer refused: "
                          << ::MQTT_NS::v5::connect_reason_code_to_str(code);
                return false;
            }
            connected_.store(true, std::memory_order_release);
            if (metrics_) {
                metrics_->SetMqttConsumerUp(true);
            }
            SubscribeAll();
            LOG_INFO << "mqtt consumer connected via mTLS and subscribed to shared topics "
                        "(session_present="
                     << session_present << ")";
            return true;
        }
    );

    client_->set_close_handler([this] {
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttConsumerUp(false);
        }
        LOG_WARN << "mqtt consumer connection closed";
        ScheduleReconnect();
    });

    client_->set_error_handler([this](const ::MQTT_NS::error_code& error) {
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttConsumerUp(false);
        }
        LOG_ERROR << "mqtt consumer connection error: " << error.message();
        ScheduleReconnect();
    });

    client_->set_v5_publish_handler(
        [this](
            ::MQTT_NS::optional<PacketId> packet_id,
            ::MQTT_NS::publish_options pubopts,
            ::MQTT_NS::buffer topic_buf,
            ::MQTT_NS::buffer payload_buf,
            ::MQTT_NS::v5::properties props
        ) {
            std::string topic(topic_buf.data(), topic_buf.size());
            std::string payload(payload_buf.data(), payload_buf.size());
            std::string correlation = ExtractCorrelationData(props);
            const bool is_dup = pubopts.get_dup() == ::MQTT_NS::dup::yes;
            const std::optional<PacketId> pid =
                packet_id ? std::optional<PacketId>(*packet_id) : std::nullopt;

            const bool submitted = workers_->Submit(
                [this,
                 pid,
                 is_dup,
                 topic = std::move(topic),
                 payload = std::move(payload),
                 correlation = std::move(correlation)]() mutable {
                    auto decision = dispatcher_->Handle(topic, payload, is_dup, correlation);

                    boost::asio::post(
                        io_,
                        [this, pid, decision = std::move(decision)]() mutable {
                            if (!connected_.load(std::memory_order_acquire)) {
                                return;
                            }
                            if (decision.reply.has_value()) {
                                ::MQTT_NS::v5::properties reply_props;
                                if (!decision.reply->correlation_data.empty()) {
                                    reply_props.push_back(
                                        ::MQTT_NS::v5::property::correlation_data(
                                            ::MQTT_NS::allocate_buffer(
                                                decision.reply->correlation_data
                                            )
                                        )
                                    );
                                }
                                try {
                                    client_->publish(
                                        std::move(decision.reply->topic),
                                        std::move(decision.reply->payload),
                                        ::MQTT_NS::qos::at_least_once,
                                        std::move(reply_props)
                                    );
                                } catch (const std::exception& e) {
                                    LOG_WARN << "failed to publish mqtt command reply: "
                                             << e.what();
                                }
                            }
                            if (decision.send_puback && pid.has_value()) {
                                try {
                                    client_->puback(*pid, ::MQTT_NS::v5::puback_reason_code::success);
                                } catch (const std::exception& e) {
                                    LOG_WARN << "failed to send manual PUBACK: " << e.what();
                                }
                            }
                        }
                    );
                }
            );

            if (!submitted) {
                if (metrics_) {
                    metrics_->IncWorkerRejected();
                }
                LOG_WARN << "worker pool saturated; withholding PUBACK for broker redelivery";
            }

            return true;
        }
    );

    try {
        client_->connect();
    } catch (const std::exception& e) {
        LOG_ERROR << "could not reach mqtt broker for consumer at " << settings_.host << ':'
                  << settings_.port << ": " << e.what();
        return false;
    }

    network_ = std::thread([this] { io_.run(); });
    return true;
}

void MqttOutboxConsumer::Stop() {
    stopping_.store(true, std::memory_order_release);
    if (!network_.joinable()) {
        return;
    }

    boost::asio::post(io_, [this] {
        reconnect_timer_.cancel();
        try {
            if (connected_.load(std::memory_order_acquire)) {
                client_->disconnect();
            }
        } catch (const std::exception& e) {
            LOG_WARN << "mqtt consumer disconnect was not clean: " << e.what();
        }
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttConsumerUp(false);
        }
    });
    keep_running_.reset();
    network_.join();
}

}  // namespace communication::adapters::mqtt
