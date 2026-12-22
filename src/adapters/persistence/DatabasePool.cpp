#include "adapters/persistence/DatabasePool.hpp"

#include <atomic>
#include <sstream>
#include <thread>
#include <utility>

#include <QUrl>
#include <QUrlQuery>
#include <orm/db.hpp>
#include <orm/exceptions/sqlerror.hpp>
#include <trantor/utils/Logger.h>

namespace communication::adapters::persistence {
namespace {

std::atomic<std::uint64_t> g_pool_seq{0};
std::mutex g_manager_mutex;
std::weak_ptr<Orm::DatabaseManager> g_manager;

}  // namespace

DatabasePool::DatabasePool(QVariantHash config, std::shared_ptr<Orm::DatabaseManager> manager)
    : config_(std::move(config)), manager_(std::move(manager)) {}

std::expected<std::shared_ptr<DatabasePool>, std::string> DatabasePool::FromUrl(
    const std::string& database_url
) {
    const QUrl parsed(QString::fromStdString(database_url));
    if (!parsed.isValid() || parsed.host().isEmpty()) {
        return std::unexpected("COMMUNICATION_DATABASE_URL is not a usable PostgreSQL URL");
    }

    QVariantHash config{
        {"driver", QStringLiteral("QPSQL")},
        {"host", parsed.host()},
        {"port", parsed.port(5432)},
        {"database", parsed.path().mid(1)},
        {"username", parsed.userName()},
        {"password", parsed.password()},
        {"charset", QStringLiteral("utf8")},
        {"prefix", QString()},
    };

    const QUrlQuery query(parsed);
    if (query.hasQueryItem(QStringLiteral("sslmode"))) {
        config.insert(QStringLiteral("sslmode"), query.queryItemValue(QStringLiteral("sslmode")));
    }

    std::shared_ptr<Orm::DatabaseManager> manager;
    {
        std::lock_guard lock(g_manager_mutex);
        manager = g_manager.lock();
        if (!manager) {
            manager = Orm::DB::create(config, QStringLiteral("communication-bootstrap"));
            g_manager = manager;
        }
    }

    return std::shared_ptr<DatabasePool>(new DatabasePool(std::move(config), std::move(manager)));
}

Orm::DatabaseConnection& DatabasePool::Connection() const {
    thread_local const QString name = [] {
        std::ostringstream oss;
        oss << "communication-" << g_pool_seq.fetch_add(1, std::memory_order_relaxed) << "-"
            << std::this_thread::get_id();
        return QString::fromStdString(oss.str());
    }();

    {
        std::lock_guard lock(register_mutex_);
        if (!Orm::DB::containsConnection(name)) {
            Orm::DB::addConnection(config_, name);
        }
    }
    return Orm::DB::connection(name);
}

bool DatabasePool::CheckReady() const {
    try {
        auto rows = Connection().select("SELECT 1 AS ok");
        return rows.next();
    } catch (const Orm::Exceptions::SqlError& e) {
        LOG_WARN << "database readiness check failed: " << e.what();
        return false;
    }
}

}  // namespace communication::adapters::persistence
