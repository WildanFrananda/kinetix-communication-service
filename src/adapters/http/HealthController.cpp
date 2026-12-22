#include "adapters/http/HealthController.hpp"

#include <utility>

#include <json/json.h>

namespace communication::adapters::http {

HealthController::HealthController(
    ReadinessProbe readiness_probe,
    std::shared_ptr<observability::Metrics> metrics,
    std::shared_ptr<RequestWorkers> workers
) : readiness_probe_(std::move(readiness_probe)),
    metrics_(std::move(metrics)),
    workers_(std::move(workers)) {}

void HealthController::Liveness(
    const drogon::HttpRequestPtr&,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond
) {
    Json::Value body;
    body["status"] = "ok";
    auto response = drogon::HttpResponse::newHttpJsonResponse(body);
    response->setStatusCode(drogon::k200OK);
    respond(response);
}

void HealthController::Readiness(
    const drogon::HttpRequestPtr&,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond
) {
    if (!workers_->Submit([this, respond = std::move(respond)] {
            const auto snapshot = readiness_probe_();
            Json::Value checks;
            checks["postgres"] = snapshot.postgres;
            checks["jwks"] = snapshot.jwks;
            checks["mqtt_broadcaster"] = snapshot.mqtt_broadcaster;
            checks["mqtt_consumer"] = snapshot.mqtt_consumer;
            checks["redis"] = snapshot.redis;

            Json::Value body;
            body["status"] = snapshot.IsReady() ? "ready" : "not_ready";
            body["checks"] = checks;

            auto response = drogon::HttpResponse::newHttpJsonResponse(body);
            response->setStatusCode(
                snapshot.IsReady() ? drogon::k200OK : drogon::k503ServiceUnavailable
            );
            respond(response);
        })) {
        Json::Value body;
        body["status"] = "not_ready";
        auto response = drogon::HttpResponse::newHttpJsonResponse(body);
        response->setStatusCode(drogon::k503ServiceUnavailable);
        respond(response);
    }
}

void HealthController::MetricsEndpoint(
    const drogon::HttpRequestPtr&,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond
) {
    auto response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k200OK);
    response->setContentTypeString("text/plain; version=0.0.4; charset=utf-8");
    response->setBody(metrics_->RenderPrometheus());
    respond(response);
}

}  // namespace communication::adapters::http
