#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"

#include <charconv>
#include <utility>

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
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
    }
}

RedisPresenceAndUnreadStore::~RedisPresenceAndUnreadStore() {
    std::lock_guard lock(mutex_);
    CloseLocked();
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
RedisPresenceAndUnreadStore::CommandLocked(const std::vector<std::string>& args) {
    const std::string encoded = EncodeRespCommand(args);
    if (!WriteAllLocked(encoded)) {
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

    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

std::expected<RedisPresenceAndUnreadStore::RespValue, CommunicationError>
RedisPresenceAndUnreadStore::Execute(const std::vector<std::string>& args) {
    std::lock_guard lock(mutex_);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!EnsureConnectedLocked()) {
            continue;
        }
        auto result = CommandLocked(args);
        if (result) {
            return result;
        }
        CloseLocked();
    }

    if (metrics_) {
        metrics_->IncRedisError();
    }
    return std::unexpected(CommunicationError::kDependencyUnavailable);
}

bool RedisPresenceAndUnreadStore::Ping() {
    const auto reply = Execute({"PING"});
    return reply.has_value() && reply->kind == RespValue::Kind::kSimpleString &&
           reply->text == "PONG";
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::RecordSessionConnected(
    const domain::PrincipalId& principal,
    std::string_view client_id
) {
    const auto ttl = std::to_string(config_.presence_ttl.count());
    const auto sessions_key = PresenceSessionsKey(principal);
    if (const auto added = Execute({"SADD", sessions_key, std::string(client_id)}); !added) {
        return std::unexpected(added.error());
    }
    if (const auto expired = Execute({"EXPIRE", sessions_key, ttl}); !expired) {
        return std::unexpected(expired.error());
    }
    if (const auto set = Execute({"SET", PresenceKey(principal), "1", "EX", ttl}); !set) {
        return std::unexpected(set.error());
    }
    return {};
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::RecordSessionDisconnected(
    const domain::PrincipalId& principal,
    std::string_view client_id
) {
    const auto sessions_key = PresenceSessionsKey(principal);
    if (const auto removed = Execute({"SREM", sessions_key, std::string(client_id)}); !removed) {
        return std::unexpected(removed.error());
    }
    const auto remaining = Execute({"SCARD", sessions_key});
    if (!remaining) {
        return std::unexpected(remaining.error());
    }
    if (remaining->integer == 0) {
        if (const auto deleted = Execute({"DEL", PresenceKey(principal)}); !deleted) {
            return std::unexpected(deleted.error());
        }
    }
    return {};
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::TouchPresence(
    const domain::PrincipalId& principal
) {
    const auto ttl = std::to_string(config_.presence_ttl.count());
    if (const auto set = Execute({"SET", PresenceKey(principal), "1", "EX", ttl}); !set) {
        return std::unexpected(set.error());
    }
    static_cast<void>(Execute({"EXPIRE", PresenceSessionsKey(principal), ttl}));
    return {};
}

std::expected<bool, CommunicationError> RedisPresenceAndUnreadStore::IsOnline(
    const domain::PrincipalId& principal
) {
    const auto exists = Execute({"EXISTS", PresenceKey(principal)});
    if (!exists) {
        return std::unexpected(exists.error());
    }
    return exists->integer > 0;
}

std::expected<std::int64_t, CommunicationError> RedisPresenceAndUnreadStore::IncrementUnread(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation
) {
    const auto key = UnreadKey(principal, conversation);
    const auto count = Execute({"INCR", key});
    if (!count) {
        return std::unexpected(count.error());
    }
    static_cast<void>(Execute({"EXPIRE", key, std::to_string(config_.unread_ttl.count())}));
    return count->integer;
}

std::expected<void, CommunicationError> RedisPresenceAndUnreadStore::SetUnread(
    const domain::PrincipalId& principal,
    const domain::ConversationId& conversation,
    std::int64_t count
) {
    const auto ttl = std::to_string(config_.unread_ttl.count());
    const auto set = Execute(
        {"SET", UnreadKey(principal, conversation), std::to_string(count), "EX", ttl}
    );
    if (!set) {
        return std::unexpected(set.error());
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

}  // namespace communication::adapters::cache
