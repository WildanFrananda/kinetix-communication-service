#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace communication::adapters::observability {

class Metrics {
  public:
    void IncOutboxAccepted() noexcept {
        outbox_accepted_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncOutboxDuplicate() noexcept {
        outbox_duplicate_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncOutboxRefused() noexcept {
        outbox_refused_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncOutboxRedelivered() noexcept {
        outbox_redelivered_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncOutboxTransientError() noexcept {
        outbox_transient_error_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncReadAccepted() noexcept {
        read_accepted_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncReadStale() noexcept {
        read_stale_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncReadRefused() noexcept {
        read_refused_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncReadRedelivered() noexcept {
        read_redelivered_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncReadTransientError() noexcept {
        read_transient_error_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncCallAccepted() noexcept {
        call_accepted_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncCallDuplicate() noexcept {
        call_duplicate_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncCallRefused() noexcept {
        call_refused_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncCallRedelivered() noexcept {
        call_redelivered_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncCallTransientError() noexcept {
        call_transient_error_.fetch_add(1, std::memory_order_relaxed);
    }

    void AddCallsSwept(std::uint64_t count) noexcept {
        calls_swept_.fetch_add(count, std::memory_order_relaxed);
    }

    void IncPresenceConnected() noexcept {
        presence_connected_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncPresenceDisconnected() noexcept {
        presence_disconnected_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncWorkerRejected() noexcept {
        worker_rejected_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncRedisError() noexcept {
        redis_error_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncJwksRefreshSuccess() noexcept {
        jwks_refresh_success_.fetch_add(1, std::memory_order_relaxed);
    }

    void IncJwksRefreshError() noexcept {
        jwks_refresh_error_.fetch_add(1, std::memory_order_relaxed);
    }

    void SetMqttBroadcasterUp(bool up) noexcept {
        mqtt_broadcaster_up_.store(up ? 1 : 0, std::memory_order_relaxed);
    }

    void SetMqttConsumerUp(bool up) noexcept {
        mqtt_consumer_up_.store(up ? 1 : 0, std::memory_order_relaxed);
    }

    [[nodiscard]] std::string RenderPrometheus() const;

  private:
    std::atomic<std::uint64_t> outbox_accepted_{0};
    std::atomic<std::uint64_t> outbox_duplicate_{0};
    std::atomic<std::uint64_t> outbox_refused_{0};
    std::atomic<std::uint64_t> outbox_redelivered_{0};
    std::atomic<std::uint64_t> outbox_transient_error_{0};
    std::atomic<std::uint64_t> read_accepted_{0};
    std::atomic<std::uint64_t> read_stale_{0};
    std::atomic<std::uint64_t> read_refused_{0};
    std::atomic<std::uint64_t> read_redelivered_{0};
    std::atomic<std::uint64_t> read_transient_error_{0};
    std::atomic<std::uint64_t> call_accepted_{0};
    std::atomic<std::uint64_t> call_duplicate_{0};
    std::atomic<std::uint64_t> call_refused_{0};
    std::atomic<std::uint64_t> call_redelivered_{0};
    std::atomic<std::uint64_t> call_transient_error_{0};
    std::atomic<std::uint64_t> calls_swept_{0};
    std::atomic<std::uint64_t> presence_connected_{0};
    std::atomic<std::uint64_t> presence_disconnected_{0};
    std::atomic<std::uint64_t> worker_rejected_{0};
    std::atomic<std::uint64_t> redis_error_{0};
    std::atomic<std::uint64_t> jwks_refresh_success_{0};
    std::atomic<std::uint64_t> jwks_refresh_error_{0};
    std::atomic<std::uint64_t> mqtt_broadcaster_up_{0};
    std::atomic<std::uint64_t> mqtt_consumer_up_{0};
};

}  // namespace communication::adapters::observability
