#include "adapters/mqtt/MqttMessageBroadcaster.hpp"

#include <utility>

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
    reconnect_timer_(io_),
    client_(::MQTT_NS::make_tls_sync_client(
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

void MqttMessageBroadcaster::ScheduleReconnect() {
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
            LOG_WARN << "mqtt broadcaster reconnect failed: " << e.what();
            ScheduleReconnect();
        }
    });
}

bool MqttMessageBroadcaster::Start() {
    if (!ConfigureMutualTls(client_->get_ssl_context(), settings_.pki_directory)) {
        return false;
    }

    client_->set_client_id(settings_.client_id + "-out");
    client_->set_clean_start(true);
    client_->set_keep_alive_sec(30);

    client_->set_v5_connack_handler(
        [this](bool session_present, ::MQTT_NS::v5::connect_reason_code code, ::MQTT_NS::v5::properties) {
            if (code != ::MQTT_NS::v5::connect_reason_code::success) {
                connected_.store(false, std::memory_order_release);
                if (metrics_) {
                    metrics_->SetMqttBroadcasterUp(false);
                }
                LOG_ERROR << "mqtt broadcaster refused: "
                          << ::MQTT_NS::v5::connect_reason_code_to_str(code);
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
        connected_.store(false, std::memory_order_release);
        if (metrics_) {
            metrics_->SetMqttBroadcasterUp(false);
        }
        FailPendingLocked();
        LOG_WARN << "mqtt broadcaster connection closed";
        ScheduleReconnect();
    });

    client_->set_error_handler([this](const ::MQTT_NS::error_code& error) {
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

    try {
        client_->connect();
    } catch (const std::exception& e) {
        LOG_ERROR << "could not reach mqtt broker at " << settings_.host << ':' << settings_.port
                  << ": " << e.what();
        return false;
    }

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
        try {
            if (connected_.load(std::memory_order_acquire)) {
                client_->disconnect();
            }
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

std::future<bool> MqttMessageBroadcaster::PublishTo(std::string topic, std::string payload) {
    auto promise = std::make_shared<std::promise<bool>>();
    auto done = promise->get_future();

    boost::asio::post(
        io_,
        [this, topic = std::move(topic), payload = std::move(payload), promise = std::move(promise)]() mutable {
            if (!connected_.load(std::memory_order_acquire)) {
                promise->set_value(false);
                return;
            }
            try {
                const auto id = client_->publish(
                    std::move(topic),
                    std::move(payload),
                    ::MQTT_NS::qos::at_least_once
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

}  // namespace communication::adapters::mqtt
