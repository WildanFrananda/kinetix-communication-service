#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"

#include <charconv>
#include <utility>

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <json/json.h>
#include <trantor/utils/Logger.h>

namespace communication::adapters::cache {
namespace {

using domain::CommunicationError;

[[nodiscard]] std::string PresenceKey(const domain::PrincipalId& principal) {
    return "communication:presence:" + principal.Value();
}

[[nodiscard]] std::string PresenceSessionsKey(const domain::PrincipalId& principal) {
    return "communication:presence:sessions:" + principal.Value();
}

[[nodiscard]] std::string UnreadKey(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation
) {
    return "communication:unread:" + principal.Value() + ":" + conversation.Value();
}

[[nodiscard]] std::string UnreadMetaKey(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation
) {
    return "communication:unread_meta:" + principal.Value() + ":" + conversation.Value();
}

[[nodiscard]] std::string ActiveCallKey(const domain::PrincipalId& principal) {
    return "communication:call:active:" + principal.Value();
}

[[nodiscard]] std::string CallRateKey(const domain::PrincipalId& caller) {
    return "communication:call:rate:" + caller.Value();
}

[[nodiscard]] std::string CallOfferKey(const domain::CallId& call_id) {
    return "communication:call:offer:" + call_id.Value();
}

[[nodiscard]] std::string CallIceKey(const domain::CallId& call_id) {
    return "communication:call:ice:" + call_id.Value();
}

constexpr const char* kLuaAcquireCallLock =
    "local call_id = ARGV[1] "
    "local ttl = tonumber(ARGV[2]) "
    "local c1 = redis.call('GET', KEYS[1]) "
    "local c2 = redis.call('GET', KEYS[2]) "
    "if (c1 and c1 ~= call_id) or (c2 and c2 ~= call_id) then "
    "  return 0 "
    "end "
    "redis.call('SET', KEYS[1], call_id, 'EX', ttl) "
    "redis.call('SET', KEYS[2], call_id, 'EX', ttl) "
    "return 1";

constexpr const char* kLuaReleaseCallLock =
    "local call_id = ARGV[1] "
    "if redis.call('GET', KEYS[1]) == call_id then "
    "  redis.call('DEL', KEYS[1]) "
    "end "
    "if redis.call('GET', KEYS[2]) == call_id then "
    "  redis.call('DEL', KEYS[2]) "
    "end "
    "return 1";

constexpr const char* kLuaStartCallRate =
    "local max_calls = tonumber(ARGV[1]) "
    "local window = tonumber(ARGV[2]) "
    "local count = redis.call('INCR', KEYS[1]) "
    "if count == 1 then "
    "  redis.call('EXPIRE', KEYS[1], window) "
    "end "
    "if count > max_calls then "
    "  return 0 "
    "end "
    "return 1";

constexpr const char* kLuaAppendIceCandidate =
    "local max_len = tonumber(ARGV[2]) "
    "local ttl = tonumber(ARGV[3]) "
    "if redis.call('LLEN', KEYS[1]) < max_len then "
    "  redis.call('RPUSH', KEYS[1], ARGV[1]) "
    "end "
    "redis.call('EXPIRE', KEYS[1], ttl) "
    "return 1";

[[nodiscard]] std::string SerializeIceCandidate(const domain::IceCandidateData& candidate) {
    Json::Value obj(Json::objectValue);
    obj["candidate"] = candidate.candidate;
    obj["sdpMid"] = candidate.sdp_mid;
    obj["sdpMLineIndex"] = candidate.sdp_mline_index;
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, obj);
}

[[nodiscard]] std::optional<domain::IceCandidateData> DeserializeIceCandidate(
    std::string_view raw
) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());

    Json::Value obj;
    std::string errors;
    if (!reader->parse(raw.data(), raw.data() + raw.size(), &obj, &errors) || !obj.isObject()) {
        return std::nullopt;
    }
    if (!obj.isMember("candidate") || !obj["candidate"].isString() ||
        !obj.isMember("sdpMid") || !obj["sdpMid"].isString() ||
        !obj.isMember("sdpMLineIndex") || !obj["sdpMLineIndex"].isInt()) {
        return std::nullopt;
    }
    return domain::IceCandidateData::From(
        obj["candidate"].asString(),
        obj["sdpMid"].asString(),
        obj["sdpMLineIndex"].asInt()
    );
}

constexpr const char* kLuaConnect =
    "local ttl = tonumber(ARGV[2]) "
    "redis.call('SADD', KEYS[1], ARGV[1]) "
    "redis.call('EXPIRE', KEYS[1], ttl) "
    "redis.call('SET', KEYS[2], '1', 'EX', ttl) "
    "return 1";

constexpr const char* kLuaDisconnect =
    "local ttl = tonumber(ARGV[2]) "
    "redis.call('SREM', KEYS[1], ARGV[1]) "
    "if redis.call('SCARD', KEYS[1]) == 0 then "
    "  redis.call('DEL', KEYS[2]) "
    "else "
    "  redis.call('EXPIRE', KEYS[1], ttl) "
    "end "
    "return 1";

constexpr const char* kLuaTouchPresence =
    "local ttl = tonumber(ARGV[1]) "
    "redis.call('SET', KEYS[2], '1', 'EX', ttl) "
    "if redis.call('EXISTS', KEYS[1]) == 1 then "
    "  redis.call('EXPIRE', KEYS[1], ttl) "
    "end "
    "return 1";

constexpr const char* kLuaRefreshSession =
    "local ttl = tonumber(ARGV[2]) "
    "if redis.call('SISMEMBER', KEYS[1], ARGV[1]) == 1 then "
    "  redis.call('EXPIRE', KEYS[1], ttl) "
    "  redis.call('SET', KEYS[2], '1', 'EX', ttl) "
    "  return 1 "
    "end "
    "return 0";

constexpr const char* kLuaIncrementUnread =
    "local msg_ms = tonumber(ARGV[1]) "
    "local ttl = tonumber(ARGV[2]) "
    "local read_ms = tonumber(redis.call('HGET', KEYS[2], 'read_ms') or '0') "
    "if msg_ms > 0 and read_ms > 0 and msg_ms <= read_ms then "
    "  return tonumber(redis.call('GET', KEYS[1]) or '0') "
    "end "
    "local count = redis.call('INCR', KEYS[1]) "
    "redis.call('EXPIRE', KEYS[1], ttl) "
    "local max_ms = tonumber(redis.call('HGET', KEYS[2], 'max_msg_ms') or '0') "
    "if msg_ms > max_ms then "
    "  redis.call('HSET', KEYS[2], 'max_msg_ms', tostring(msg_ms)) "
    "end "
    "redis.call('EXPIRE', KEYS[2], ttl) "
    "return count";

constexpr const char* kLuaSetUnread =
    "local count = ARGV[1] "
    "local wm = tonumber(ARGV[2]) "
    "local ttl = tonumber(ARGV[3]) "
    "local cur_read = tonumber(redis.call('HGET', KEYS[2], 'read_ms') or '0') "
    "local cur_max = tonumber(redis.call('HGET', KEYS[2], 'max_msg_ms') or '0') "
    "if wm == 0 then "
    "  redis.call('DEL', KEYS[2]) "
    "elseif wm < cur_read or wm < cur_max then "
    "  return 0 "
    "else "
    "  redis.call('HSET', KEYS[2], 'read_ms', tostring(wm)) "
    "  redis.call('EXPIRE', KEYS[2], ttl) "
    "end "
    "redis.call('SET', KEYS[1], count, 'EX', ttl) "
    "return 1";

[[nodiscard]] std::string EncodeRespCommand(const std::vector<std::string>& args) {
    std::string out = "*" + std::to_string(args.size()) + "\r\n";
    for (const auto& arg : args) {
        out += "$";
        out += std::to_string(arg.size());
        out += "\r\n";
        out += arg;
        out += "\r\n";
    }
    return out;
}

template <typename Fn>
[[nodiscard]] bool RunWithTimeout(
    boost::asio::io_context& io,
    std::chrono::milliseconds timeout,
    Fn&& start_op,
    std::function<void()> cancel_fn
) {
    io.restart();
    boost::asio::steady_timer timer(io, timeout);
    bool completed = false;
    bool succeeded = false;

    timer.async_wait([&](const boost::system::error_code& ec) {
        if (!ec && !completed) {
            cancel_fn();
        }
    });

    start_op([&](bool ok) {
        completed = true;
        succeeded = ok;
        timer.cancel();
    });

    io.run();
    return succeeded;
}

}  // namespace

std::expected<RedisEndpoint, std::string> ParseRedisUrl(std::string_view url) {
    RedisEndpoint ep;
    if (url.starts_with("rediss://")) {
        ep.use_tls = true;
        url.remove_prefix(9);
    } else if (url.starts_with("redis://")) {
        ep.use_tls = false;
        url.remove_prefix(8);
    } else {
        return std::unexpected("COMMUNICATION_REDIS_URL must start with redis:// or rediss://");
    }

    if (const auto slash = url.find('/'); slash != std::string_view::npos) {
        const auto db_str = url.substr(slash + 1);
        url = url.substr(0, slash);
        if (!db_str.empty()) {
            int parsed = 0;
            const auto [ptr, ec] =
                std::from_chars(db_str.data(), db_str.data() + db_str.size(), parsed);
            if (ec != std::errc{} || ptr != db_str.data() + db_str.size() || parsed < 0) {
                return std::unexpected("COMMUNICATION_REDIS_URL has an invalid database index");
            }
            ep.db = parsed;
        }
    }

    if (const auto at = url.find('@'); at != std::string_view::npos) {
        const auto auth = url.substr(0, at);
        url = url.substr(at + 1);
        if (const auto colon = auth.find(':'); colon != std::string_view::npos) {
            ep.username = std::string(auth.substr(0, colon));
            ep.password = std::string(auth.substr(colon + 1));
        } else {
            ep.password = std::string(auth);
        }
    }

    if (const auto colon = url.rfind(':'); colon != std::string_view::npos) {
        ep.host = std::string(url.substr(0, colon));
        const auto port_str = url.substr(colon + 1);
        int parsed = 0;
        const auto [ptr, ec] =
            std::from_chars(port_str.data(), port_str.data() + port_str.size(), parsed);
        if (ec != std::errc{} || ptr != port_str.data() + port_str.size() || parsed < 1 ||
            parsed > 65535) {
            return std::unexpected("COMMUNICATION_REDIS_URL has an invalid port");
        }
        ep.port = static_cast<std::uint16_t>(parsed);
    } else {
        ep.host = std::string(url);
        ep.port = 6379;
    }

    if (ep.host.empty()) {
        return std::unexpected("COMMUNICATION_REDIS_URL is missing a host");
    }
    return ep;
}

RedisPresenceAndUnreadStore::RedisPresenceAndUnreadStore(
    Config config,
    std::shared_ptr<observability::Metrics> metrics
) : config_(std::move(config)),
    metrics_(std::move(metrics)),
    ssl_ctx_(boost::asio::ssl::context::tlsv12_client) {
    if (config_.endpoint.use_tls && !config_.ca_cert_path.empty()) {
        ssl_ctx_.load_verify_file(config_.ca_cert_path);
        ssl_ctx_.set_verify_mode(boost::asio::ssl::verify_peer);
        ssl_ctx_.set_verify_callback(
            boost::asio::ssl::host_name_verification(config_.endpoint.host)
        );
    }
}

RedisPresenceAndUnreadStore::~RedisPresenceAndUnreadStore() {
    stopping_.store(true, std::memory_order_release);
    refresh_cv_.notify_all();
    if (refresher_.joinable()) {
        refresher_.join();
    }
    std::lock_guard lock(mutex_);
    CloseLocked();
}

void RedisPresenceAndUnreadStore::StartPresenceRefresher() {
    if (refresher_.joinable()) {
        return;
    }
    refresher_ = std::thread([this] {
        const auto interval = config_.presence_ttl > std::chrono::seconds(2)
                                  ? config_.presence_ttl / 2
                                  : std::chrono::seconds(1);
        std::unique_lock lock(sessions_mutex_);
        while (!stopping_.load(std::memory_order_acquire)) {
            if (refresh_cv_.wait_for(lock, interval, [this] {
                    return stopping_.load(std::memory_order_acquire);
                })) {
                break;
            }
            lock.unlock();
            RefreshActiveSessions();
            lock.lock();
        }
    });
}

void RedisPresenceAndUnreadStore::RefreshActiveSessions() {
    std::vector<std::pair<std::string, std::string>> snapshot;
    {
        std::lock_guard lock(sessions_mutex_);
        snapshot.assign(active_sessions_.begin(), active_sessions_.end());
    }
    const auto ttl = std::to_string(config_.presence_ttl.count());
    for (const auto& [principal_str, client_id] : snapshot) {
        if (stopping_.load(std::memory_order_acquire)) {
            return;
        }
        const auto reply = Execute(
            {
                "EVAL",
                kLuaRefreshSession,
                "2",
                "communication:presence:sessions:" + principal_str,
                "communication:presence:" + principal_str,
                client_id,
                ttl,
            },
            true
        );
        if (reply && reply->integer == 0) {
            std::lock_guard lock(sessions_mutex_);
            active_sessions_.erase({principal_str, client_id});
        }
    }
}

void RedisPresenceAndUnreadStore::CloseLocked() noexcept {
    connected_ = false;
    read_buffer_.clear();
    boost::system::error_code ignored;
    if (tls_socket_) {
        tls_socket_->lowest_layer().close(ignored);
        tls_socket_.reset();
    }
    if (plain_socket_) {
        plain_socket_->close(ignored);
        plain_socket_.reset();
    }
}

bool RedisPresenceAndUnreadStore::EnsureConnectedLocked() {
    if (connected_) {
        return true;
    }

    CloseLocked();

    boost::asio::ip::tcp::resolver resolver(io_);
    boost::system::error_code resolve_ec;
    const auto endpoints =
        resolver.resolve(config_.endpoint.host, std::to_string(config_.endpoint.port), resolve_ec);
    if (resolve_ec) {
        return false;
    }

    if (config_.endpoint.use_tls) {
        tls_socket_ =
            std::make_unique<boost::asio::ssl::stream<boost::asio::ip::tcp::socket>>(io_, ssl_ctx_);
        const bool ok = RunWithTimeout(
            io_,
            config_.timeout,
            [&](auto finish) {
                boost::asio::async_connect(
                    tls_socket_->lowest_layer(),
                    endpoints,
                    [this, finish](
                        const boost::system::error_code& ec,
                        const boost::asio::ip::tcp::endpoint&
                    ) {
                        if (ec) {
                            finish(false);
                            return;
                        }
                        tls_socket_->async_handshake(
                            boost::asio::ssl::stream_base::client,
                            [finish](const boost::system::error_code& hs_ec) {
                                finish(!hs_ec);
                            }
                        );
                    }
                );
            },
            [this] {
                boost::system::error_code ignored;
                if (tls_socket_) {
                    tls_socket_->lowest_layer().cancel(ignored);
                }
            }
        );
        if (!ok) {
            CloseLocked();
            return false;
        }
    } else {
        plain_socket_ = std::make_unique<boost::asio::ip::tcp::socket>(io_);
        const bool ok = RunWithTimeout(
            io_,
            config_.timeout,
            [&](auto finish) {
                boost::asio::async_connect(
                    *plain_socket_,
                    endpoints,
                    [finish](
                        const boost::system::error_code& ec,
                        const boost::asio::ip::tcp::endpoint&
                    ) {
                        finish(!ec);
                    }
                );
            },
            [this] {
                boost::system::error_code ignored;
                if (plain_socket_) {
                    plain_socket_->cancel(ignored);
                }
            }
        );
        if (!ok) {
            CloseLocked();
            return false;
        }
    }

    connected_ = true;

    if (!config_.endpoint.password.empty()) {
        std::vector<std::string> auth_cmd;
        if (!config_.endpoint.username.empty()) {
            auth_cmd = {"AUTH", config_.endpoint.username, config_.endpoint.password};
        } else {
            auth_cmd = {"AUTH", config_.endpoint.password};
        }
        if (!CommandLocked(auth_cmd)) {
            CloseLocked();
            return false;
        }
    }

    if (config_.endpoint.db != 0) {
        if (!CommandLocked({"SELECT", std::to_string(config_.endpoint.db)})) {
            CloseLocked();
            return false;
        }
    }

    return true;
}

bool RedisPresenceAndUnreadStore::WriteAllLocked(std::string_view bytes) {
    return RunWithTimeout(
        io_,
        config_.timeout,
        [&](auto finish) {
            const auto buf = boost::asio::buffer(bytes.data(), bytes.size());
            if (tls_socket_) {
                boost::asio::async_write(
                    *tls_socket_,
                    buf,
                    [finish](const boost::system::error_code& ec, std::size_t) {
                        finish(!ec);
                    }
                );
            } else {
                boost::asio::async_write(
                    *plain_socket_,
                    buf,
                    [finish](const boost::system::error_code& ec, std::size_t) {
                        finish(!ec);
                    }
                );
            }
        },
        [this] {
            boost::system::error_code ignored;
            if (tls_socket_) {
                tls_socket_->lowest_layer().cancel(ignored);
            } else if (plain_socket_) {
                plain_socket_->cancel(ignored);
            }
        }
    );
}

std::optional<std::string> RedisPresenceAndUnreadStore::ReadLineLocked() {
    while (true) {
        if (const auto pos = read_buffer_.find("\r\n"); pos != std::string::npos) {
            std::string line = read_buffer_.substr(0, pos);
            read_buffer_.erase(0, pos + 2);
            return line;
        }

        char chunk[4096];
        std::size_t read_bytes = 0;
        const bool ok = RunWithTimeout(
            io_,
            config_.timeout,
            [&](auto finish) {
                const auto buf = boost::asio::buffer(chunk, sizeof(chunk));
                if (tls_socket_) {
                    tls_socket_->async_read_some(
                        buf,
                        [&read_bytes, finish](const boost::system::error_code& ec, std::size_t n) {
                            read_bytes = n;
                            finish(!ec && n > 0);
                        }
                    );
                } else {
                    plain_socket_->async_read_some(
                        buf,
                        [&read_bytes, finish](const boost::system::error_code& ec, std::size_t n) {
                            read_bytes = n;
                            finish(!ec && n > 0);
                        }
                    );
                }
            },
            [this] {
                boost::system::error_code ignored;
                if (tls_socket_) {
                    tls_socket_->lowest_layer().cancel(ignored);
                } else if (plain_socket_) {
                    plain_socket_->cancel(ignored);
                }
            }
        );

        if (!ok) {
            return std::nullopt;
        }
        read_buffer_.append(chunk, read_bytes);
    }
}

std::optional<std::string> RedisPresenceAndUnreadStore::ReadExactLocked(std::size_t length) {
    while (read_buffer_.size() < length) {
        char chunk[4096];
        std::size_t read_bytes = 0;
        const bool ok = RunWithTimeout(
            io_,
            config_.timeout,
            [&](auto finish) {
                const auto buf = boost::asio::buffer(chunk, sizeof(chunk));
                if (tls_socket_) {
                    tls_socket_->async_read_some(
                        buf,
                        [&read_bytes, finish](const boost::system::error_code& ec, std::size_t n) {
                            read_bytes = n;
                            finish(!ec && n > 0);
                        }
                    );
                } else {
                    plain_socket_->async_read_some(
                        buf,
                        [&read_bytes, finish](const boost::system::error_code& ec, std::size_t n) {
                            read_bytes = n;
                            finish(!ec && n > 0);
                        }
                    );
                }
            },
            [this] {
                boost::system::error_code ignored;
                if (tls_socket_) {
                    tls_socket_->lowest_layer().cancel(ignored);
                } else if (plain_socket_) {
                    plain_socket_->cancel(ignored);
                }
            }
        );
        if (!ok) {
            return std::nullopt;
        }
        read_buffer_.append(chunk, read_bytes);
    }

    std::string out = read_buffer_.substr(0, length);
    read_buffer_.erase(0, length);
    return out;
}

std::expected<RedisPresenceAndUnreadStore::RespValue, CommunicationError>
RedisPresenceAndUnreadStore::ReadRespValueLocked(int depth) {
    if (depth > 4) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    const auto header = ReadLineLocked();
    if (!header || header->empty()) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }

    const char prefix = (*header)[0];
    const std::string_view payload(header->data() + 1, header->size() - 1);

    if (prefix == '+') {
        return RespValue{.kind = RespValue::Kind::kSimpleString, .text = std::string(payload)};
    }
    if (prefix == '-') {
        LOG_WARN << "redis command error: " << std::string(payload);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    if (prefix == ':') {
        std::int64_t value = 0;
        const auto [ptr, ec] =
            std::from_chars(payload.data(), payload.data() + payload.size(), value);
        if (ec != std::errc{} || ptr != payload.data() + payload.size()) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
        return RespValue{.kind = RespValue::Kind::kInteger, .integer = value};
    }
    if (prefix == '$') {
        std::int64_t len = 0;
        const auto [ptr, ec] =
            std::from_chars(payload.data(), payload.data() + payload.size(), len);
        if (ec != std::errc{} || ptr != payload.data() + payload.size()) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
        if (len < 0) {
            return RespValue{.kind = RespValue::Kind::kNull};
        }
        const auto bulk = ReadExactLocked(static_cast<std::size_t>(len) + 2);
        if (!bulk || bulk->size() < 2) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
        return RespValue{
            .kind = RespValue::Kind::kBulkString,
            .text = bulk->substr(0, static_cast<std::size_t>(len)),
        };
    }
    if (prefix == '*') {
        std::int64_t count = 0;
        const auto [ptr, ec] =
            std::from_chars(payload.data(), payload.data() + payload.size(), count);
        if (ec != std::errc{} || ptr != payload.data() + payload.size()) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
        if (count < 0) {
            return RespValue{.kind = RespValue::Kind::kNull};
        }
        RespValue array{.kind = RespValue::Kind::kArray};
        array.elements.reserve(static_cast<std::size_t>(count));
        for (std::int64_t i = 0; i < count; ++i) {
            auto item = ReadRespValueLocked(depth + 1);
            if (!item) {
                return std::unexpected(item.error());
            }
            array.elements.push_back(std::move(*item));
        }
        return array;
    }

    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

std::expected<RedisPresenceAndUnreadStore::RespValue, CommunicationError>
RedisPresenceAndUnreadStore::CommandLocked(const std::vector<std::string>& args) {
    const std::string encoded = EncodeRespCommand(args);
    if (!WriteAllLocked(encoded)) {
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
    return ReadRespValueLocked(0);
}

std::expected<RedisPresenceAndUnreadStore::RespValue, CommunicationError>
RedisPresenceAndUnreadStore::Execute(const std::vector<std::string>& args, bool allow_retry) {
    std::lock_guard lock(mutex_);
    const int max_attempts = allow_retry ? 2 : 1;
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        const bool was_connected = connected_;
        if (!EnsureConnectedLocked()) {
            continue;
        }
        auto result = CommandLocked(args);
        if (result) {
            return result;
        }
        CloseLocked();
        if (!allow_retry && !was_connected) {
            break;
        }
    }

    if (metrics_) {
        metrics_->IncRedisError();
    }
    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

bool RedisPresenceAndUnreadStore::Ping() {
    const auto reply = Execute({"PING"}, true);
    return reply.has_value() && reply->kind == RespValue::Kind::kSimpleString &&
           reply->text == "PONG";
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::RecordSessionConnected(
    const domain::PrincipalId& principal,
    std::string_view client_id
) {
    const auto ttl = std::to_string(config_.presence_ttl.count());
    const auto reply = Execute(
        {
            "EVAL",
            kLuaConnect,
            "2",
            PresenceSessionsKey(principal),
            PresenceKey(principal),
            std::string(client_id),
            ttl,
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    {
        std::lock_guard lock(sessions_mutex_);
        active_sessions_.emplace(principal.Value(), std::string(client_id));
    }
    return {};
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::RecordSessionDisconnected(
    const domain::PrincipalId& principal,
    std::string_view client_id
) {
    {
        std::lock_guard lock(sessions_mutex_);
        active_sessions_.erase({principal.Value(), std::string(client_id)});
    }
    const auto ttl = std::to_string(config_.presence_ttl.count());
    const auto reply = Execute(
        {
            "EVAL",
            kLuaDisconnect,
            "2",
            PresenceSessionsKey(principal),
            PresenceKey(principal),
            std::string(client_id),
            ttl,
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::TouchPresence(
    const domain::PrincipalId& principal
) {
    const auto ttl = std::to_string(config_.presence_ttl.count());
    const auto reply = Execute(
        {
            "EVAL",
            kLuaTouchPresence,
            "2",
            PresenceSessionsKey(principal),
            PresenceKey(principal),
            ttl,
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

std::expected<bool, CommunicationError> RedisPresenceAndUnreadStore::IsOnline(
    const domain::PrincipalId& principal
) {
    const auto exists = Execute({"EXISTS", PresenceKey(principal)}, true);
    if (!exists) {
        return std::unexpected(exists.error());
    }
    return exists->integer > 0;
}

std::expected<std::int64_t, CommunicationError> RedisPresenceAndUnreadStore::IncrementUnread(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation,
    std::int64_t message_sent_at_ms
) {
    const auto reply = Execute(
        {
            "EVAL",
            kLuaIncrementUnread,
            "2",
            UnreadKey(principal, conversation),
            UnreadMetaKey(principal, conversation),
            std::to_string(message_sent_at_ms),
            std::to_string(config_.unread_ttl.count()),
        },
        false
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return reply->integer;
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::SetUnread(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation,
    std::int64_t count,
    std::int64_t watermark_ms
) {
    const auto reply = Execute(
        {
            "EVAL",
            kLuaSetUnread,
            "2",
            UnreadKey(principal, conversation),
            UnreadMetaKey(principal, conversation),
            std::to_string(count),
            std::to_string(watermark_ms),
            std::to_string(config_.unread_ttl.count()),
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

std::expected<std::optional<std::int64_t>, CommunicationError>
RedisPresenceAndUnreadStore::GetUnread(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation
) {
    const auto reply = Execute({"GET", UnreadKey(principal, conversation)});
    if (!reply) {
        return std::unexpected(reply.error());
    }
    if (reply->kind == RespValue::Kind::kNull) {
        return std::optional<std::int64_t>{};
    }

    std::int64_t parsed = 0;
    const auto [ptr, ec] =
        std::from_chars(reply->text.data(), reply->text.data() + reply->text.size(), parsed);
    if (ec != std::errc{} || ptr != reply->text.data() + reply->text.size()) {
        return std::optional<std::int64_t>{};
    }
    return std::optional<std::int64_t>{parsed};
}

std::expected<ports::CallLockOutcome, CommunicationError>
RedisPresenceAndUnreadStore::AcquireActiveCall(
    const domain::PrincipalId& caller,
    const domain::PrincipalId& callee,
    const domain::CallId& call_id,
    std::chrono::seconds ttl
) {
    const auto reply = Execute(
        {
            "EVAL",
            kLuaAcquireCallLock,
            "2",
            ActiveCallKey(caller),
            ActiveCallKey(callee),
            call_id.Value(),
            std::to_string(ttl.count()),
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return reply->integer == 1 ? ports::CallLockOutcome::kAcquired : ports::CallLockOutcome::kBusy;
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::ReleaseActiveCall(
    const domain::PrincipalId& caller,
    const domain::PrincipalId& callee,
    const domain::CallId& call_id
) {
    const auto reply = Execute(
        {
            "EVAL",
            kLuaReleaseCallLock,
            "2",
            ActiveCallKey(caller),
            ActiveCallKey(callee),
            call_id.Value(),
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

std::expected<bool, CommunicationError> RedisPresenceAndUnreadStore::CheckAndRecordStartRate(
    const domain::PrincipalId& caller,
    std::int64_t max_per_window,
    std::chrono::seconds window
) {
    const auto reply = Execute(
        {
            "EVAL",
            kLuaStartCallRate,
            "1",
            CallRateKey(caller),
            std::to_string(max_per_window),
            std::to_string(window.count()),
        },
        false
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return reply->integer == 1;
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::StoreOffer(
    const domain::CallId& call_id,
    const domain::SdpPayload& offer,
    std::chrono::seconds ttl
) {
    const auto reply = Execute(
        {"SET", CallOfferKey(call_id), offer.Value(), "EX", std::to_string(ttl.count())},
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

std::expected<std::optional<std::string>, CommunicationError> RedisPresenceAndUnreadStore::GetOffer(
    const domain::CallId& call_id
) {
    const auto reply = Execute({"GET", CallOfferKey(call_id)}, true);
    if (!reply) {
        return std::unexpected(reply.error());
    }
    if (reply->kind == RespValue::Kind::kNull) {
        return std::optional<std::string>{};
    }
    return std::optional<std::string>{reply->text};
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::AppendEarlyIceCandidate(
    const domain::CallId& call_id,
    const domain::IceCandidateData& candidate,
    std::chrono::seconds ttl,
    std::size_t max_candidates
) {
    const auto reply = Execute(
        {
            "EVAL",
            kLuaAppendIceCandidate,
            "1",
            CallIceKey(call_id),
            SerializeIceCandidate(candidate),
            std::to_string(max_candidates),
            std::to_string(ttl.count()),
        },
        true
    );
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

std::expected<std::vector<domain::IceCandidateData>, CommunicationError>
RedisPresenceAndUnreadStore::GetEarlyIceCandidates(const domain::CallId& call_id) {
    const auto reply = Execute({"LRANGE", CallIceKey(call_id), "0", "-1"}, true);
    if (!reply) {
        return std::unexpected(reply.error());
    }
    if (reply->kind != RespValue::Kind::kArray) {
        return std::vector<domain::IceCandidateData>{};
    }
    std::vector<domain::IceCandidateData> out;
    out.reserve(reply->elements.size());
    for (const auto& entry : reply->elements) {
        if (entry.kind == RespValue::Kind::kBulkString) {
            if (auto parsed = DeserializeIceCandidate(entry.text)) {
                out.push_back(std::move(*parsed));
            }
        }
    }
    return out;
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::ClearCallEphemeral(
    const domain::CallId& call_id
) {
    const auto reply = Execute({"DEL", CallOfferKey(call_id), CallIceKey(call_id)}, true);
    if (!reply) {
        return std::unexpected(reply.error());
    }
    return {};
}

}  // namespace communication::adapters::cache
