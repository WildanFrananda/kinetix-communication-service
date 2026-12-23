#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/ICallRuntimeStore.hpp"
#include "ports/IPresenceAndUnreadStore.hpp"

#include "adapters/observability/Metrics.hpp"

namespace communication::adapters::cache {

struct RedisEndpoint {
    bool use_tls{false};
    std::string host;
    std::uint16_t port{6379};
    std::string username;
    std::string password;
    int db{0};
};

[[nodiscard]] std::expected<RedisEndpoint, std::string> ParseRedisUrl(std::string_view url);

class RedisPresenceAndUnreadStore final : public ports::IPresenceAndUnreadStore,
                                          public ports::ICallRuntimeStore {
  public:
    struct Config {
        RedisEndpoint endpoint;
        std::string ca_cert_path;
        std::chrono::milliseconds timeout{1000};
        std::chrono::seconds presence_ttl{300};
        std::chrono::seconds unread_ttl{2592000};
    };

    RedisPresenceAndUnreadStore(
        Config config,
        std::shared_ptr<observability::Metrics> metrics
    );

    ~RedisPresenceAndUnreadStore() override;

    void StartPresenceRefresher();

    [[nodiscard]] bool Ping();

    [[nodiscard]] std::expected<void, domain::CommunicationError> RecordSessionConnected(
        const domain::PrincipalId& principal,
        std::string_view client_id
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> RecordSessionDisconnected(
        const domain::PrincipalId& principal,
        std::string_view client_id
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> TouchPresence(
        const domain::PrincipalId& principal
    ) override;

    [[nodiscard]] std::expected<bool, domain::CommunicationError> IsOnline(
        const domain::PrincipalId& principal
    ) override;

    [[nodiscard]] std::expected<std::int64_t, domain::CommunicationError> IncrementUnread(
        const domain::PrincipalId& principal,
        const domain::ConversationId& conversation,
        std::int64_t message_sent_at_ms = 0
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> SetUnread(
        const domain::PrincipalId& principal,
        const domain::ConversationId& conversation,
        std::int64_t count,
        std::int64_t watermark_ms = 0
    ) override;

    [[nodiscard]] std::expected<std::optional<std::int64_t>, domain::CommunicationError> GetUnread(
        const domain::PrincipalId& principal,
        const domain::ConversationId& conversation
    ) override;

    [[nodiscard]] std::expected<ports::CallLockOutcome, domain::CommunicationError>
    AcquireActiveCall(
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee,
        const domain::CallId& call_id,
        std::chrono::seconds ttl
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> ReleaseActiveCall(
        const domain::PrincipalId& caller,
        const domain::PrincipalId& callee,
        const domain::CallId& call_id
    ) override;

    [[nodiscard]] std::expected<bool, domain::CommunicationError> CheckAndRecordStartRate(
        const domain::PrincipalId& caller,
        std::int64_t max_per_window,
        std::chrono::seconds window
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> StoreOffer(
        const domain::CallId& call_id,
        const domain::SdpPayload& offer,
        std::chrono::seconds ttl
    ) override;

    [[nodiscard]] std::expected<std::optional<std::string>, domain::CommunicationError> GetOffer(
        const domain::CallId& call_id
    ) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> AppendEarlyIceCandidate(
        const domain::CallId& call_id,
        const domain::IceCandidateData& candidate,
        std::chrono::seconds ttl,
        std::size_t max_candidates
    ) override;

    [[nodiscard]] std::expected<
        std::vector<domain::IceCandidateData>,
        domain::CommunicationError>
    GetEarlyIceCandidates(const domain::CallId& call_id) override;

    [[nodiscard]] std::expected<void, domain::CommunicationError> ClearCallEphemeral(
        const domain::CallId& call_id
    ) override;

  private:
    struct RespValue {
        enum class Kind : std::uint8_t {
            kSimpleString,
            kInteger,
            kBulkString,
            kArray,
            kNull,
            kError,
        };

        Kind kind{Kind::kNull};
        std::string text{};
        std::int64_t integer{0};
        std::vector<RespValue> elements{};
    };

    [[nodiscard]] bool EnsureConnectedLocked();
    void CloseLocked() noexcept;
    [[nodiscard]] bool WriteAllLocked(std::string_view bytes);
    [[nodiscard]] std::optional<std::string> ReadLineLocked();
    [[nodiscard]] std::optional<std::string> ReadExactLocked(std::size_t length);
    [[nodiscard]] std::expected<RespValue, domain::CommunicationError> ReadRespValueLocked(
        int depth
    );
    [[nodiscard]] std::expected<RespValue, domain::CommunicationError> CommandLocked(
        const std::vector<std::string>& args
    );
    [[nodiscard]] std::expected<RespValue, domain::CommunicationError> Execute(
        const std::vector<std::string>& args,
        bool allow_retry = true
    );
    void RefreshActiveSessions();

    Config config_;
    std::shared_ptr<observability::Metrics> metrics_;
    mutable std::mutex mutex_;
    boost::asio::io_context io_;
    boost::asio::ssl::context ssl_ctx_;
    std::unique_ptr<boost::asio::ip::tcp::socket> plain_socket_;
    std::unique_ptr<boost::asio::ssl::stream<boost::asio::ip::tcp::socket>> tls_socket_;
    std::string read_buffer_;
    bool connected_{false};

    std::mutex sessions_mutex_;
    std::set<std::pair<std::string, std::string>> active_sessions_;
    std::atomic<bool> stopping_{false};
    std::condition_variable refresh_cv_;
    std::thread refresher_;
};

}  // namespace communication::adapters::cache
