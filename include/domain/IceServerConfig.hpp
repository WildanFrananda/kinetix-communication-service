#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace communication::domain {

enum class IceTransportPolicy : std::uint8_t {
    kRelay,
    kAll,
};

struct IceServer {
    std::vector<std::string> urls;
    std::string username;
    std::string credential;
};

struct IceServerConfig {
    std::vector<IceServer> servers;
    IceTransportPolicy policy{IceTransportPolicy::kRelay};
    std::chrono::system_clock::time_point expires_at{};
    std::int32_t ttl_seconds{900};
};

}  // namespace communication::domain
