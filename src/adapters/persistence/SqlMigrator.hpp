#pragma once

#include <expected>
#include <memory>
#include <string>

#include "adapters/persistence/DatabasePool.hpp"

namespace communication::adapters::persistence {

class SqlMigrator {
  public:
    explicit SqlMigrator(std::shared_ptr<DatabasePool> pool);

    [[nodiscard]] std::expected<int, std::string> ApplyAll(const std::string& migrations_directory);

  private:
    std::shared_ptr<DatabasePool> pool_;
};

}  // namespace communication::adapters::persistence
