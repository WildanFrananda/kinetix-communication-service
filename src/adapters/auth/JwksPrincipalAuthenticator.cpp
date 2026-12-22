#include "adapters/auth/JwksPrincipalAuthenticator.hpp"

#include <cstdint>
#include <future>
#include <mutex>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

#include <drogon/HttpClient.h>
#include <json/json.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/param_build.h>
#include <trantor/utils/Logger.h>

namespace communication::adapters::auth {
namespace {

using domain::CommunicationError;
using domain::PrincipalId;

[[nodiscard]] std::optional<std::vector<std::uint8_t>> Base64UrlDecode(std::string_view input) {
    if (input.empty() || (input.size() % 4 == 1)) {
        return std::nullopt;
    }

    auto value_of = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a' + 26;
        }
        if (c >= '0' && c <= '9') {
            return c - '0' + 52;
        }
        if (c == '-') {
            return 62;
        }
        if (c == '_') {
            return 63;
        }
        return -1;
    };

    std::vector<std::uint8_t> out;
    out.reserve((input.size() * 3) / 4);

    std::uint32_t buffer = 0;
    int bits = 0;
    for (char c : input) {
        if (c == '=') {
            return std::nullopt;
        }
        const int v = value_of(c);
        if (v < 0) {
            return std::nullopt;
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((buffer >> bits) & 0xFFU));
        }
    }

    if (bits > 0 && ((buffer & ((1U << bits) - 1U)) != 0)) {
        return std::nullopt;
    }

    return out;
}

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

[[nodiscard]] std::shared_ptr<EVP_PKEY> BuildRsaPublicKey(
    const std::vector<std::uint8_t>& modulus,
    const std::vector<std::uint8_t>& exponent
) {
    if (modulus.empty() || exponent.empty()) {
        return nullptr;
    }

    std::unique_ptr<BIGNUM, decltype(&BN_free)> n(
        BN_bin2bn(modulus.data(), static_cast<int>(modulus.size()), nullptr),
        &BN_free
    );
    std::unique_ptr<BIGNUM, decltype(&BN_free)> e(
        BN_bin2bn(exponent.data(), static_cast<int>(exponent.size()), nullptr),
        &BN_free
    );
    if (!n || !e) {
        return nullptr;
    }

    std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> bld(
        OSSL_PARAM_BLD_new(),
        &OSSL_PARAM_BLD_free
    );
    if (!bld) {
        return nullptr;
    }

    if (OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) != 1 ||
        OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) != 1) {
        return nullptr;
    }

    std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(
        OSSL_PARAM_BLD_to_param(bld.get()),
        &OSSL_PARAM_free
    );
    if (!params) {
        return nullptr;
    }

    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
        EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr),
        &EVP_PKEY_CTX_free
    );
    if (!ctx || EVP_PKEY_fromdata_init(ctx.get()) <= 0) {
        return nullptr;
    }

    EVP_PKEY* raw_key = nullptr;
    if (EVP_PKEY_fromdata(ctx.get(), &raw_key, EVP_PKEY_PUBLIC_KEY, params.get()) <= 0 ||
        raw_key == nullptr) {
        return nullptr;
    }

    return std::shared_ptr<EVP_PKEY>(raw_key, &EVP_PKEY_free);
}

[[nodiscard]] bool VerifyRs256Signature(
    EVP_PKEY* key,
    std::string_view signing_input,
    const std::vector<std::uint8_t>& signature
) {
    if (key == nullptr || signature.empty()) {
        return false;
    }

    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(
        EVP_MD_CTX_new(),
        &EVP_MD_CTX_free
    );
    if (!ctx) {
        return false;
    }

    if (EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key) != 1) {
        return false;
    }
    if (EVP_DigestVerifyUpdate(ctx.get(), signing_input.data(), signing_input.size()) != 1) {
        return false;
    }

    return EVP_DigestVerifyFinal(ctx.get(), signature.data(), signature.size()) == 1;
}

[[nodiscard]] std::optional<std::int64_t> ReadNumericDate(
    const Json::Value& claims,
    const char* name
) {
    if (!claims.isMember(name)) {
        return std::nullopt;
    }
    const auto& value = claims[name];
    if (value.isInt64()) {
        return value.asInt64();
    }
    if (value.isUInt64()) {
        return static_cast<std::int64_t>(value.asUInt64());
    }
    if (value.isDouble()) {
        return static_cast<std::int64_t>(value.asDouble());
    }
    return std::nullopt;
}

[[nodiscard]] bool AudienceMatches(const Json::Value& claims, const std::string& expected) {
    if (!claims.isMember("aud")) {
        return false;
    }
    const auto& aud = claims["aud"];
    if (aud.isString()) {
        return aud.asString() == expected;
    }
    if (aud.isArray()) {
        for (const auto& entry : aud) {
            if (entry.isString() && entry.asString() == expected) {
                return true;
            }
        }
    }
    return false;
}

void SplitUrl(const std::string& url, std::string& origin, std::string& path) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string::npos) {
        origin = url;
        path = "/";
        return;
    }
    const auto path_start = url.find('/', scheme_end + 3);
    if (path_start == std::string::npos) {
        origin = url;
        path = "/";
        return;
    }
    origin = url.substr(0, path_start);
    path = url.substr(path_start);
}

}  // namespace

JwksPrincipalAuthenticator::JwksPrincipalAuthenticator(
    Config config,
    std::shared_ptr<ports::IClock> clock,
    std::shared_ptr<observability::Metrics> metrics,
    Fetcher fetcher
) : config_(std::move(config)),
    clock_(std::move(clock)),
    metrics_(std::move(metrics)),
    fetcher_(std::move(fetcher)) {
    SplitUrl(config_.jwks_url, origin_, path_);
    if (!fetcher_) {
        http_loop_ = std::make_unique<trantor::EventLoopThread>("jwks-http");
        http_loop_->run();
    }
}

JwksPrincipalAuthenticator::~JwksPrincipalAuthenticator() {
    stopping_.store(true, std::memory_order_release);
    bg_cv_.notify_all();
    if (background_refresh_.joinable()) {
        background_refresh_.join();
    }
    if (http_loop_) {
        http_loop_->getLoop()->quit();
    }
}

bool JwksPrincipalAuthenticator::WarmUp() {
    return RefreshKeys(true).has_value();
}

void JwksPrincipalAuthenticator::StartBackgroundRefresh() {
    if (background_refresh_.joinable()) {
        return;
    }
    background_refresh_ = std::thread([this] {
        const auto retry_wait =
            config_.min_forced_refresh_gap > std::chrono::seconds(0)
                ? config_.min_forced_refresh_gap
                : std::chrono::seconds(5);
        const auto steady_wait =
            config_.refresh_interval > std::chrono::seconds(2)
                ? config_.refresh_interval / 2
                : std::chrono::seconds(1);

        std::unique_lock lock(bg_mutex_);
        while (!stopping_.load(std::memory_order_acquire)) {
            const auto delay = IsReady() ? steady_wait : retry_wait;
            if (bg_cv_.wait_for(lock, delay, [this] {
                    return stopping_.load(std::memory_order_acquire);
                })) {
                break;
            }
            lock.unlock();
            static_cast<void>(RefreshKeys(false));
            lock.lock();
        }
    });
}

bool JwksPrincipalAuthenticator::IsReady() const noexcept {
    std::shared_lock lock(mutex_);
    return loaded_once_ && !keys_.empty();
}

std::expected<std::string, CommunicationError> JwksPrincipalAuthenticator::FetchOverHttp() {
    if (fetcher_) {
        return fetcher_();
    }

    auto client = drogon::HttpClient::newHttpClient(origin_, http_loop_->getLoop());
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Get);
    req->setPath(path_);

    auto promise = std::make_shared<std::promise<std::expected<std::string, CommunicationError>>>();
    auto future = promise->get_future();

    const double timeout_sec = static_cast<double>(config_.fetch_timeout.count()) / 1000.0;
    client->sendRequest(
        req,
        [promise](drogon::ReqResult result, const drogon::HttpResponsePtr& response) {
            if (result != drogon::ReqResult::Ok || !response ||
                response->getStatusCode() != drogon::k200OK) {
                promise->set_value(std::unexpected(CommunicationError::kDependencyUnavailable));
                return;
            }
            promise->set_value(std::string(response->getBody()));
        },
        timeout_sec
    );

    if (future.wait_for(config_.fetch_timeout + std::chrono::milliseconds(500)) !=
        std::future_status::ready) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    return future.get();
}

std::expected<JwksPrincipalAuthenticator::KeyMap, CommunicationError>
JwksPrincipalAuthenticator::ParseJwks(std::string_view json) {
    const auto root = ParseJsonObject(json);
    if (!root || !root->isMember("keys") || !(*root)["keys"].isArray()) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    KeyMap parsed;
    for (const auto& entry : (*root)["keys"]) {
        if (!entry.isObject()) {
            continue;
        }
        if (!entry.isMember("kty") || !entry["kty"].isString() ||
            entry["kty"].asString() != "RSA") {
            continue;
        }
        if (entry.isMember("use") && entry["use"].isString() && entry["use"].asString() != "sig") {
            continue;
        }
        if (entry.isMember("alg") && entry["alg"].isString() &&
            entry["alg"].asString() != "RS256") {
            continue;
        }
        if (!entry.isMember("kid") || !entry["kid"].isString() || !entry.isMember("n") ||
            !entry["n"].isString() || !entry.isMember("e") || !entry["e"].isString()) {
            continue;
        }

        const std::string kid = entry["kid"].asString();
        const auto n = Base64UrlDecode(entry["n"].asString());
        const auto e = Base64UrlDecode(entry["e"].asString());
        if (kid.empty() || !n || !e) {
            continue;
        }

        auto pkey = BuildRsaPublicKey(*n, *e);
        if (pkey) {
            parsed.emplace(kid, std::move(pkey));
        }
    }

    if (parsed.empty()) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    return parsed;
}

std::expected<void, CommunicationError> JwksPrincipalAuthenticator::RefreshKeys(bool forced) {
    const auto now = clock_->Now();
    {
        std::shared_lock lock(mutex_);
        if (!forced && loaded_once_) {
            if ((now - last_refresh_) < config_.refresh_interval) {
                return {};
            }
            if (last_refresh_failed_ && now < next_retry_after_) {
                return std::unexpected(CommunicationError::kDependencyUnavailable);
            }
        }
        if (forced && loaded_once_ &&
            (now - last_forced_attempt_) < config_.min_forced_refresh_gap) {
            if (last_refresh_failed_) {
                return std::unexpected(CommunicationError::kDependencyUnavailable);
            }
            return {};
        }
    }

    auto raw = FetchOverHttp();
    if (!raw) {
        if (metrics_) {
            metrics_->IncJwksRefreshError();
        }
        LOG_ERROR << "failed to fetch JWKS from " << config_.jwks_url;
        std::unique_lock lock(mutex_);
        last_refresh_failed_ = true;
        last_forced_attempt_ = now;
        next_retry_after_ = now + config_.min_forced_refresh_gap;
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    auto parsed = ParseJwks(*raw);
    if (!parsed) {
        if (metrics_) {
            metrics_->IncJwksRefreshError();
        }
        LOG_ERROR << "JWKS from " << config_.jwks_url << " contained no usable RS256 keys";
        std::unique_lock lock(mutex_);
        last_refresh_failed_ = true;
        last_forced_attempt_ = now;
        next_retry_after_ = now + config_.min_forced_refresh_gap;
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    {
        std::unique_lock lock(mutex_);
        keys_ = std::move(*parsed);
        loaded_once_ = true;
        last_refresh_failed_ = false;
        last_refresh_ = now;
        last_forced_attempt_ = now;
        next_retry_after_ = {};
    }
    if (metrics_) {
        metrics_->IncJwksRefreshSuccess();
    }
    return {};
}

std::expected<JwksPrincipalAuthenticator::KeyPtr, CommunicationError>
JwksPrincipalAuthenticator::ResolveKey(const std::string& kid) {
    const auto now = clock_->Now();
    bool needs_scheduled_refresh = false;
    {
        std::shared_lock lock(mutex_);
        if (!loaded_once_) {
            needs_scheduled_refresh = true;
        } else if ((now - last_refresh_) >= config_.refresh_interval) {
            if (last_refresh_failed_ && now < next_retry_after_) {
                if (const auto it = keys_.find(kid); it != keys_.end()) {
                    return it->second;
                }
                return std::unexpected(CommunicationError::kDependencyUnavailable);
            }
            needs_scheduled_refresh = true;
        } else if (const auto it = keys_.find(kid); it != keys_.end()) {
            return it->second;
        }
    }

    if (needs_scheduled_refresh) {
        const auto refreshed = RefreshKeys(false);
        std::shared_lock lock(mutex_);
        if (!loaded_once_) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
        if (const auto it = keys_.find(kid); it != keys_.end()) {
            return it->second;
        }
        if (!refreshed) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
    }

    const auto forced = RefreshKeys(true);
    std::shared_lock lock(mutex_);
    if (const auto it = keys_.find(kid); it != keys_.end()) {
        return it->second;
    }
    if (!forced) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    return std::unexpected(CommunicationError::kNotAuthenticated);
}

std::expected<PrincipalId, CommunicationError> JwksPrincipalAuthenticator::Authenticate(
    std::string_view credential
) {
    if (credential.empty()) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    const auto first_dot = credential.find('.');
    if (first_dot == std::string_view::npos) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    const auto second_dot = credential.find('.', first_dot + 1);
    if (second_dot == std::string_view::npos ||
        credential.find('.', second_dot + 1) != std::string_view::npos) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    const auto header_b64 = credential.substr(0, first_dot);
    const auto payload_b64 = credential.substr(first_dot + 1, second_dot - first_dot - 1);
    const auto sig_b64 = credential.substr(second_dot + 1);

    const auto header_bytes = Base64UrlDecode(header_b64);
    const auto payload_bytes = Base64UrlDecode(payload_b64);
    const auto sig_bytes = Base64UrlDecode(sig_b64);
    if (!header_bytes || !payload_bytes || !sig_bytes) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    const auto header = ParseJsonObject(
        std::string_view(reinterpret_cast<const char*>(header_bytes->data()), header_bytes->size())
    );
    const auto claims = ParseJsonObject(
        std::string_view(reinterpret_cast<const char*>(payload_bytes->data()), payload_bytes->size())
    );
    if (!header || !claims) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    if (!header->isMember("alg") || !(*header)["alg"].isString() ||
        (*header)["alg"].asString() != "RS256") {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    if (!header->isMember("kid") || !(*header)["kid"].isString() ||
        (*header)["kid"].asString().empty()) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    const auto key = ResolveKey((*header)["kid"].asString());
    if (!key) {
        return std::unexpected(key.error());
    }

    const std::string_view signing_input = credential.substr(0, second_dot);
    if (!VerifyRs256Signature(key->get(), signing_input, *sig_bytes)) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    if (!claims->isMember("iss") || !(*claims)["iss"].isString() ||
        (*claims)["iss"].asString() != config_.issuer) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    if (!AudienceMatches(*claims, config_.audience)) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    if (!claims->isMember("token_use") || !(*claims)["token_use"].isString() ||
        (*claims)["token_use"].asString() != "access") {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    const auto exp = ReadNumericDate(*claims, "exp");
    if (!exp) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    const auto now_epoch = std::chrono::duration_cast<std::chrono::seconds>(
                               clock_->Now().time_since_epoch()
                           )
                               .count();
    if (now_epoch >= *exp) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    if (const auto nbf = ReadNumericDate(*claims, "nbf"); nbf && now_epoch < *nbf) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    if (!claims->isMember("sub") || !(*claims)["sub"].isString()) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }

    const auto principal = PrincipalId::From((*claims)["sub"].asString());
    if (!principal) {
        return std::unexpected(CommunicationError::kNotAuthenticated);
    }
    return *principal;
}

}  // namespace communication::adapters::auth
