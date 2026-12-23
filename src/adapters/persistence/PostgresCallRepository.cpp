#include "adapters/persistence/PostgresCallRepository.hpp"

#include <QVariant>
#include <cstdint>
#include <string>
#include <utility>

#include <orm/databaseconnection.hpp>
#include <orm/exceptions/sqlerror.hpp>

#include "domain/Call.hpp"
#include "domain/CallId.hpp"
#include "domain/ClientCallId.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/ConversationId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"
#include "domain/SessionId.hpp"

#include "adapters/persistence/Sql.hpp"

namespace communication::adapters::persistence {
namespace {

using domain::Call;
using domain::CommunicationError;

constexpr auto kColumns =
    "id, conversation_id, order_number, caller, callee, state, end_reason, "
    "client_call_id, caller_session_id, callee_session_id, "
    "(EXTRACT(EPOCH FROM started_at) * 1000)::bigint AS started_at_ms, "
    "(EXTRACT(EPOCH FROM answered_at) * 1000)::bigint AS answered_at_ms, "
    "(EXTRACT(EPOCH FROM ended_at) * 1000)::bigint AS ended_at_ms, "
    "duration_seconds";

[[nodiscard]] std::optional<std::chrono::system_clock::time_point> OptionalTime(
    Orm::SqlQuery& row,
    const char* column
) {
    const QVariant value = row.value(QLatin1String(column));
    if (value.isNull()) {
        return std::nullopt;
    }
    return sql::TimeFromMillis(value.toLongLong());
}

[[nodiscard]] std::expected<Call, CommunicationError> ToCall(Orm::SqlQuery& row) {
    const auto id = domain::CallId::From(sql::Text(row, "id"));
    const auto conversation = domain::ConversationId::From(sql::Text(row, "conversation_id"));
    const auto order = domain::OrderNumber::From(sql::Text(row, "order_number"));
    const auto caller = domain::PrincipalId::From(sql::Text(row, "caller"));
    const auto callee = domain::PrincipalId::From(sql::Text(row, "callee"));
    const auto state = domain::ParseCallState(sql::Text(row, "state"));
    const auto end_reason = domain::ParseCallEndReason(sql::Text(row, "end_reason"));
    const auto client_id = domain::ClientCallId::From(sql::Text(row, "client_call_id"));
    const auto caller_session = domain::SessionId::From(sql::Text(row, "caller_session_id"));

    if (!id || !conversation || !order || !caller || !callee || !state || !end_reason ||
        !client_id || !caller_session) {
        sql::ReportCorruptRow("calls", sql::Text(row, "id"), "a column does not parse");
        return std::unexpected(CommunicationError::kCorruptRecord);
    }

    std::optional<domain::SessionId> callee_session;
    if (const auto raw = sql::Text(row, "callee_session_id"); !raw.empty()) {
        callee_session = domain::SessionId::From(raw);
        if (!callee_session) {
            sql::ReportCorruptRow("calls", id->Value(), "callee_session_id does not parse");
            return std::unexpected(CommunicationError::kCorruptRecord);
        }
    }

    auto made = Call::Rehydrate(
        *id,
        *conversation,
        *order,
        *caller,
        *callee,
        *state,
        *end_reason,
        *client_id,
        *caller_session,
        std::move(callee_session),
        sql::TimeFromMillis(sql::Integer(row, "started_at_ms")),
        OptionalTime(row, "answered_at_ms"),
        OptionalTime(row, "ended_at_ms"),
        static_cast<std::int32_t>(sql::Integer(row, "duration_seconds"))
    );
    if (!made) {
        sql::ReportCorruptRow("calls", id->Value(), "the row breaks a domain rule");
        return std::unexpected(CommunicationError::kCorruptRecord);
    }
    return *made;
}

[[nodiscard]] QVariant NullableMillis(
    const std::optional<std::chrono::system_clock::time_point>& at
) {
    if (!at.has_value()) {
        return QVariant(QMetaType::fromType<qlonglong>());
    }
    return sql::Bind(sql::Millis(*at));
}

}  // namespace

PostgresCallRepository::PostgresCallRepository(std::shared_ptr<DatabasePool> pool)
    : pool_(std::move(pool)) {}

std::expected<ports::CreateCallResult, CommunicationError> PostgresCallRepository::Create(
    const Call& call
) {
    auto& connection = pool_->Connection();
    try {
        connection.beginTransaction();

        const auto [affected, _] = connection.affectingStatement(
            "INSERT INTO calls "
            "(id, conversation_id, order_number, caller, callee, state, end_reason, "
            " client_call_id, caller_session_id, callee_session_id, started_at, "
            " answered_at, ended_at, duration_seconds) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, NULLIF(?, ''), "
            " to_timestamp(? / 1000.0), "
            " CASE WHEN ?::bigint IS NULL THEN NULL ELSE to_timestamp(?::bigint / 1000.0) END, "
            " CASE WHEN ?::bigint IS NULL THEN NULL ELSE to_timestamp(?::bigint / 1000.0) END, "
            " ?) "
            "ON CONFLICT (caller, client_call_id) DO NOTHING",
            {
                sql::Bind(call.Id().Value()),
                sql::Bind(call.Conversation().Value()),
                sql::Bind(call.Order().Value()),
                sql::Bind(call.Caller().Value()),
                sql::Bind(call.Callee().Value()),
                sql::Bind(std::string(domain::ToString(call.State()))),
                sql::Bind(std::string(domain::ToString(call.EndReason()))),
                sql::Bind(call.ClientId().Value()),
                sql::Bind(call.CallerSession().Value()),
                sql::Bind(
                    call.CalleeSession().has_value() ? call.CalleeSession()->Value() : std::string()
                ),
                sql::Bind(sql::Millis(call.StartedAt())),
                NullableMillis(call.AnsweredAt()),
                NullableMillis(call.AnsweredAt()),
                NullableMillis(call.EndedAt()),
                NullableMillis(call.EndedAt()),
                sql::Bind(static_cast<std::int64_t>(call.DurationSeconds())),
            }
        );

        if (affected > 0) {
            connection.commit();
            return ports::CreateCallResult{.call = call, .created = true};
        }

        auto existing = connection.select(
            QString("SELECT %1 FROM calls WHERE caller = ? AND client_call_id = ?")
                .arg(QLatin1String(kColumns)),
            {sql::Bind(call.Caller().Value()), sql::Bind(call.ClientId().Value())}
        );
        if (!existing.next()) {
            connection.rollBack();
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }

        auto parsed = ToCall(existing);
        connection.commit();
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        return ports::CreateCallResult{.call = std::move(*parsed), .created = false};
    } catch (const Orm::Exceptions::SqlError& e) {
        try {
            connection.rollBack();
        } catch (const Orm::Exceptions::SqlError& rollback_failed) {
            sql::ReportUnavailable("rolling back a call", rollback_failed);
        }
        sql::ReportUnavailable("storing a call", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<std::optional<Call>, CommunicationError> PostgresCallRepository::FindById(
    const domain::CallId& id
) {
    try {
        auto rows = pool_->Connection().select(
            QString("SELECT %1 FROM calls WHERE id = ?").arg(QLatin1String(kColumns)),
            {sql::Bind(id.Value())}
        );
        if (!rows.next()) {
            return std::optional<Call>{};
        }
        auto parsed = ToCall(rows);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        return std::optional<Call>{std::move(*parsed)};
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("reading a call", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<std::optional<Call>, CommunicationError> PostgresCallRepository::FindByClientId(
    const domain::PrincipalId& caller,
    const domain::ClientCallId& client_call_id
) {
    try {
        auto rows = pool_->Connection().select(
            QString("SELECT %1 FROM calls WHERE caller = ? AND client_call_id = ?")
                .arg(QLatin1String(kColumns)),
            {sql::Bind(caller.Value()), sql::Bind(client_call_id.Value())}
        );
        if (!rows.next()) {
            return std::optional<Call>{};
        }
        auto parsed = ToCall(rows);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        return std::optional<Call>{std::move(*parsed)};
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("looking up a call by client id", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<void, CommunicationError> PostgresCallRepository::Update(const Call& call) {
    try {
        const auto [affected, _] = pool_->Connection().affectingStatement(
            "UPDATE calls SET "
            "  state = ?, "
            "  end_reason = ?, "
            "  callee_session_id = NULLIF(?, ''), "
            "  answered_at = CASE WHEN ?::bigint IS NULL THEN NULL ELSE to_timestamp(?::bigint / 1000.0) END, "
            "  ended_at = CASE WHEN ?::bigint IS NULL THEN NULL ELSE to_timestamp(?::bigint / 1000.0) END, "
            "  duration_seconds = ? "
            "WHERE id = ?",
            {
                sql::Bind(std::string(domain::ToString(call.State()))),
                sql::Bind(std::string(domain::ToString(call.EndReason()))),
                sql::Bind(
                    call.CalleeSession().has_value() ? call.CalleeSession()->Value() : std::string()
                ),
                NullableMillis(call.AnsweredAt()),
                NullableMillis(call.AnsweredAt()),
                NullableMillis(call.EndedAt()),
                NullableMillis(call.EndedAt()),
                sql::Bind(static_cast<std::int64_t>(call.DurationSeconds())),
                sql::Bind(call.Id().Value()),
            }
        );
        if (affected == 0) {
            return std::unexpected(CommunicationError::kCallNotFound);
        }
        return {};
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("updating a call", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<std::vector<Call>, CommunicationError> PostgresCallRepository::ListInConversation(
    const domain::ConversationId& conversation,
    const std::optional<domain::CallId>& before,
    std::size_t limit
) {
    const auto cursor = sql::Bind(before.has_value() ? before->Value() : std::string());
    try {
        auto rows = pool_->Connection().select(
            QString(
                "SELECT %1 FROM calls WHERE conversation_id = ? AND ("
                "  ? = '' OR (started_at, id) < (SELECT c.started_at, c.id FROM calls c WHERE c.id = ?)"
                ") ORDER BY started_at DESC, id DESC LIMIT ?"
            )
                .arg(QLatin1String(kColumns)),
            {
                sql::Bind(conversation.Value()),
                cursor,
                cursor,
                sql::Bind(static_cast<std::int64_t>(limit)),
            }
        );

        std::vector<Call> out;
        while (rows.next()) {
            auto parsed = ToCall(rows);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            out.push_back(std::move(*parsed));
        }
        return out;
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("listing calls in a conversation", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<std::vector<Call>, CommunicationError> PostgresCallRepository::FindExpiredRinging(
    std::chrono::system_clock::time_point started_before,
    std::size_t limit
) {
    try {
        auto rows = pool_->Connection().select(
            QString(
                "SELECT %1 FROM calls "
                "WHERE state IN ('initiated', 'ringing') "
                "  AND started_at <= to_timestamp(? / 1000.0) "
                "ORDER BY started_at ASC LIMIT ?"
            )
                .arg(QLatin1String(kColumns)),
            {
                sql::Bind(sql::Millis(started_before)),
                sql::Bind(static_cast<std::int64_t>(limit)),
            }
        );

        std::vector<Call> out;
        while (rows.next()) {
            auto parsed = ToCall(rows);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            out.push_back(std::move(*parsed));
        }
        return out;
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("sweeping expired ringing calls", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

std::expected<std::vector<Call>, CommunicationError> PostgresCallRepository::FindExpiredActive(
    std::chrono::system_clock::time_point answered_before,
    std::size_t limit
) {
    try {
        auto rows = pool_->Connection().select(
            QString(
                "SELECT %1 FROM calls "
                "WHERE state = 'active' "
                "  AND answered_at IS NOT NULL "
                "  AND answered_at <= to_timestamp(? / 1000.0) "
                "ORDER BY answered_at ASC LIMIT ?"
            )
                .arg(QLatin1String(kColumns)),
            {
                sql::Bind(sql::Millis(answered_before)),
                sql::Bind(static_cast<std::int64_t>(limit)),
            }
        );

        std::vector<Call> out;
        while (rows.next()) {
            auto parsed = ToCall(rows);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            out.push_back(std::move(*parsed));
        }
        return out;
    } catch (const Orm::Exceptions::SqlError& e) {
        sql::ReportUnavailable("sweeping expired active calls", e);
        return std::unexpected(CommunicationError::kDependencyUnavailable);
    }
}

}  // namespace communication::adapters::persistence
