#include "adapters/mqtt/MqttMessageBroadcaster.hpp"

#include <utility>

#include <boost/asio/connect.hpp>
#include <boost/asio/post.hpp>
#include <trantor/utils/Logger.h>

#include "domain/CommunicationError.hpp"

#include "adapters/mqtt/MqttTls.hpp"
#include "adapters/mqtt/MqttTopics.hpp"
#include "adapters/wire/ChatWire.hpp"

namespace communication::adapters::mqtt {

using domain::CommunicationError;

MqttMessageBroadcaster::MqttMessageBroadcaster(
    Settings settings,
    std::shared_ptr<observability::Metrics> metrics
) : settings_(std::move(settings)),
    metrics_(std::move(metrics)),
    keep_running_(boost::asio::make_work_guard(io_)),
    resolver_(io_),
    reconnect_timer_(io_),
    connect_deadline_(io_),
    client_(::MQTT_NS::make_tls_client(
        io_,
        settings_.host,
        settings_.port,
        ::MQTT_NS::protocol_version::v5
    )) {}

MqttMessageBroadcaster::~MqttMessageBroadcaster() {
    Stop();
}

bool MqttMessageBroadcaster::IsConnected() const noexcept {
    return connected_.load(std::memory_order_acquire);
}

void MqttMessageBroadcaster::FailPendingLocked() {
    for (auto& [id, promise] : awaiting_) {
        promise->set_value(false);
    }
    awaiting_.clear();
}

void MqttMessageBroadcaster::AbortPendingConnect() {
    connect_deadline_.cancel();
    resolver_.cancel();
    if (pending_socket_) {
        boost::system::error_code ignored;
        pending_socket_->lowest_layer().close(ignored);
        pending_socket_.reset();
    }
    connecting_ = false;
}

void MqttMessageBroadcaster::StartAsyncConnect() {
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
        LOG_WARN << "mqtt broadcaster connect timed out after " << kConnectTimeout.count() << "s";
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
                LOG_WARN << "mqtt broadcaster resolve failed: " << ec.message();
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
                        LOG_WARN << "mqtt broadcaster tcp connect failed: " << connect_ec.message();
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
                                LOG_WARN << "mqtt broadcaster tls handshake failed: "
                                         << hs_ec.message();
                                AbortPendingConnect();
                                ScheduleReconnect();
                                return;
                            }

                            auto sock = std::move(pending_socket_);
                            client_->async_connect(
                                std::move(sock),
                                ::MQTT_NS::v5::properties{},
                                [this, attempt](::MQTT_NS::error_code mqtt_ec) {
                                    if (stopping_.load(std::memory_order_acquire) ||
                                        connect_attempt_ != attempt) {
                                        return;
                                    }
                                    if (mqtt_ec) {
                                        LOG_WARN << "mqtt broadcaster connect failed: "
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

void MqttMessageBroadcaster::ScheduleReconnect() {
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

bool MqttMessageBroadcaster::Start() {
    if (!ConfigureMutualTls(client_->get_ssl_context(), settings_.pki_directory, settings_.host)) {
        return false;
    }

    client_->set_client_id(settings_.client_id + "-out");
    client_->set_clean_start(true);
    client_->set_keep_alive_sec(30);

    client_->set_v5_connack_handler(
        [this](bool session_present, ::MQTT_NS::v5::connect_reason_code code, ::MQTT_NS::v5::properties) {
            connect_deadline_.cancel();
            connecting_ = false;
            if (code != ::MQTT_NS::v5::connect_reason_code::success) {
                connected_.store(false, std::memory_order_release);
                if (metrics_) {
                    metrics_->SetMqttBroadcasterUp(false);
                }
                LOG_ERROR << "mqtt broadcaster refused: "
                          << ::MQTT_NS::v5::connect_reason_code_to_str(code);
                ScheduleReconnect();
                return false;
            }
            connected_.store(true, std::memory_order_release);
            if (metrics_) {
                metrics_->SetMqttBroadcasterUp(true);
            }
            LOG_INFO << "mqtt broadcaster connected via mTLS (session_present=" << session_present
                     << ")";
            return true;
        }
    );

    client_->set_close_handler([this] {
        connect_deadline_.cancel();
        connecting_ = false;
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttBroadcasterUp(false);
        }
        FailPendingLocked();
        LOG_WARN << "mqtt broadcaster connection closed";
        ScheduleReconnect();
    });

    client_->set_error_handler([this](const ::MQTT_NS::error_code& error) {
        connect_deadline_.cancel();
        connecting_ = false;
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttBroadcasterUp(false);
        }
        FailPendingLocked();
        LOG_ERROR << "mqtt broadcaster connection error: " << error.message();
        ScheduleReconnect();
    });

    client_->set_v5_puback_handler(
        [this](PacketId id, ::MQTT_NS::v5::puback_reason_code code, ::MQTT_NS::v5::properties) {
            if (const auto waiting = awaiting_.find(id); waiting != awaiting_.end()) {
                const bool accepted = code == ::MQTT_NS::v5::puback_reason_code::success ||
                                      code == ::MQTT_NS::v5::puback_reason_code::no_matching_subscribers;
                waiting->second->set_value(accepted);
                awaiting_.erase(waiting);
            }
            return true;
        }
    );

    boost::asio::post(io_, [this] { StartAsyncConnect(); });
    network_ = std::thread([this] { io_.run(); });
    return true;
}

void MqttMessageBroadcaster::Stop() {
    stopping_.store(true, std::memory_order_release);
    if (!network_.joinable()) {
        return;
    }

    boost::asio::post(io_, [this] {
        reconnect_timer_.cancel();
        AbortPendingConnect();
        try {
            if (connected_.load(std::memory_order_acquire)) {
                client_->disconnect();
            }
            client_->force_disconnect();
        } catch (const std::exception& e) {
            LOG_WARN << "mqtt broadcaster disconnect was not clean: " << e.what();
        }
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttBroadcasterUp(false);
        }
        FailPendingLocked();
    });
    keep_running_.reset();
    network_.join();
}

std::future<bool> MqttMessageBroadcaster::PublishTo(
    std::string topic,
    std::string payload,
    std::uint32_t expiry_seconds
) {
    auto promise = std::make_shared<std::promise<bool>>();
    auto done = promise->get_future();

    boost::asio::post(
        io_,
        [this,
         topic = std::move(topic),
         payload = std::move(payload),
         expiry_seconds,
         promise = std::move(promise)]() mutable {
            if (!connected_.load(std::memory_order_acquire)) {
                promise->set_value(false);
                return;
            }
            try {
                ::MQTT_NS::v5::properties props;
                if (expiry_seconds > 0) {
                    props.push_back(
                        ::MQTT_NS::v5::property::message_expiry_interval(expiry_seconds)
                    );
                }
                const auto id = client_->publish(
                    std::move(topic),
                    std::move(payload),
                    ::MQTT_NS::qos::at_least_once,
                    std::move(props)
                );
                awaiting_.emplace(id, std::move(promise));
            } catch (const std::exception& e) {
                LOG_ERROR << "mqtt publish was refused: " << e.what();
                promise->set_value(false);
            }
        }
    );

    return done;
}

std::expected<void, CommunicationError> MqttMessageBroadcaster::Publish(
    const domain::Conversation& conversation,
    const domain::Message& message
) {
    const std::string payload = wire::SerializeBinary(wire::ToProto(message));

    auto first = PublishTo(MessagesTopic(settings_.topic_prefix, conversation.First()), payload);
    auto second = PublishTo(MessagesTopic(settings_.topic_prefix, conversation.Second()), payload);

    const auto deadline = std::chrono::steady_clock::now() + settings_.acknowledgement_timeout;
    const bool first_ok = first.wait_until(deadline) == std::future_status::ready && first.get();
    const bool second_ok = second.wait_until(deadline) == std::future_status::ready && second.get();

    if (first_ok && second_ok) {
        return {};
    }

    LOG_WARN << "mqtt did not acknowledge message " << message.Id().Value()
             << " for both parties (first=" << first_ok << ", second=" << second_ok << ")";
    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

std::expected<void, CommunicationError> MqttMessageBroadcaster::PublishReadReceipt(
    const domain::Conversation& conversation,
    const domain::ReadState& read_state,
    std::int64_t reader_unread_count
) {
    const std::string reader_payload =
        wire::SerializeBinary(wire::ToReadReceiptEvent(read_state, reader_unread_count));
    const std::string counterpart_payload =
        wire::SerializeBinary(wire::ToReadReceiptEvent(read_state, std::nullopt));

    auto reader_pub =
        PublishTo(ReceiptsTopic(settings_.topic_prefix, read_state.Reader()), reader_payload);

    std::future<bool> counterpart_pub;
    bool has_counterpart = false;
    if (const auto counterpart = conversation.CounterpartOf(read_state.Reader())) {
        has_counterpart = true;
        counterpart_pub =
            PublishTo(ReceiptsTopic(settings_.topic_prefix, *counterpart), counterpart_payload);
    }

    const auto deadline = std::chrono::steady_clock::now() + settings_.acknowledgement_timeout;
    const bool reader_ok =
        reader_pub.wait_until(deadline) == std::future_status::ready && reader_pub.get();
    const bool counterpart_ok =
        !has_counterpart ||
        (counterpart_pub.wait_until(deadline) == std::future_status::ready && counterpart_pub.get());

    if (reader_ok && counterpart_ok) {
        return {};
    }

    LOG_WARN << "mqtt did not acknowledge read receipt for conversation "
             << conversation.Id().Value();
    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

std::expected<void, CommunicationError> MqttMessageBroadcaster::PublishCallSignal(
    const domain::PrincipalId& recipient,
    const ports::CallSignal& signal
) {
    const std::string payload = wire::SerializeBinary(wire::ToProto(signal));
    auto published =
        PublishTo(CallsTopic(settings_.topic_prefix, recipient), payload, signal.expiry_seconds);

    const auto deadline = std::chrono::steady_clock::now() + settings_.acknowledgement_timeout;
    const bool ok = published.wait_until(deadline) == std::future_status::ready && published.get();
    if (ok) {
        return {};
    }

    LOG_WARN << "mqtt did not acknowledge call signal for call " << signal.call.Id().Value()
             << " to " << recipient.Value();
    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

}  // namespace communication::adapters::mqtt
