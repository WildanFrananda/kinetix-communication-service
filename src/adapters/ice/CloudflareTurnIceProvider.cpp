#include "adapters/ice/CloudflareTurnIceProvider.hpp"

#include <cstdint>
#include <future>
#include <optional>
#include <utility>
#include <vector>

#include <drogon/HttpClient.h>
#include <json/json.h>
#include <trantor/utils/Logger.h>

namespace communication::adapters::ice {
namespace {

using domain::CommunicationError;

[[nodiscard]] std::optional<Json::Value> ParseJsonObject(std::string_view raw) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());

    Json::Value root;
    std::string errors;
    if (!reader->parse(raw.data(), raw.data() + raw.size(), &root, &errors) || !root.isObject()) {
        return std::nullopt;
    }
    return root;
}

[[nodiscard]] std::optional<domain::IceServer> ParseIceServerObject(const Json::Value& entry) {
    if (!entry.isObject() || !entry.isMember("urls")) {
        return std::nullopt;
    }

    domain::IceServer server;
    const auto& urls = entry["urls"];
    if (urls.isString()) {
        if (!urls.asString().empty()) {
            server.urls.push_back(urls.asString());
        }
    } else if (urls.isArray()) {
        for (const auto& item : urls) {
            if (item.isString() && !item.asString().empty()) {
                server.urls.push_back(item.asString());
            }
        }
    }

    if (server.urls.empty()) {
        return std::nullopt;
    }

    if (entry.isMember("username") && entry["username"].isString()) {
        server.username = entry["username"].asString();
    }
    if (entry.isMember("credential") && entry["credential"].isString()) {
        server.credential = entry["credential"].asString();
    }
    return server;
}

}  // namespace

CloudflareTurnIceProvider::CloudflareTurnIceProvider(
    Config config,
    std::shared_ptr<ports::IClock> clock,
    Fetcher fetcher
) : config_(std::move(config)), clock_(std::move(clock)), fetcher_(std::move(fetcher)) {
    if (!fetcher_) {
        http_loop_ = std::make_unique<trantor::EventLoopThread>("cloudflare-turn-http");
        http_loop_->run();
    }
}

CloudflareTurnIceProvider::~CloudflareTurnIceProvider() {
    if (http_loop_) {
        http_loop_->getLoop()->quit();
    }
}

std::expected<std::string, CommunicationError> CloudflareTurnIceProvider::PostGenerate(
    std::string_view path,
    std::string_view body
) {
    if (fetcher_) {
        return fetcher_(path, body);
    }

    auto client = drogon::HttpClient::newHttpClient(config_.api_base_url, http_loop_->getLoop());
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Post);
    req->setPath(std::string(path));
    req->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    req->addHeader("Authorization", "Bearer " + config_.api_token);
    req->setBody(std::string(body));

    auto promise = std::make_shared<std::promise<std::expected<std::string, CommunicationError>>>();
    auto future = promise->get_future();

    const double timeout_sec = static_cast<double>(config_.timeout.count()) / 1000.0;
    client->sendRequest(
        req,
        [promise](drogon::ReqResult result, const drogon::HttpResponsePtr& response) {
            if (result != drogon::ReqResult::Ok || !response) {
                promise->set_value(std::unexpected(CommunicationError::kDependencyUnavailable));
                return;
            }
            const auto code = response->getStatusCode();
            if (code != drogon::k200OK && code != drogon::k201Created) {
                LOG_WARN << "cloudflare turn api returned status " << static_cast<int>(code);
                promise->set_value(std::unexpected(CommunicationError::kDependencyUnavailable));
                return;
            }
            promise->set_value(std::string(response->getBody()));
        },
        timeout_sec
    );

    if (future.wait_for(config_.timeout + std::chrono::milliseconds(500)) !=
        std::future_status::ready) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    return future.get();
}

std::expected<domain::IceServerConfig, CommunicationError> CloudflareTurnIceProvider::Mint(
    const domain::PrincipalId&
) {
    if (config_.turn_key_id.empty() || config_.api_token.empty() || config_.ttl.count() <= 0) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    const std::string path =
        "/v1/turn/keys/" + config_.turn_key_id + "/credentials/generate-ice-servers";
    const std::string body = "{\"ttl\":" + std::to_string(config_.ttl.count()) + "}";

    const auto raw = PostGenerate(path, body);
    if (!raw) {
        return std::unexpected(raw.error());
    }

    const auto root = ParseJsonObject(*raw);
    if (!root || !root->isMember("iceServers")) {
        LOG_WARN << "cloudflare turn response did not contain iceServers";
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    std::vector<domain::IceServer> servers;
    const auto& ice_servers = (*root)["iceServers"];
    if (ice_servers.isArray()) {
        for (const auto& entry : ice_servers) {
            if (auto parsed = ParseIceServerObject(entry)) {
                servers.push_back(std::move(*parsed));
            }
        }
    } else if (ice_servers.isObject()) {
        if (auto parsed = ParseIceServerObject(ice_servers)) {
            servers.push_back(std::move(*parsed));
        }
    }

    if (servers.empty()) {
        LOG_WARN << "cloudflare turn response contained no usable ice servers";
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    const auto now = clock_->Now();
    return domain::IceServerConfig{
        .servers = std::move(servers),
        .policy = config_.policy,
        .expires_at = now + config_.ttl,
        .ttl_seconds = static_cast<std::int32_t>(config_.ttl.count()),
    };
}

}  // namespace communication::adapters::ice
