#include <memory>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "app/MarkConversationRead.hpp"
#include "support/FixedClock.hpp"
#include "support/MockConversationRepository.hpp"
#include "support/MockMessageBroadcaster.hpp"
#include "support/MockMessageRepository.hpp"
#include "support/MockPresenceAndUnreadStore.hpp"
#include "support/MockReadStateRepository.hpp"
#include "support/Sample.hpp"

namespace communication::app {
namespace {

using communication::testing::kNoon;
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

class MarkConversationReadTest : public ::testing::Test {
  protected:
    std::shared_ptr<NiceMock<communication::testing::MockConversationRepository>> conversations_ =
        std::make_shared<NiceMock<communication::testing::MockConversationRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockMessageRepository>> messages_ =
        std::make_shared<NiceMock<communication::testing::MockMessageRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockReadStateRepository>> read_states_ =
        std::make_shared<NiceMock<communication::testing::MockReadStateRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockMessageBroadcaster>> broadcaster_ =
        std::make_shared<NiceMock<communication::testing::MockMessageBroadcaster>>();
    std::shared_ptr<NiceMock<communication::testing::MockPresenceAndUnreadStore>> presence_unread_ =
        std::make_shared<NiceMock<communication::testing::MockPresenceAndUnreadStore>>();
    std::shared_ptr<communication::testing::FixedClock> clock_ =
        std::make_shared<communication::testing::FixedClock>(kNoon);

    MarkConversationRead Subject() {
        return MarkConversationRead(
            conversations_,
            messages_,
            read_states_,
            broadcaster_,
            presence_unread_,
            clock_
        );
    }

    void ConversationExists() {
        ON_CALL(*conversations_, FindById(_))
            .WillByDefault(Return(std::optional<domain::Conversation>{
                communication::testing::Conversation("conv-1", "buyer", "merchant")
            }));
    }

    void MessageExists() {
        ON_CALL(*messages_, FindInConversation(_, _))
            .WillByDefault(Return(std::optional<domain::Message>{
                communication::testing::Message("msg-5", "conv-1", "merchant", "cmsg-5", "shipped")
            }));
    }

    void CacheWorks() {
        ON_CALL(*presence_unread_, TouchPresence(_))
            .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
        ON_CALL(*presence_unread_, SetUnread(_, _, _, _))
            .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
        ON_CALL(*read_states_, MarkReceiptPublished(_, _, _))
            .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    }
};

TEST_F(MarkConversationReadTest, AdvancesReadCursorSyncsExactUnreadAndBroadcastsReceipt) {
    ConversationExists();
    MessageExists();
    CacheWorks();

    const domain::ReadState committed(
        communication::testing::ConversationId("conv-1"),
        communication::testing::Principal("buyer"),
        communication::testing::MessageId("msg-5"),
        kNoon
    );
    EXPECT_CALL(*read_states_, Advance(_, _, _, kNoon))
        .WillOnce(Return(ports::ReadAdvanceResult{
            .state = committed,
            .advanced = true,
            .receipt_pending = true,
            .unread_count = 2,
            .last_read_sent_at_ms = 1'700'000'000'000,
        }));
    EXPECT_CALL(
        *presence_unread_,
        SetUnread(
            communication::testing::Principal("buyer"),
            communication::testing::ConversationId("conv-1"),
            2,
            1'700'000'000'000
        )
    )
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));
    EXPECT_CALL(*broadcaster_, PublishReadReceipt(_, committed, 2))
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));
    EXPECT_CALL(
        *read_states_,
        MarkReceiptPublished(
            communication::testing::ConversationId("conv-1"),
            communication::testing::Principal("buyer"),
            communication::testing::MessageId("msg-5")
        )
    )
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));

    const auto result = Subject().Execute("buyer", "conv-1", "msg-5");

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->advanced);
    EXPECT_TRUE(result->receipt_broadcast);
    EXPECT_EQ(result->unread_count, 2);
    EXPECT_EQ(result->state.LastReadMessage(), communication::testing::MessageId("msg-5"));
}

TEST_F(MarkConversationReadTest, StaleOrDuplicateCursorDoesNotBroadcastReceipt) {
    ConversationExists();
    MessageExists();
    CacheWorks();

    const domain::ReadState existing(
        communication::testing::ConversationId("conv-1"),
        communication::testing::Principal("buyer"),
        communication::testing::MessageId("msg-9"),
        kNoon
    );
    EXPECT_CALL(*read_states_, Advance(_, _, _, kNoon))
        .WillOnce(Return(ports::ReadAdvanceResult{
            .state = existing,
            .advanced = false,
            .receipt_pending = false,
            .unread_count = 0,
            .last_read_sent_at_ms = 1'700'000'000'000,
        }));
    EXPECT_CALL(*broadcaster_, PublishReadReceipt(_, _, _)).Times(0);

    const auto result = Subject().Execute("buyer", "conv-1", "msg-5");

    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->advanced);
    EXPECT_FALSE(result->receipt_broadcast);
    EXPECT_EQ(result->state.LastReadMessage(), communication::testing::MessageId("msg-9"));
}

TEST_F(MarkConversationReadTest, RetriesPendingReceiptWhenBroadcasterFailsThenRecovers) {
    ConversationExists();
    MessageExists();
    CacheWorks();

    const domain::ReadState committed(
        communication::testing::ConversationId("conv-1"),
        communication::testing::Principal("buyer"),
        communication::testing::MessageId("msg-5"),
        kNoon
    );

    EXPECT_CALL(*read_states_, Advance(_, _, _, kNoon))
        .WillOnce(Return(ports::ReadAdvanceResult{
            .state = committed,
            .advanced = true,
            .receipt_pending = true,
            .unread_count = 0,
            .last_read_sent_at_ms = 1'700'000'000'000,
        }))
        .WillOnce(Return(ports::ReadAdvanceResult{
            .state = committed,
            .advanced = false,
            .receipt_pending = true,
            .unread_count = 0,
            .last_read_sent_at_ms = 1'700'000'000'000,
        }));

    EXPECT_CALL(*broadcaster_, PublishReadReceipt(_, committed, 0))
        .WillOnce(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)))
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));

    EXPECT_CALL(
        *read_states_,
        MarkReceiptPublished(
            communication::testing::ConversationId("conv-1"),
            communication::testing::Principal("buyer"),
            communication::testing::MessageId("msg-5")
        )
    )
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));

    const auto first = Subject().Execute("buyer", "conv-1", "msg-5");
    ASSERT_FALSE(first.has_value());
    EXPECT_EQ(first.error(), domain::CommunicationError::kDependencyUnavailable);

    const auto retry = Subject().Execute("buyer", "conv-1", "msg-5");
    ASSERT_TRUE(retry.has_value());
    EXPECT_FALSE(retry->advanced);
    EXPECT_TRUE(retry->receipt_broadcast);
}

TEST_F(MarkConversationReadTest, RefusesNonParticipantEvenWhenConversationExists) {
    ConversationExists();
    EXPECT_CALL(*messages_, FindInConversation(_, _)).Times(0);
    EXPECT_CALL(*read_states_, Advance(_, _, _, _)).Times(0);

    const auto refused = Subject().Execute("stranger", "conv-1", "msg-5");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kNotAParticipant);
}

TEST_F(MarkConversationReadTest, RefusesMessageNotBelongingToConversation) {
    ConversationExists();
    ON_CALL(*messages_, FindInConversation(_, _))
        .WillByDefault(Return(std::optional<domain::Message>{}));
    EXPECT_CALL(*read_states_, Advance(_, _, _, _)).Times(0);

    const auto refused = Subject().Execute("buyer", "conv-1", "msg-foreign");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kMessageNotFound);
}

TEST_F(MarkConversationReadTest, PropagatesDatabaseOutageSoConsumerWithholdsPuback) {
    ConversationExists();
    MessageExists();
    ON_CALL(*read_states_, Advance(_, _, _, _))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));
    EXPECT_CALL(*broadcaster_, PublishReadReceipt(_, _, _)).Times(0);

    const auto refused = Subject().Execute("buyer", "conv-1", "msg-5");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

TEST_F(MarkConversationReadTest, RefusesMalformedInputsBeforeTouchingStorage) {
    EXPECT_CALL(*conversations_, FindById(_)).Times(0);

    EXPECT_EQ(
        Subject().Execute("", "conv-1", "msg-5").error(),
        domain::CommunicationError::kMalformedInput
    );
    EXPECT_EQ(
        Subject().Execute("buyer", "  ", "msg-5").error(),
        domain::CommunicationError::kMalformedInput
    );
    EXPECT_EQ(
        Subject().Execute("buyer", "conv-1", "").error(),
        domain::CommunicationError::kMalformedInput
    );
}

}  // namespace
}  // namespace communication::app
