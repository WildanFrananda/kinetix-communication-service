#include <memory>
#include <optional>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "app/ListConversations.hpp"
#include "support/MockConversationRepository.hpp"
#include "support/MockPresenceAndUnreadStore.hpp"
#include "support/MockReadStateRepository.hpp"
#include "support/Sample.hpp"

namespace communication::app {
namespace {

using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

class ListConversationsTest : public ::testing::Test {
  protected:
    std::shared_ptr<NiceMock<communication::testing::MockConversationRepository>> conversations_ =
        std::make_shared<NiceMock<communication::testing::MockConversationRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockReadStateRepository>> read_states_ =
        std::make_shared<NiceMock<communication::testing::MockReadStateRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockPresenceAndUnreadStore>> presence_unread_ =
        std::make_shared<NiceMock<communication::testing::MockPresenceAndUnreadStore>>();

    ListConversations Subject() {
        return ListConversations(conversations_, read_states_, presence_unread_);
    }
};

TEST_F(ListConversationsTest, AsksOnlyForTheRequestersOwnConversationsWithUnreadAndPresence) {
    EXPECT_CALL(
        *conversations_,
        ListFor(communication::testing::Principal("buyer"), ListConversations::kDefaultPage)
    )
        .WillOnce(Return(std::vector<domain::Conversation>{
            communication::testing::Conversation("conv-1", "buyer", "merchant")
        }));
    EXPECT_CALL(*read_states_, FindForPrincipal(_, _))
        .WillOnce(Return(std::vector<ports::ConversationReadSnapshot>{
            ports::ConversationReadSnapshot{
                .conversation = communication::testing::ConversationId("conv-1"),
                .last_read_message = communication::testing::MessageId("msg-2"),
                .unread_count = 4,
                .watermark_ms = 1'700'000'000'000,
            }
        }));
    EXPECT_CALL(
        *presence_unread_,
        GetUnread(
            communication::testing::Principal("buyer"),
            communication::testing::ConversationId("conv-1")
        )
    )
        .WillOnce(Return(std::optional<std::int64_t>{}));
    EXPECT_CALL(
        *presence_unread_,
        SetUnread(
            communication::testing::Principal("buyer"),
            communication::testing::ConversationId("conv-1"),
            4,
            1'700'000'000'000
        )
    )
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));
    EXPECT_CALL(*presence_unread_, IsOnline(communication::testing::Principal("merchant")))
        .WillOnce(Return(true));

    const auto listed = Subject().Execute("buyer", 0);

    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 1U);
    EXPECT_EQ(listed->front().conversation.Id(), communication::testing::ConversationId("conv-1"));
    EXPECT_EQ(listed->front().unread_count, 4);
    ASSERT_TRUE(listed->front().last_read_message.has_value());
    EXPECT_EQ(*listed->front().last_read_message, communication::testing::MessageId("msg-2"));
    EXPECT_TRUE(listed->front().counterpart_online);
}

TEST_F(ListConversationsTest, StopsRedisEnrichmentAfterFirstDependencyFailure) {
    EXPECT_CALL(*conversations_, ListFor(_, _))
        .WillOnce(Return(std::vector<domain::Conversation>{
            communication::testing::Conversation("conv-1", "buyer", "merchant-1"),
            communication::testing::Conversation("conv-2", "buyer", "merchant-2"),
        }));
    EXPECT_CALL(*read_states_, FindForPrincipal(_, _))
        .WillOnce(Return(std::vector<ports::ConversationReadSnapshot>{
            ports::ConversationReadSnapshot{
                .conversation = communication::testing::ConversationId("conv-1"),
                .last_read_message = std::nullopt,
                .unread_count = 3,
                .watermark_ms = 1'700'000'000'000,
            },
            ports::ConversationReadSnapshot{
                .conversation = communication::testing::ConversationId("conv-2"),
                .last_read_message = std::nullopt,
                .unread_count = 1,
                .watermark_ms = 1'700'000'000'000,
            },
        }));

    EXPECT_CALL(*presence_unread_, GetUnread(_, _))
        .Times(1)
        .WillOnce(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));
    EXPECT_CALL(*presence_unread_, SetUnread(_, _, _, _)).Times(0);
    EXPECT_CALL(*presence_unread_, IsOnline(_)).Times(0);

    const auto listed = Subject().Execute("buyer", 0);

    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 2U);
    EXPECT_EQ((*listed)[0].unread_count, 3);
    EXPECT_FALSE((*listed)[0].counterpart_online);
    EXPECT_EQ((*listed)[1].unread_count, 1);
    EXPECT_FALSE((*listed)[1].counterpart_online);
}

TEST_F(ListConversationsTest, CapsThePage) {
    EXPECT_CALL(*conversations_, ListFor(_, ListConversations::kMaxPage))
        .WillOnce(Return(std::vector<domain::Conversation>{}));

    EXPECT_TRUE(Subject().Execute("buyer", 1'000'000).has_value());
}

TEST_F(ListConversationsTest, RefusesAPrincipalItCannotParse) {
    EXPECT_CALL(*conversations_, ListFor(_, _)).Times(0);

    const auto refused = Subject().Execute("  ", 0);

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kMalformedInput);
}

TEST_F(ListConversationsTest, ReportsAFailureRatherThanAnEmptyInbox) {
    ON_CALL(*conversations_, ListFor(_, _))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    const auto refused = Subject().Execute("buyer", 0);

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

}  // namespace
}  // namespace communication::app
