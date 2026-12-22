#pragma once

#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <string>

#include <QString>
#include <QVariantHash>
#include <orm/databaseconnection.hpp>
#include <orm/databasemanager.hpp>

namespace communication::adapters::persistence {

class DatabasePool {
  public:
    [[nodiscard]] static std::expected<std::shared_ptr<DatabasePool>, std::string> FromUrl(
        const std::string& database_url
    );

    [[nodiscard]] Orm::DatabaseConnection& Connection() const;
    [[nodiscard]] bool CheckReady() const;

  private:
    DatabasePool(QVariantHash config, std::shared_ptr<Orm::DatabaseManager> manager);

    QVariantHash config_;
    std::shared_ptr<Orm::DatabaseManager> manager_;
    mutable std::mutex register_mutex_;
};

}  // namespace communication::adapters::persistence
