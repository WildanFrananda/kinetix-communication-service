#include "adapters/persistence/PostgresReadStateRepository.hpp"

#include <QStringList>
#include <QVariant>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include <orm/databaseconnection.hpp>
#include <orm/exceptions/sqlerror.hpp>

#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/MessageId.hpp"
#include "domain/ReadState.hpp"

#include "adapters/persistence/Sql.hpp"

namespace communication::adapters::persistence {
namespace {

using domain::CommunicationError;

}  // namespace

PostgresReadStateRepository::PostgresReadStateRepository(std::shared_ptr<DatabasePool> pool)
    : pool_(std::move(pool)) {}

std::expected<ports::ReadAdvanceResult, CommunicationError> PostgresReadStateRepository::Advance(
    const domain::ConversationId& conversation,
    const domain::PrincipalId& reader,
    const domain::Message& up_to,
    std::chrono::system_clock::time_point updated_at
) {
    const auto msg_sent_ms = sql::Millis(up_to.SentAt());
    const auto now_ms = sql::Millis(updated_at);
    auto& connection = pool_->Connection();

    try {
        connection.beginTransaction();

        const auto [affected, _] = connection.affectingStatement(
            "INSERT INTO conversation_read_states ("
            "  conversation_id, principal_id, last_read_message_id, last_read_sent_at, updated_at, "
            "  receipt_pending"
            ") VALUES (?, ?, ?, to_timestamp(? / 1000.0), to_timestamp(? / 1000.0), TRUE) "
            "ON CONFLICT (conversation_id, principal_id) DO UPDATE SET "
            "  last_read_message_id = EXCLUDED.last_read_message_id, "
            "  last_read_sent_at = EXCLUDED.last_read_sent_at, "
            "  updated_at = EXCLUDED.updated_at, "
            "  receipt_pending = TRUE "
            "WHERE (EXCLUDED.last_read_sent_at, EXCLUDED.last_read_message_id) "
            "  > (conversation_read_states.last_read_sent_at, "
            "     conversation_read_states.last_read_message_id)",
            {
                sql::Bind(conversation.Value()),
                sql::Bind(reader.Value()),
                sql::Bind(up_to.Id().Value()),
                sql::Bind(msg_sent_ms),
                sql::Bind(now_ms),
            }
        );

        auto current = connection.select(
            "SELECT last_read_message_id, "
            "  (EXTRACT(EPOCH FROM last_read_sent_at) * 1000)::bigint AS last_read_sent_at_ms, "
            "  (EXTRACT(EPOCH FROM updated_at) * 1000)::bigint AS updated_at_ms, "
            "  receipt_pending "
            "FROM conversation_read_states "
            "WHERE conversation_id = ? AND principal_id = ?",
            {sql::Bind(conversation.Value()), sql::Bind(reader.Value())}
        );

        if (!current.next()) {
            connection.rollBack();
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }

        const auto committed_msg_id = domain::MessageId::From(sql::Text(current, "last_read_message_id"));
        if (!committed_msg_id) {
            connection.rollBack();
            sql::ReportCorruptRow(
                "conversation_read_states",
                conversation.Value(),
                "last_read_message_id does not parse"
            );
            return std::unexpected(CommunicationError::kCorruptRecord);
        }

        const auto committed_sent_ms = sql::Integer(current, "last_read_sent_at_ms");
        const auto committed_updated_ms = sql::Integer(current, "updated_at_ms");
        const bool receipt_pending = current.value(QStringLiteral("receipt_pending")).toBool();

        auto unread_rows = connection.select(
            "SELECT COUNT(*)::bigint AS unread_count "
            "FROM messages m "
            "WHERE m.conversation_id = ? "
            "  AND m.sender <> ? "
            "  AND (m.sent_at, m.id) > (to_timestamp(? / 1000.0), ?)",
            {
                sql::Bind(conversation.Value()),
                sql::Bind(reader.Value()),
                sql::Bind(committed_sent_ms),
                sql::Bind(committed_msg_id->Value()),
            }
        );

        std::int64_t unread = 0;
        if (unread_rows.next()) {
            unread = sql::Integer(unread_rows, "unread_count");
        }

        connection.commit();

        return ports::ReadAdvanceResult{
            .state = domain::ReadState(
                conversation,
                reader,
                *committed_msg_id,
                sql::TimeFromMillis(committed_updated_ms)
            ),
            .advanced = affected > 0,
            .receipt_pending = receipt_pending,
            .unread_count = unread,
            .last_read_sent_at_ms = committed_sent_ms,
        };
    } catch (const Orm::Exceptions::SqlError& e) {
        try {
            connection.rollBack();
        } catch (const Orm::Exceptions::SqlError& rollback_failed) {
            sql::ReportUnavailable("rolling back read state", rollback_failed);
        }
        sql::ReportUnavailable("advancing read state", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<void, CommunicationError> PostgresReadStateRepository::MarkReceiptPublished(
    const domain::ConversationId& conversation,
    const domain::PrincipalId& reader,
    const domain::MessageId& message_id
) {
    try {
        pool_->Connection().update(
            "UPDATE conversation_read_states "
            "SET receipt_pending = FALSE "
            "WHERE conversation_id = ? AND principal_id = ? AND last_read_message_id = ?",
            {
                sql::Bind(conversation.Value()),
                sql::Bind(reader.Value()),
                sql::Bind(message_id.Value()),
            }
        );
        return {};
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("marking read receipt published", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<std::vector<ports::ConversationReadSnapshot>, CommunicationError>
PostgresReadStateRepository::FindForPrincipal(
    const domain::PrincipalId& principal,
    const std::vector<domain::ConversationId>& conversations
) {
    if (conversations.empty()) {
        return std::vector<ports::ConversationReadSnapshot>{};
    }

    QStringList placeholders;
    placeholders.reserve(static_cast<qsizetype>(conversations.size()));
    QList<QVariant> bindings;
    bindings.reserve(static_cast<qsizetype>(conversations.size()) + 2);
    bindings.push_back(sql::Bind(principal.Value()));
    bindings.push_back(sql::Bind(principal.Value()));

    for (const auto& id : conversations) {
        placeholders.push_back(QStringLiteral("?"));
        bindings.push_back(sql::Bind(id.Value()));
    }

    try {
        auto rows = pool_->Connection().select(
            QString(
                "SELECT c.id AS conversation_id, "
                "  rs.last_read_message_id AS last_read_message_id, "
                "  ("
                "    SELECT COUNT(*)::bigint FROM messages m "
                "    WHERE m.conversation_id = c.id "
                "      AND m.sender <> ? "
                "      AND ("
                "        rs.last_read_message_id IS NULL "
                "        OR (m.sent_at, m.id) > (rs.last_read_sent_at, rs.last_read_message_id)"
                "      )"
                "  ) AS unread_count, "
                "  GREATEST("
                "    COALESCE((EXTRACT(EPOCH FROM rs.last_read_sent_at) * 1000)::bigint, 0), "
                "    COALESCE(("
                "      SELECT (EXTRACT(EPOCH FROM MAX(m2.sent_at)) * 1000)::bigint "
                "      FROM messages m2 WHERE m2.conversation_id = c.id"
                "    ), 0)"
                "  ) AS watermark_ms "
                "FROM conversations c "
                "LEFT JOIN conversation_read_states rs "
                "  ON rs.conversation_id = c.id AND rs.principal_id = ? "
                "WHERE c.id IN (%1)"
            )
                .arg(placeholders.join(QStringLiteral(", "))),
            bindings
        );

        std::vector<ports::ConversationReadSnapshot> out;
        while (rows.next()) {
            const auto conv_id = domain::ConversationId::From(sql::Text(rows, "conversation_id"));
            if (!conv_id) {
                sql::ReportCorruptRow("conversations", sql::Text(rows, "conversation_id"), "bad id");
                return std::unexpected(CommunicationError::kCorruptRecord);
            }

            std::optional<domain::MessageId> last_read;
            if (const auto raw = sql::Text(rows, "last_read_message_id"); !raw.empty()) {
                last_read = domain::MessageId::From(raw);
                if (!last_read) {
                    sql::ReportCorruptRow(
                        "conversation_read_states",
                        conv_id->Value(),
                        "last_read_message_id does not parse"
                    );
                    return std::unexpected(CommunicationError::kCorruptRecord);
                }
            }

            out.push_back(ports::ConversationReadSnapshot{
                .conversation = *conv_id,
                .last_read_message = std::move(last_read),
                .unread_count = sql::Integer(rows, "unread_count"),
                .watermark_ms = sql::Integer(rows, "watermark_ms"),
            });
        }
        return out;
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("reading unread snapshots", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

}  // namespace communication::adapters::persistence
