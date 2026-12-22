#include <memory>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "app/SendMessage.hpp"
#include "support/CountingIdentifierSource.hpp"
#include "support/FixedClock.hpp"
#include "support/MockConversationRepository.hpp"
#include "support/MockMessageBroadcaster.hpp"
#include "support/MockMessageRepository.hpp"
#include "support/MockPresenceAndUnreadStore.hpp"
#include "support/Sample.hpp"

namespace communication::app {
namespace {

using communication::testing::kNoon;
using ::testing::_;
using ::testing::InSequence;
using ::testing::NiceMock;
using ::testing::Return;

class SendMessageTest : public ::testing::Test {
  protected:
    std::shared_ptr<NiceMock<communication::testing::MockConversationRepository>> conversations_ =
        std::make_shared<NiceMock<communication::testing::MockConversationRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockMessageRepository>> messages_ =
        std::make_shared<NiceMock<communication::testing::MockMessageRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockMessageBroadcaster>> broadcaster_ =
        std::make_shared<NiceMock<communication::testing::MockMessageBroadcaster>>();
    std::shared_ptr<NiceMock<communication::testing::MockPresenceAndUnreadStore>> presence_unread_ =
        std::make_shared<NiceMock<communication::testing::MockPresenceAndUnreadStore>>();
    std::shared_ptr<communication::testing::CountingIdentifierSource> identifiers_ =
        std::make_shared<communication::testing::CountingIdentifierSource>();
    std::shared_ptr<communication::testing::FixedClock> clock_ =
        std::make_shared<communication::testing::FixedClock>(kNoon);

    SendMessage Subject() {
        return SendMessage(
            conversations_,
            messages_,
            broadcaster_,
            presence_unread_,
            identifiers_,
            clock_
        );
    }

    void ConversationExists() {
        ON_CALL(*conversations_, FindById(_))
            .WillByDefault(Return(std::optional<domain::Conversation>{
                communication::testing::Conversation("conv-1", "buyer", "merchant")
            }));
    }

    void StorageAcceptsNew() {
        ON_CALL(*messages_, Append(_))
            .WillByDefault([](const domain::Message& candidate) {
                return std::expected<ports::AppendResult, domain::CommunicationError>{
                    ports::AppendResult{.message = candidate, .created = true}
                };
            });
    }

    void BroadcastWorks() {
        ON_CALL(*broadcaster_, Publish(_, _))
            .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
    }

    void CacheWorks() {
        ON_CALL(*presence_unread_, TouchPresence(_))
            .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));
        ON_CALL(*presence_unread_, IncrementUnread(_, _, _))
            .WillByDefault(Return(std::expected<std::int64_t, domain::CommunicationError>{1}));
    }
};

TEST_F(SendMessageTest, StoresTheMessageUpdatesCounterpartUnreadAndSaysItWentOut) {
    ConversationExists();
    StorageAcceptsNew();
    BroadcastWorks();
    CacheWorks();

    EXPECT_CALL(*presence_unread_, TouchPresence(communication::testing::Principal("buyer")))
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));
    EXPECT_CALL(
        *presence_unread_,
        IncrementUnread(
            communication::testing::Principal("merchant"),
            communication::testing::ConversationId("conv-1"),
            _
        )
    )
        .WillOnce(Return(std::expected<std::int64_t, domain::CommunicationError>{1}));

    const auto sent = Subject().Execute("buyer", "conv-1", "cmsg-1", "Is this still available?");

    ASSERT_TRUE(sent.has_value());
    EXPECT_TRUE(sent->broadcast);
    EXPECT_FALSE(sent->duplicate);
    EXPECT_EQ(sent->message.Id(), communication::testing::MessageId("msg-1"));
    EXPECT_EQ(sent->message.BelongsTo(), communication::testing::ConversationId("conv-1"));
    EXPECT_EQ(sent->message.Sender(), communication::testing::Principal("buyer"));
    EXPECT_EQ(sent->message.ClientId(), communication::testing::ClientMsgId("cmsg-1"));
    EXPECT_EQ(sent->message.Body().Value(), "Is this still available?");
    EXPECT_EQ(sent->message.SentAt(), kNoon);
}

TEST_F(SendMessageTest, StoresBeforeItBroadcasts) {
    ConversationExists();
    BroadcastWorks();
    CacheWorks();

    InSequence ordered;
    EXPECT_CALL(*messages_, Append(_))
        .WillOnce([](const domain::Message& candidate) {
            return std::expected<ports::AppendResult, domain::CommunicationError>{
                ports::AppendResult{.message = candidate, .created = true}
            };
        });
    EXPECT_CALL(*broadcaster_, Publish(_, _))
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));

    EXPECT_TRUE(Subject().Execute("buyer", "conv-1", "cmsg-1", "hello").has_value());
}

TEST_F(SendMessageTest, DuplicateClientMessageIdReturnsStoredMessageWithoutReincrementingUnread) {
    ConversationExists();
    BroadcastWorks();
    const auto stored =
        communication::testing::Message("msg-original", "conv-1", "buyer", "cmsg-1", "hello");
    EXPECT_CALL(*messages_, Append(_))
        .WillOnce(Return(ports::AppendResult{.message = stored, .created = false}));
    EXPECT_CALL(*presence_unread_, IncrementUnread(_, _, _)).Times(0);

    const auto sent = Subject().Execute("buyer", "conv-1", "cmsg-1", "hello");

    ASSERT_TRUE(sent.has_value());
    EXPECT_TRUE(sent->duplicate);
    EXPECT_EQ(sent->message.Id(), communication::testing::MessageId("msg-original"));
}

TEST_F(SendMessageTest, RefusesDuplicateClientMessageIdBoundToAnotherConversation) {
    ConversationExists();
    const auto foreign =
        communication::testing::Message("msg-other", "conv-other", "buyer", "cmsg-1", "hello");
    EXPECT_CALL(*messages_, Append(_))
        .WillOnce(Return(ports::AppendResult{.message = foreign, .created = false}));
    EXPECT_CALL(*broadcaster_, Publish(_, _)).Times(0);

    const auto refused = Subject().Execute("buyer", "conv-1", "cmsg-1", "hello");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kMalformedInput);
}

TEST_F(SendMessageTest, SucceedsEvenWhenRedisCacheIsUnavailable) {
    ConversationExists();
    StorageAcceptsNew();
    BroadcastWorks();
    ON_CALL(*presence_unread_, TouchPresence(_))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));
    ON_CALL(*presence_unread_, IncrementUnread(_, _, _))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    const auto sent = Subject().Execute("buyer", "conv-1", "cmsg-1", "hello");

    ASSERT_TRUE(sent.has_value());
    EXPECT_TRUE(sent->broadcast);
}

TEST_F(SendMessageTest, SucceedsButReportsWhenTheLiveBroadcastFails) {
    ConversationExists();
    StorageAcceptsNew();
    CacheWorks();
    ON_CALL(*broadcaster_, Publish(_, _))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    const auto sent = Subject().Execute("buyer", "conv-1", "cmsg-1", "hello");

    ASSERT_TRUE(sent.has_value());
    EXPECT_FALSE(sent->broadcast);
}

TEST_F(SendMessageTest, DoesNotBroadcastWhatItCouldNotStore) {
    ConversationExists();
    ON_CALL(*messages_, Append(_))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));
    EXPECT_CALL(*broadcaster_, Publish(_, _)).Times(0);
    EXPECT_CALL(*presence_unread_, IncrementUnread(_, _, _)).Times(0);

    const auto refused = Subject().Execute("buyer", "conv-1", "cmsg-1", "hello");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

TEST_F(SendMessageTest, RefusesAPrincipalWhoIsNotAParty) {
    ConversationExists();
    EXPECT_CALL(*messages_, Append(_)).Times(0);

    const auto refused = Subject().Execute("stranger", "conv-1", "cmsg-1", "hello");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kNotAParticipant);
}

TEST_F(SendMessageTest, RefusesAConversationThatDoesNotExist) {
    ON_CALL(*conversations_, FindById(_))
        .WillByDefault(Return(std::optional<domain::Conversation>{}));

    const auto refused = Subject().Execute("buyer", "conv-nowhere", "cmsg-1", "hello");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kConversationNotFound);
}

TEST_F(SendMessageTest, RefusesAnEmptyMessageOrEmptyClientMessageId) {
    ConversationExists();
    EXPECT_CALL(*messages_, Append(_)).Times(0);

    EXPECT_EQ(
        Subject().Execute("buyer", "conv-1", "cmsg-1", "   ").error(),
        domain::CommunicationError::kMalformedInput
    );
    EXPECT_EQ(
        Subject().Execute("buyer", "conv-1", "   ", "hello").error(),
        domain::CommunicationError::kMalformedInput
    );
}

TEST_F(SendMessageTest, RefusesBeforeTouchingStorageWhenTheInputIsMalformed) {
    EXPECT_CALL(*conversations_, FindById(_)).Times(0);

    EXPECT_EQ(
        Subject().Execute("", "conv-1", "cmsg-1", "hello").error(),
        domain::CommunicationError::kMalformedInput
    );
}

TEST_F(SendMessageTest, ReportsAFailureToLoadTheConversation) {
    ON_CALL(*conversations_, FindById(_))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    const auto refused = Subject().Execute("buyer", "conv-1", "cmsg-1", "hello");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

}  // namespace
}  // namespace communication::app
