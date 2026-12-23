#include <QCoreApplication>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <orm/databaseconnection.hpp>

#include "domain/ClientMessageId.hpp"
#include "domain/CommunicationError.hpp"
#include "domain/Conversation.hpp"
#include "domain/ConversationId.hpp"
#include "domain/Message.hpp"
#include "domain/MessageBody.hpp"
#include "domain/MessageId.hpp"
#include "domain/OrderNumber.hpp"
#include "domain/PrincipalId.hpp"
#include "ports/IMessageBroadcaster.hpp"

#include "adapters/cache/RedisPresenceAndUnreadStore.hpp"
#include "adapters/observability/Metrics.hpp"
#include "adapters/persistence/DatabasePool.hpp"
#include "adapters/persistence/PostgresConversationRepository.hpp"
#include "adapters/persistence/PostgresMessageRepository.hpp"
#include "adapters/persistence/PostgresReadStateRepository.hpp"
#include "adapters/persistence/SqlMigrator.hpp"
#include "adapters/system/SystemClock.hpp"
#include "adapters/system/UuidIdentifierSource.hpp"
#include "app/ListConversations.hpp"
#include "app/MarkConversationRead.hpp"
#include "app/SendMessage.hpp"

namespace communication::integration {
namespace {

using domain::ClientMessageId;
using domain::CommunicationError;
using domain::Conversation;
using domain::ConversationId;
using domain::Message;
using domain::MessageBody;
using domain::MessageId;
using domain::OrderNumber;
using domain::PrincipalId;

std::string RequireEnv(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        ADD_FAILURE() << "missing required environment variable: " << name
                      << " (persistence integration tests fail closed when dependencies are absent)";
        return {};
    }
    return std::string(value);
}

class RecordingBroadcaster final : public ports::IMessageBroadcaster {
  public:
    std::expected<void, CommunicationError> Publish(
        const Conversation&,
        const Message& message
    ) override {
        published_messages.push_back(message.Id().Value());
        return {};
    }

    std::expected<void, CommunicationError> PublishReadReceipt(
        const Conversation&,
        const domain::ReadState& read_state,
        std::int64_t reader_unread_count
    ) override {
        published_receipts.emplace_back(
            read_state.LastReadMessage().Value(),
            reader_unread_count
        );
        return {};
    }

    std::vector<std::string> published_messages;
    std::vector<std::pair<std::string, std::int64_t>> published_receipts;
};

struct TestFixture {
    std::shared_ptr<adapters::persistence::DatabasePool> pool;
    std::shared_ptr<adapters::observability::Metrics> metrics;
    std::shared_ptr<adapters::persistence::PostgresConversationRepository> conversations;
    std::shared_ptr<adapters::persistence::PostgresMessageRepository> messages;
    std::shared_ptr<adapters::persistence::PostgresReadStateRepository> read_states;
    std::shared_ptr<adapters::cache::RedisPresenceAndUnreadStore> redis;
    std::shared_ptr<adapters::system::UuidIdentifierSource> ids;
    std::shared_ptr<adapters::system::SystemClock> clock;

    static std::optional<TestFixture> Create() {
        const std::string db_url = RequireEnv("COMMUNICATION_TEST_DATABASE_URL");
        const std::string migrations_dir = RequireEnv("COMMUNICATION_TEST_MIGRATIONS_DIR");
        const std::string redis_url = RequireEnv("COMMUNICATION_TEST_REDIS_URL");
        if (::testing::Test::HasFailure()) {
            return std::nullopt;
        }

        auto pool = adapters::persistence::DatabasePool::FromUrl(db_url);
        if (!pool) {
            ADD_FAILURE() << "DatabasePool::FromUrl failed: " << pool.error();
            return std::nullopt;
        }

        adapters::persistence::SqlMigrator migrator(*pool);
        const auto applied = migrator.ApplyAll(migrations_dir);
        if (!applied) {
            ADD_FAILURE() << "SqlMigrator::ApplyAll failed: " << applied.error();
            return std::nullopt;
        }

        const auto second_run = migrator.ApplyAll(migrations_dir);
        if (!second_run || *second_run != 0) {
            ADD_FAILURE() << "SqlMigrator second run must apply 0 migrations";
            return std::nullopt;
        }

        auto redis_ep = adapters::cache::ParseRedisUrl(redis_url);
        if (!redis_ep) {
            ADD_FAILURE() << "ParseRedisUrl failed: " << redis_ep.error();
            return std::nullopt;
        }

        auto metrics = std::make_shared<adapters::observability::Metrics>();
        auto redis = std::make_shared<adapters::cache::RedisPresenceAndUnreadStore>(
            adapters::cache::RedisPresenceAndUnreadStore::Config{
                .endpoint = *redis_ep,
                .ca_cert_path = {},
            },
            metrics
        );
        if (!redis->Ping()) {
            ADD_FAILURE() << "Valkey/Redis ping failed for " << redis_url;
            return std::nullopt;
        }

        (*pool)->Connection().unprepared(
            "TRUNCATE TABLE calls, conversation_read_states, messages, conversations CASCADE"
        );

        return TestFixture{
            .pool = *pool,
            .metrics = metrics,
            .conversations = std::make_shared<adapters::persistence::PostgresConversationRepository>(*pool),
            .messages = std::make_shared<adapters::persistence::PostgresMessageRepository>(*pool),
            .read_states = std::make_shared<adapters::persistence::PostgresReadStateRepository>(*pool),
            .redis = redis,
            .ids = std::make_shared<adapters::system::UuidIdentifierSource>(),
            .clock = std::make_shared<adapters::system::SystemClock>(),
        };
    }
};

TEST(PersistenceIntegrationTest, ConversationUniquenessOrderIndependenceAndOrdering) {
    auto fx = TestFixture::Create();
    ASSERT_TRUE(fx.has_value());

    const auto buyer = *PrincipalId::From("pg-buyer-1");
    const auto merchant = *PrincipalId::From("pg-merchant-1");
    const auto order = *OrderNumber::From("KNX-PG-100");
    const auto t0 = std::chrono::system_clock::time_point{std::chrono::milliseconds{1'700'000'000'000}};

    const auto conv1 = Conversation::Between(fx->ids->NewConversationId(), buyer, merchant, order, t0);
    ASSERT_TRUE(conv1.has_value());
    ASSERT_TRUE(fx->conversations->Save(*conv1).has_value());

    const auto reversed_dup =
        Conversation::Between(fx->ids->NewConversationId(), merchant, buyer, order, t0);
    ASSERT_TRUE(reversed_dup.has_value());
    const auto dup_result = fx->conversations->Save(*reversed_dup);
    ASSERT_FALSE(dup_result.has_value());
    EXPECT_EQ(dup_result.error(), CommunicationError::kConversationAlreadyExists);

    const auto no_order =
        Conversation::Between(fx->ids->NewConversationId(), buyer, merchant, std::nullopt, t0 + std::chrono::seconds(5));
    ASSERT_TRUE(no_order.has_value());
    ASSERT_TRUE(fx->conversations->Save(*no_order).has_value());

    const auto found_between = fx->conversations->FindBetween(merchant, buyer, order);
    ASSERT_TRUE(found_between.has_value());
    ASSERT_TRUE(found_between->has_value());
    EXPECT_EQ((*found_between)->Id(), conv1->Id());

    const auto listed = fx->conversations->ListFor(buyer, 10);
    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 2u);
    EXPECT_EQ((*listed)[0].Id(), no_order->Id());
    EXPECT_EQ((*listed)[1].Id(), conv1->Id());
}

TEST(PersistenceIntegrationTest, MessageIdempotencyCrossConversationConflictAndCursorPagination) {
    auto fx = TestFixture::Create();
    ASSERT_TRUE(fx.has_value());

    const auto buyer = *PrincipalId::From("pg-buyer-2");
    const auto merchant = *PrincipalId::From("pg-merchant-2");
    const auto base = std::chrono::system_clock::time_point{std::chrono::milliseconds{1'700'000'100'000}};

    const auto conv_a = *Conversation::Between(
        fx->ids->NewConversationId(),
        buyer,
        merchant,
        *OrderNumber::From("KNX-A"),
        base
    );
    const auto conv_b = *Conversation::Between(
        fx->ids->NewConversationId(),
        buyer,
        merchant,
        *OrderNumber::From("KNX-B"),
        base
    );
    ASSERT_TRUE(fx->conversations->Save(conv_a).has_value());
    ASSERT_TRUE(fx->conversations->Save(conv_b).has_value());

    const auto msg1 = Message(
        fx->ids->NewMessageId(),
        conv_a.Id(),
        buyer,
        *ClientMessageId::From("cmsg-1"),
        *MessageBody::From("first"),
        base + std::chrono::seconds(1)
    );
    const auto first_append = fx->messages->Append(msg1);
    ASSERT_TRUE(first_append.has_value());
    EXPECT_TRUE(first_append->created);
    EXPECT_EQ(first_append->message.Id(), msg1.Id());

    const auto retry_same = Message(
        fx->ids->NewMessageId(),
        conv_a.Id(),
        buyer,
        *ClientMessageId::From("cmsg-1"),
        *MessageBody::From("first"),
        base + std::chrono::seconds(2)
    );
    const auto dup_append = fx->messages->Append(retry_same);
    ASSERT_TRUE(dup_append.has_value());
    EXPECT_FALSE(dup_append->created);
    EXPECT_EQ(dup_append->message.Id(), msg1.Id());
    EXPECT_EQ(dup_append->message.BelongsTo(), conv_a.Id());

    auto broadcaster = std::make_shared<RecordingBroadcaster>();
    app::SendMessage send(fx->conversations, fx->messages, broadcaster, fx->redis, fx->ids, fx->clock);
    const auto cross_conv_reuse = send.Execute(buyer.Value(), conv_b.Id().Value(), "cmsg-1", "forged");
    ASSERT_FALSE(cross_conv_reuse.has_value());
    EXPECT_EQ(cross_conv_reuse.error(), CommunicationError::kMalformedInput);

    const auto msg2 = Message(
        fx->ids->NewMessageId(),
        conv_a.Id(),
        merchant,
        *ClientMessageId::From("cmsg-2"),
        *MessageBody::From("second"),
        base + std::chrono::seconds(3)
    );
    const auto msg3 = Message(
        fx->ids->NewMessageId(),
        conv_a.Id(),
        buyer,
        *ClientMessageId::From("cmsg-3"),
        *MessageBody::From("third"),
        base + std::chrono::seconds(4)
    );
    ASSERT_TRUE(fx->messages->Append(msg2).has_value());
    ASSERT_TRUE(fx->messages->Append(msg3).has_value());

    const auto in_a = fx->messages->FindInConversation(conv_a.Id(), msg1.Id());
    ASSERT_TRUE(in_a.has_value());
    ASSERT_TRUE(in_a->has_value());
    EXPECT_EQ((*in_a)->Id(), msg1.Id());

    const auto in_b = fx->messages->FindInConversation(conv_b.Id(), msg1.Id());
    ASSERT_TRUE(in_b.has_value());
    EXPECT_FALSE(in_b->has_value());

    const auto page1 = fx->messages->ListIn(conv_a.Id(), std::nullopt, 2);
    ASSERT_TRUE(page1.has_value());
    ASSERT_EQ(page1->size(), 2u);
    EXPECT_EQ((*page1)[0].Id(), msg2.Id());
    EXPECT_EQ((*page1)[1].Id(), msg3.Id());

    const auto page2 = fx->messages->ListIn(conv_a.Id(), (*page1)[0].Id(), 2);
    ASSERT_TRUE(page2.has_value());
    ASSERT_EQ(page2->size(), 1u);
    EXPECT_EQ((*page2)[0].Id(), msg1.Id());
}

TEST(PersistenceIntegrationTest, MonotonicReadStateUnreadCountsAndValkeyPresenceR4) {
    auto fx = TestFixture::Create();
    ASSERT_TRUE(fx.has_value());

    const auto buyer = *PrincipalId::From("pg-buyer-3");
    const auto merchant = *PrincipalId::From("pg-merchant-3");
    const auto base = std::chrono::system_clock::time_point{std::chrono::milliseconds{1'700'000'200'000}};

    const auto conv = *Conversation::Between(fx->ids->NewConversationId(), buyer, merchant, std::nullopt, base);
    ASSERT_TRUE(fx->conversations->Save(conv).has_value());

    const auto m1 = Message(
        fx->ids->NewMessageId(),
        conv.Id(),
        buyer,
        *ClientMessageId::From("r-1"),
        *MessageBody::From("one"),
        base + std::chrono::seconds(1)
    );
    const auto m2 = Message(
        fx->ids->NewMessageId(),
        conv.Id(),
        buyer,
        *ClientMessageId::From("r-2"),
        *MessageBody::From("two"),
        base + std::chrono::seconds(2)
    );
    const auto m3 = Message(
        fx->ids->NewMessageId(),
        conv.Id(),
        buyer,
        *ClientMessageId::From("r-3"),
        *MessageBody::From("three"),
        base + std::chrono::seconds(3)
    );
    ASSERT_TRUE(fx->messages->Append(m1).has_value());
    ASSERT_TRUE(fx->messages->Append(m2).has_value());
    ASSERT_TRUE(fx->messages->Append(m3).has_value());

    const auto initial = fx->read_states->FindForPrincipal(merchant, {conv.Id()});
    ASSERT_TRUE(initial.has_value());
    ASSERT_EQ(initial->size(), 1u);
    EXPECT_EQ((*initial)[0].unread_count, 3);
    EXPECT_FALSE((*initial)[0].last_read_message.has_value());

    const auto adv_to_m2 = fx->read_states->Advance(conv.Id(), merchant, m2, base + std::chrono::seconds(10));
    ASSERT_TRUE(adv_to_m2.has_value());
    EXPECT_TRUE(adv_to_m2->advanced);
    EXPECT_EQ(adv_to_m2->state.LastReadMessage(), m2.Id());
    EXPECT_EQ(adv_to_m2->unread_count, 1);

    const auto stale_to_m1 = fx->read_states->Advance(conv.Id(), merchant, m1, base + std::chrono::seconds(11));
    ASSERT_TRUE(stale_to_m1.has_value());
    EXPECT_FALSE(stale_to_m1->advanced);
    EXPECT_EQ(stale_to_m1->state.LastReadMessage(), m2.Id());
    EXPECT_EQ(stale_to_m1->unread_count, 1);

    const auto adv_to_m3 = fx->read_states->Advance(conv.Id(), merchant, m3, base + std::chrono::seconds(12));
    ASSERT_TRUE(adv_to_m3.has_value());
    EXPECT_TRUE(adv_to_m3->advanced);
    EXPECT_TRUE(adv_to_m3->receipt_pending);
    EXPECT_EQ(adv_to_m3->state.LastReadMessage(), m3.Id());
    EXPECT_EQ(adv_to_m3->unread_count, 0);

    // Retry while receipt_pending is still true preserves receipt_pending=true even though advanced=false.
    const auto retry_pending = fx->read_states->Advance(conv.Id(), merchant, m3, base + std::chrono::seconds(13));
    ASSERT_TRUE(retry_pending.has_value());
    EXPECT_FALSE(retry_pending->advanced);
    EXPECT_TRUE(retry_pending->receipt_pending);

    ASSERT_TRUE(fx->read_states->MarkReceiptPublished(conv.Id(), merchant, m3.Id()).has_value());
    const auto after_published = fx->read_states->Advance(conv.Id(), merchant, m3, base + std::chrono::seconds(14));
    ASSERT_TRUE(after_published.has_value());
    EXPECT_FALSE(after_published->advanced);
    EXPECT_FALSE(after_published->receipt_pending);

    // Real Valkey R4 multi-device presence & versioned unread synchronization.
    ASSERT_TRUE(fx->redis->RecordSessionConnected(merchant, "device-ios").has_value());
    ASSERT_TRUE(fx->redis->RecordSessionConnected(merchant, "device-web").has_value());
    auto online = fx->redis->IsOnline(merchant);
    ASSERT_TRUE(online.has_value());
    EXPECT_TRUE(*online);

    ASSERT_TRUE(fx->redis->RecordSessionDisconnected(merchant, "device-ios").has_value());
    online = fx->redis->IsOnline(merchant);
    ASSERT_TRUE(online.has_value());
    EXPECT_TRUE(*online);

    ASSERT_TRUE(fx->redis->RecordSessionDisconnected(merchant, "device-web").has_value());
    online = fx->redis->IsOnline(merchant);
    ASSERT_TRUE(online.has_value());
    EXPECT_FALSE(*online);

    ASSERT_TRUE(fx->redis->SetUnread(merchant, conv.Id(), 0, 0).has_value());
    auto inc1 = fx->redis->IncrementUnread(merchant, conv.Id(), 2000);
    ASSERT_TRUE(inc1.has_value());
    EXPECT_EQ(*inc1, 1);

    // A stale SetUnread with watermark 1000 < max_msg_ms 2000 must not clobber the newer increment.
    ASSERT_TRUE(fx->redis->SetUnread(merchant, conv.Id(), 0, 1000).has_value());
    auto preserved = fx->redis->GetUnread(merchant, conv.Id());
    ASSERT_TRUE(preserved.has_value());
    ASSERT_TRUE(preserved->has_value());
    EXPECT_EQ(**preserved, 1);

    // A newer SetUnread with watermark 2000 clears to 0, and a delayed IncrementUnread at 1500 <= 2000 is ignored.
    ASSERT_TRUE(fx->redis->SetUnread(merchant, conv.Id(), 0, 2000).has_value());
    auto delayed = fx->redis->IncrementUnread(merchant, conv.Id(), 1500);
    ASSERT_TRUE(delayed.has_value());
    EXPECT_EQ(*delayed, 0);

    ASSERT_TRUE(fx->redis->SetUnread(merchant, conv.Id(), 0, 0).has_value());
    auto inc2 = fx->redis->IncrementUnread(merchant, conv.Id(), 3000);
    ASSERT_TRUE(inc2.has_value());
    EXPECT_EQ(*inc2, 1);
    auto inc3 = fx->redis->IncrementUnread(merchant, conv.Id(), 3100);
    ASSERT_TRUE(inc3.has_value());
    EXPECT_EQ(*inc3, 2);

    auto cached = fx->redis->GetUnread(merchant, conv.Id());
    ASSERT_TRUE(cached.has_value());
    ASSERT_TRUE(cached->has_value());
    EXPECT_EQ(**cached, 2);

    // Full use-case round-trip wired to real Postgres + Valkey.
    auto broadcaster = std::make_shared<RecordingBroadcaster>();
    app::SendMessage send(fx->conversations, fx->messages, broadcaster, fx->redis, fx->ids, fx->clock);
    app::MarkConversationRead mark_read(
        fx->conversations,
        fx->messages,
        fx->read_states,
        broadcaster,
        fx->redis,
        fx->clock
    );
    app::ListConversations list_conversations(fx->conversations, fx->read_states, fx->redis);

    const auto sent = send.Execute(buyer.Value(), conv.Id().Value(), "uc-cmsg-1", "live postgres + valkey");
    ASSERT_TRUE(sent.has_value());
    EXPECT_FALSE(sent->duplicate);

    const auto sent_dup = send.Execute(buyer.Value(), conv.Id().Value(), "uc-cmsg-1", "live postgres + valkey");
    ASSERT_TRUE(sent_dup.has_value());
    EXPECT_TRUE(sent_dup->duplicate);
    EXPECT_EQ(sent_dup->message.Id(), sent->message.Id());

    const auto marked = mark_read.Execute(merchant.Value(), conv.Id().Value(), sent->message.Id().Value());
    ASSERT_TRUE(marked.has_value());
    EXPECT_TRUE(marked->advanced);
    EXPECT_EQ(marked->unread_count, 0);

    auto synced_unread = fx->redis->GetUnread(merchant, conv.Id());
    ASSERT_TRUE(synced_unread.has_value());
    ASSERT_TRUE(synced_unread->has_value());
    EXPECT_EQ(**synced_unread, 0);

    const auto inbox = list_conversations.Execute(merchant.Value(), 10);
    ASSERT_TRUE(inbox.has_value());
    ASSERT_EQ(inbox->size(), 1u);
    EXPECT_EQ((*inbox)[0].unread_count, 0);
    ASSERT_TRUE((*inbox)[0].last_read_message.has_value());
    EXPECT_EQ(*(*inbox)[0].last_read_message, sent->message.Id());
}

}  // namespace
}  // namespace communication::integration

int main(int argc, char** argv) {
    QCoreApplication qt(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
