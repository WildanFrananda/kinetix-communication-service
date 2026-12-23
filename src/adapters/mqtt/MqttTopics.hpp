#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "domain/PrincipalId.hpp"

namespace communication::adapters::mqtt {

enum class InboundTopicKind : std::uint8_t {
    kOutbox,
    kRead,
    kCall,
    kClientConnected,
    kClientDisconnected,
};

struct ParsedInboundTopic {
    InboundTopicKind kind;
    std::string identifier;
};

[[nodiscard]] inline std::string MessagesTopic(
    std::string_view prefix,
    const domain::PrincipalId& principal
) {
    return std::string(prefix) + "/principals/" + principal.Value() + "/messages";
}

[[nodiscard]] inline std::string ReceiptsTopic(
    std::string_view prefix,
    const domain::PrincipalId& principal
) {
    return std::string(prefix) + "/principals/" + principal.Value() + "/receipts";
}

[[nodiscard]] inline std::string RepliesTopic(
    std::string_view prefix,
    const domain::PrincipalId& principal
) {
    return std::string(prefix) + "/principals/" + principal.Value() + "/replies";
}

[[nodiscard]] inline std::string CallsTopic(
    std::string_view prefix,
    const domain::PrincipalId& principal
) {
    return std::string(prefix) + "/principals/" + principal.Value() + "/calls";
}

[[nodiscard]] inline std::string SharedOutboxFilter(std::string_view prefix) {
    return "$share/communication/" + std::string(prefix) + "/principals/+/outbox";
}

[[nodiscard]] inline std::string SharedReadFilter(std::string_view prefix) {
    return "$share/communication/" + std::string(prefix) + "/principals/+/read";
}

[[nodiscard]] inline std::string SharedCallFilter(std::string_view prefix) {
    return "$share/communication/" + std::string(prefix) + "/principals/+/call";
}

[[nodiscard]] inline std::string SharedConnectedFilter() {
    return "$share/communication/$SYS/brokers/+/clients/+/connected";
}

[[nodiscard]] inline std::string SharedDisconnectedFilter() {
    return "$share/communication/$SYS/brokers/+/clients/+/disconnected";
}

[[nodiscard]] inline bool IsCleanSegment(std::string_view segment) {
    if (segment.empty()) {
        return false;
    }
    for (char c : segment) {
        if (c == '/' || c == '+' || c == '#' || static_cast<unsigned char>(c) < 0x20 ||
            static_cast<unsigned char>(c) == 0x7F) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline std::optional<ParsedInboundTopic> ParseInboundTopic(
    std::string_view prefix,
    std::string_view topic
) {
    const std::string principals_head = std::string(prefix) + "/principals/";
    if (topic.starts_with(principals_head)) {
        const std::string_view rest = topic.substr(principals_head.size());
        const auto slash = rest.find('/');
        if (slash == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view principal = rest.substr(0, slash);
        const std::string_view channel = rest.substr(slash + 1);
        if (!IsCleanSegment(principal) || channel.find('/') != std::string_view::npos) {
            return std::nullopt;
        }
        if (channel == "outbox") {
            return ParsedInboundTopic{
                .kind = InboundTopicKind::kOutbox,
                .identifier = std::string(principal),
            };
        }
        if (channel == "read") {
            return ParsedInboundTopic{
                .kind = InboundTopicKind::kRead,
                .identifier = std::string(principal),
            };
        }
        if (channel == "call") {
            return ParsedInboundTopic{
                .kind = InboundTopicKind::kCall,
                .identifier = std::string(principal),
            };
        }
        return std::nullopt;
    }

    constexpr std::string_view kSysPrefix = "$SYS/brokers/";
    if (topic.starts_with(kSysPrefix)) {
        const std::string_view rest = topic.substr(kSysPrefix.size());
        const auto node_slash = rest.find('/');
        if (node_slash == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view node = rest.substr(0, node_slash);
        if (!IsCleanSegment(node)) {
            return std::nullopt;
        }

        const std::string_view after_node = rest.substr(node_slash + 1);
        constexpr std::string_view kClientsPrefix = "clients/";
        if (!after_node.starts_with(kClientsPrefix)) {
            return std::nullopt;
        }

        const std::string_view after_clients = after_node.substr(kClientsPrefix.size());
        const auto event_slash = after_clients.rfind('/');
        if (event_slash == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view client_id = after_clients.substr(0, event_slash);
        const std::string_view event = after_clients.substr(event_slash + 1);
        if (!IsCleanSegment(client_id)) {
            return std::nullopt;
        }
        if (event == "connected") {
            return ParsedInboundTopic{
                .kind = InboundTopicKind::kClientConnected,
                .identifier = std::string(client_id),
            };
        }
        if (event == "disconnected") {
            return ParsedInboundTopic{
                .kind = InboundTopicKind::kClientDisconnected,
                .identifier = std::string(client_id),
            };
        }
    }

    return std::nullopt;
}

}  // namespace communication::adapters::mqtt
