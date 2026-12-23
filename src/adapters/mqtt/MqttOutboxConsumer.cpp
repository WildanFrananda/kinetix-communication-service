#include "adapters/mqtt/MqttOutboxConsumer.hpp"

#include <chrono>
#include <optional>
#include <utility>

#include <boost/asio/connect.hpp>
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

[[nodiscard]] ::MQTT_NS::v5::properties ConsumerConnectProperties() {
    ::MQTT_NS::v5::properties props;
    props.push_back(
        ::MQTT_NS::v5::property::session_expiry_interval(
            MqttOutboxConsumer::kSessionExpiryIntervalSec
        )
    );
    return props;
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
    resolver_(io_),
    reconnect_timer_(io_),
    connect_deadline_(io_),
    recovery_timer_(io_),
    client_(::MQTT_NS::make_tls_client(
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
    client_->subscribe(SharedCallFilter(settings_.topic_prefix), ::MQTT_NS::qos::at_least_once);
    client_->subscribe(SharedConnectedFilter(), ::MQTT_NS::qos::at_most_once);
    client_->subscribe(SharedDisconnectedFilter(), ::MQTT_NS::qos::at_most_once);
}

void MqttOutboxConsumer::AbortPendingConnect() {
    connect_deadline_.cancel();
    resolver_.cancel();
    if (pending_socket_) {
        boost::system::error_code ignored;
        pending_socket_->lowest_layer().close(ignored);
        pending_socket_.reset();
    }
    connecting_ = false;
}

void MqttOutboxConsumer::StartAsyncConnect() {
    if (stopping_.load(std::memory_order_acquire) || connecting_ ||
        connected_.load(std::memory_order_acquire)) {
        return;
    }

    connecting_ = true;
    const std::uint64_t attempt = ++connect_attempt_;

    connect_deadline_.expires_after(kConnectTimeout);
    connect_deadline_.async_wait([this, attempt](const boost::system::error_code& ec) {
        if (ec || stopping_.load(std::memory_order_acquire) || !connecting_ ||
            connect_attempt_ != attempt) {
            return;
        }
        LOG_WARN << "mqtt consumer connect timed out after " << kConnectTimeout.count() << "s";
        AbortPendingConnect();
        try {
            client_->force_disconnect();
        } catch (...) {
        }
        ScheduleReconnect();
    });

    resolver_.async_resolve(
        settings_.host,
        std::to_string(settings_.port),
        [this, attempt](
            const boost::system::error_code& ec,
            boost::asio::ip::tcp::resolver::results_type endpoints
        ) {
            if (stopping_.load(std::memory_order_acquire) || !connecting_ ||
                connect_attempt_ != attempt) {
                return;
            }
            if (ec) {
                LOG_WARN << "mqtt consumer resolve failed: " << ec.message();
                AbortPendingConnect();
                ScheduleReconnect();
                return;
            }

            pending_socket_ = std::make_shared<Socket>(io_, client_->get_ssl_context());
            boost::asio::async_connect(
                pending_socket_->lowest_layer(),
                endpoints,
                [this, attempt](
                    const boost::system::error_code& connect_ec,
                    const boost::asio::ip::tcp::endpoint&
                ) {
                    if (stopping_.load(std::memory_order_acquire) || !connecting_ ||
                        connect_attempt_ != attempt || !pending_socket_) {
                        return;
                    }
                    if (connect_ec) {
                        LOG_WARN << "mqtt consumer tcp connect failed: " << connect_ec.message();
                        AbortPendingConnect();
                        ScheduleReconnect();
                        return;
                    }

                    ApplyTlsSniIfHostname(pending_socket_->socket().native_handle(), settings_.host);
                    pending_socket_->async_handshake(
                        boost::asio::ssl::stream_base::client,
                        [this, attempt](const boost::system::error_code& hs_ec) {
                            if (stopping_.load(std::memory_order_acquire) || !connecting_ ||
                                connect_attempt_ != attempt || !pending_socket_) {
                                return;
                            }
                            if (hs_ec) {
                                LOG_WARN << "mqtt consumer tls handshake failed: "
                                         << hs_ec.message();
                                AbortPendingConnect();
                                ScheduleReconnect();
                                return;
                            }

                            auto sock = std::move(pending_socket_);
                            client_->async_connect(
                                std::move(sock),
                                ConsumerConnectProperties(),
                                [this, attempt](::MQTT_NS::error_code mqtt_ec) {
                                    if (stopping_.load(std::memory_order_acquire) ||
                                        connect_attempt_ != attempt) {
                                        return;
                                    }
                                    if (mqtt_ec) {
                                        LOG_WARN << "mqtt consumer connect failed: "
                                                 << mqtt_ec.message();
                                        AbortPendingConnect();
                                        ScheduleReconnect();
                                    }
                                },
                                true
                            );
                        }
                    );
                }
            );
        }
    );
}

void MqttOutboxConsumer::ScheduleReconnect() {
    if (stopping_.load(std::memory_order_acquire) || connecting_ ||
        connected_.load(std::memory_order_acquire)) {
        return;
    }
    reconnect_timer_.expires_after(std::chrono::seconds(2));
    reconnect_timer_.async_wait([this](const boost::system::error_code& ec) {
        if (ec || stopping_.load(std::memory_order_acquire)) {
            return;
        }
        StartAsyncConnect();
    });
}

void MqttOutboxConsumer::ScheduleRecoveryReconnect(std::uint64_t expected_generation) {
    if (stopping_.load(std::memory_order_acquire) || recovery_scheduled_ ||
        !connected_.load(std::memory_order_acquire) ||
        connection_generation_.load(std::memory_order_acquire) != expected_generation) {
        return;
    }

    recovery_scheduled_ = true;
    recovery_timer_.expires_after(kRecoveryDelay);
    recovery_timer_.async_wait([this, expected_generation](const boost::system::error_code& ec) {
        recovery_scheduled_ = false;
        if (ec || stopping_.load(std::memory_order_acquire) ||
            !connected_.load(std::memory_order_acquire) ||
            connection_generation_.load(std::memory_order_acquire) != expected_generation) {
            return;
        }
        LOG_WARN << "reconnecting mqtt consumer under retained session to trigger redelivery of "
                    "unacknowledged QoS 1 commands";
        connection_generation_.fetch_add(1, std::memory_order_acq_rel);
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttConsumerUp(false);
        }
        try {
            client_->force_disconnect();
        } catch (...) {
        }
        ScheduleReconnect();
    });
}

bool MqttOutboxConsumer::Start() {
    if (!ConfigureMutualTls(client_->get_ssl_context(), settings_.pki_directory, settings_.host)) {
        return false;
    }

    client_->set_client_id(settings_.client_id + "-in");
    client_->set_clean_start(false);
    client_->set_keep_alive_sec(30);
    client_->set_auto_pub_response(false);

    client_->set_v5_connack_handler(
        [this](bool session_present, ::MQTT_NS::v5::connect_reason_code code, ::MQTT_NS::v5::properties) {
            connect_deadline_.cancel();
            recovery_timer_.cancel();
            recovery_scheduled_ = false;
            connecting_ = false;
            if (code != ::MQTT_NS::v5::connect_reason_code::success) {
                connection_generation_.fetch_add(1, std::memory_order_acq_rel);
                connected_.store(false, std::memory_order_release);
                if (metrics_) {
                    metrics_->SetMqttConsumerUp(false);
                }
                LOG_ERROR << "mqtt consumer refused: "
                          << ::MQTT_NS::v5::connect_reason_code_to_str(code);
                ScheduleReconnect();
                return false;
            }
            connection_generation_.fetch_add(1, std::memory_order_acq_rel);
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
        connect_deadline_.cancel();
        recovery_timer_.cancel();
        recovery_scheduled_ = false;
        connecting_ = false;
        connection_generation_.fetch_add(1, std::memory_order_acq_rel);
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttConsumerUp(false);
        }
        LOG_WARN << "mqtt consumer connection closed";
        ScheduleReconnect();
    });

    client_->set_error_handler([this](const ::MQTT_NS::error_code& error) {
        connect_deadline_.cancel();
        recovery_timer_.cancel();
        recovery_scheduled_ = false;
        connecting_ = false;
        connection_generation_.fetch_add(1, std::memory_order_acq_rel);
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
            const std::uint64_t generation =
                connection_generation_.load(std::memory_order_acquire);

            const bool submitted = workers_->Submit(
                [this,
                 pid,
                 generation,
                 is_dup,
                 topic = std::move(topic),
                 payload = std::move(payload),
                 correlation = std::move(correlation)]() mutable {
                    auto decision = dispatcher_->Handle(topic, payload, is_dup, correlation);

                    boost::asio::post(
                        io_,
                        [this, pid, generation, decision = std::move(decision)]() mutable {
                            if (!connected_.load(std::memory_order_acquire) ||
                                connection_generation_.load(std::memory_order_acquire) !=
                                    generation) {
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
                            if (decision.send_puback) {
                                if (pid.has_value()) {
                                    try {
                                        client_->puback(
                                            *pid,
                                            ::MQTT_NS::v5::puback_reason_code::success
                                        );
                                    } catch (const std::exception& e) {
                                        LOG_WARN << "failed to send manual PUBACK: " << e.what();
                                    }
                                }
                            } else if (pid.has_value()) {
                                ScheduleRecoveryReconnect(generation);
                            }
                        }
                    );
                }
            );

            if (!submitted) {
                if (metrics_) {
                    metrics_->IncWorkerRejected();
                }
                LOG_WARN << "worker pool saturated; scheduling retained-session recovery reconnect";
                if (pid.has_value()) {
                    ScheduleRecoveryReconnect(generation);
                }
            }

            return true;
        }
    );

    boost::asio::post(io_, [this] { StartAsyncConnect(); });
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
        recovery_timer_.cancel();
        recovery_scheduled_ = false;
        AbortPendingConnect();
        connection_generation_.fetch_add(1, std::memory_order_acq_rel);
        try {
            if (connected_.load(std::memory_order_acquire)) {
                client_->disconnect();
            }
            client_->force_disconnect();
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
