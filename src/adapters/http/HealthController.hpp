#pragma once

#include <functional>
#include <memory>

#include <drogon/HttpController.h>

#include "adapters/http/RequestWorkers.hpp"
#include "adapters/observability/Metrics.hpp"

namespace communication::adapters::http {

struct ReadinessSnapshot {
    bool postgres{false};
    bool jwks{false};
    bool mqtt_broadcaster{false};
    bool mqtt_consumer{false};
    bool redis{false};

    [[nodiscard]] bool IsReady() const noexcept {
        return postgres && jwks && mqtt_broadcaster && mqtt_consumer;
    }
};

class HealthController : public drogon::HttpController<HealthController, false> {
  public:
    using ReadinessProbe = std::function<ReadinessSnapshot()>;

    HealthController(
        ReadinessProbe readiness_probe,
        std::shared_ptr<observability::Metrics> metrics,
        std::shared_ptr<RequestWorkers> workers
    );

    METHOD_LIST_BEGIN
    ADD_METHOD_TO(HealthController::Liveness, "/health", drogon::Get);
    ADD_METHOD_TO(HealthController::Readiness, "/health/ready", drogon::Get);
    ADD_METHOD_TO(HealthController::MetricsEndpoint, "/metrics", drogon::Get);
    METHOD_LIST_END

    void Liveness(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& respond
    );

    void Readiness(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& respond
    );

    void MetricsEndpoint(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& respond
    );

  private:
    ReadinessProbe readiness_probe_;
    std::shared_ptr<observability::Metrics> metrics_;
    std::shared_ptr<RequestWorkers> workers_;
};

}  // namespace communication::adapters::http
