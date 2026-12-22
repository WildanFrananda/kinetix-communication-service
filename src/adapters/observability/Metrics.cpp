#include "adapters/observability/Metrics.hpp"

#include <sstream>

namespace communication::adapters::observability {

std::string Metrics::RenderPrometheus() const {
    std::ostringstream out;
    out << "# HELP communication_outbox_messages_total Inbound MQTT outbox messages processed by outcome.\n"
        << "# TYPE communication_outbox_messages_total counter\n"
        << "communication_outbox_messages_total{outcome=\"accepted\"} "
        << outbox_accepted_.load(std::memory_order_relaxed) << "\n"
        << "communication_outbox_messages_total{outcome=\"duplicate\"} "
        << outbox_duplicate_.load(std::memory_order_relaxed) << "\n"
        << "communication_outbox_messages_total{outcome=\"refused\"} "
        << outbox_refused_.load(std::memory_order_relaxed) << "\n"
        << "communication_outbox_messages_total{outcome=\"redelivered\"} "
        << outbox_redelivered_.load(std::memory_order_relaxed) << "\n"
        << "communication_outbox_messages_total{outcome=\"transient_error\"} "
        << outbox_transient_error_.load(std::memory_order_relaxed) << "\n"
        << "# HELP communication_read_commands_total Inbound MQTT mark-read commands processed by outcome.\n"
        << "# TYPE communication_read_commands_total counter\n"
        << "communication_read_commands_total{outcome=\"accepted\"} "
        << read_accepted_.load(std::memory_order_relaxed) << "\n"
        << "communication_read_commands_total{outcome=\"stale\"} "
        << read_stale_.load(std::memory_order_relaxed) << "\n"
        << "communication_read_commands_total{outcome=\"refused\"} "
        << read_refused_.load(std::memory_order_relaxed) << "\n"
        << "communication_read_commands_total{outcome=\"redelivered\"} "
        << read_redelivered_.load(std::memory_order_relaxed) << "\n"
        << "communication_read_commands_total{outcome=\"transient_error\"} "
        << read_transient_error_.load(std::memory_order_relaxed) << "\n"
        << "# HELP communication_presence_events_total EMQX presence events handled.\n"
        << "# TYPE communication_presence_events_total counter\n"
        << "communication_presence_events_total{event=\"connected\"} "
        << presence_connected_.load(std::memory_order_relaxed) << "\n"
        << "communication_presence_events_total{event=\"disconnected\"} "
        << presence_disconnected_.load(std::memory_order_relaxed) << "\n"
        << "# HELP communication_worker_rejected_total Tasks rejected because worker queue was saturated.\n"
        << "# TYPE communication_worker_rejected_total counter\n"
        << "communication_worker_rejected_total "
        << worker_rejected_.load(std::memory_order_relaxed) << "\n"
        << "# HELP communication_redis_errors_total Non-fatal Redis cache errors.\n"
        << "# TYPE communication_redis_errors_total counter\n"
        << "communication_redis_errors_total "
        << redis_error_.load(std::memory_order_relaxed) << "\n"
        << "# HELP communication_jwks_refresh_total Identity JWKS refresh attempts by outcome.\n"
        << "# TYPE communication_jwks_refresh_total counter\n"
        << "communication_jwks_refresh_total{outcome=\"success\"} "
        << jwks_refresh_success_.load(std::memory_order_relaxed) << "\n"
        << "communication_jwks_refresh_total{outcome=\"error\"} "
        << jwks_refresh_error_.load(std::memory_order_relaxed) << "\n"
        << "# HELP communication_mqtt_connected Current MQTT client connection state (1=up, 0=down).\n"
        << "# TYPE communication_mqtt_connected gauge\n"
        << "communication_mqtt_connected{role=\"broadcaster\"} "
        << mqtt_broadcaster_up_.load(std::memory_order_relaxed) << "\n"
        << "communication_mqtt_connected{role=\"consumer\"} "
        << mqtt_consumer_up_.load(std::memory_order_relaxed) << "\n";
    return out.str();
}

}  // namespace communication::adapters::observability
