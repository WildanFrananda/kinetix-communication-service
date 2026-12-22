#include "adapters/persistence/SqlMigrator.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QString>
#include <orm/databaseconnection.hpp>
#include <orm/exceptions/sqlerror.hpp>
#include <trantor/utils/Logger.h>

#include "adapters/persistence/Sql.hpp"

namespace communication::adapters::persistence {
namespace {

constexpr std::int64_t kMigrationLockKey = 727801;

[[nodiscard]] std::expected<std::string, std::string> ReadSqlFile(
    const std::filesystem::path& path
) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::unexpected("failed to open migration file: " + path.string());
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

}  // namespace

SqlMigrator::SqlMigrator(std::shared_ptr<DatabasePool> pool) : pool_(std::move(pool)) {}

std::expected<int, std::string> SqlMigrator::ApplyAll(const std::string& migrations_directory) {
    const std::filesystem::path dir(migrations_directory);
    if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir)) {
        return std::unexpected("migrations directory does not exist: " + migrations_directory);
    }

    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".sql") {
            files.push_back(entry.path());
        }
    }
    std::ranges::sort(files, [](const auto& a, const auto& b) {
        return a.filename().string() < b.filename().string();
    });

    auto& connection = pool_->Connection();
    bool locked = false;

    auto unlock = [&] {
        if (!locked) {
            return;
        }
        try {
            connection.select("SELECT pg_advisory_unlock(?)", {sql::Bind(kMigrationLockKey)});
        } catch (const Orm::Exceptions::SqlError& e) {
            LOG_WARN << "failed to release migration advisory lock: " << e.what();
        }
        locked = false;
    };

    try {
        connection.select("SELECT pg_advisory_lock(?)", {sql::Bind(kMigrationLockKey)});
        locked = true;

        connection.unprepared(
            "CREATE TABLE IF NOT EXISTS schema_migrations ("
            "  version    TEXT        PRIMARY KEY,"
            "  applied_at TIMESTAMPTZ NOT NULL DEFAULT NOW()"
            ")"
        );

        std::unordered_set<std::string> applied;
        auto rows = connection.select("SELECT version FROM schema_migrations");
        while (rows.next()) {
            applied.insert(sql::Text(rows, "version"));
        }

        int count = 0;
        for (const auto& file : files) {
            const std::string version = file.filename().string();
            if (applied.contains(version)) {
                continue;
            }

            const auto sql_text = ReadSqlFile(file);
            if (!sql_text) {
                unlock();
                return std::unexpected(sql_text.error());
            }

            LOG_INFO << "applying migration " << version;
            connection.beginTransaction();
            try {
                connection.unprepared(QString::fromStdString(*sql_text));
                connection.insert(
                    "INSERT INTO schema_migrations (version) VALUES (?)",
                    {sql::Bind(version)}
                );
                connection.commit();
                ++count;
            } catch (const Orm::Exceptions::SqlError& e) {
                try {
                    connection.rollBack();
                } catch (const Orm::Exceptions::SqlError&) {
                }
                unlock();
                return std::unexpected("migration " + version + " failed: " + e.what());
            }
        }

        unlock();
        return count;
    } catch (const Orm::Exceptions::SqlError& e) {
        unlock();
        return std::unexpected(std::string("migration bootstrap failed: ") + e.what());
    }
}

}  // namespace communication::adapters::persistence
