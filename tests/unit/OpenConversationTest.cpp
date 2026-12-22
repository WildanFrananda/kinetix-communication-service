#include <memory>
#include <optional>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "app/OpenConversation.hpp"
#include "support/CountingIdentifierSource.hpp"
#include "support/FixedClock.hpp"
#include "support/MockConversationRepository.hpp"
#include "support/MockPresenceAndUnreadStore.hpp"
#include "support/MockPrincipalDirectory.hpp"
#include "support/MockReadStateRepository.hpp"
#include "support/Sample.hpp"

namespace communication::app {
namespace {

using communication::testing::kNoon;
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

class OpenConversationTest : public ::testing::Test {
  protected:
    std::shared_ptr<NiceMock<communication::testing::MockConversationRepository>> conversations_ =
        std::make_shared<NiceMock<communication::testing::MockConversationRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockPrincipalDirectory>> directory_ =
        std::make_shared<NiceMock<communication::testing::MockPrincipalDirectory>>();
    std::shared_ptr<NiceMock<communication::testing::MockReadStateRepository>> read_states_ =
        std::make_shared<NiceMock<communication::testing::MockReadStateRepository>>();
    std::shared_ptr<NiceMock<communication::testing::MockPresenceAndUnreadStore>> presence_unread_ =
        std::make_shared<NiceMock<communication::testing::MockPresenceAndUnreadStore>>();
    std::shared_ptr<communication::testing::CountingIdentifierSource> identifiers_ =
        std::make_shared<communication::testing::CountingIdentifierSource>();
    std::shared_ptr<communication::testing::FixedClock> clock_ =
        std::make_shared<communication::testing::FixedClock>(kNoon);

    OpenConversation Subject() {
        return OpenConversation(
            conversations_,
            directory_,
            read_states_,
            presence_unread_,
            identifiers_,
            clock_
        );
    }

    void NoExistingConversation() {
        ON_CALL(*conversations_, FindBetween(_, _, _))
            .WillByDefault(Return(std::optional<domain::Conversation>{}));
    }

    void EverybodyExists() {
        ON_CALL(*directory_, Exists(_)).WillByDefault(Return(true));
        ON_CALL(*read_states_, FindForPrincipal(_, _))
            .WillByDefault(Return(std::vector<ports::ConversationReadSnapshot>{}));
        ON_CALL(*presence_unread_, IsOnline(_)).WillByDefault(Return(false));
    }
};

TEST_F(OpenConversationTest, MintsAConversationWhenTheTwoHaveNoneYet) {
    NoExistingConversation();
    EverybodyExists();
    EXPECT_CALL(*conversations_, Save(_))
        .WillOnce(Return(std::expected<void, domain::CommunicationError>{}));

    const auto opened = Subject().Execute("buyer", "merchant", "");

    ASSERT_TRUE(opened.has_value());
    EXPECT_EQ(opened->conversation.Id(), communication::testing::ConversationId("conv-1"));
    EXPECT_EQ(opened->conversation.First(), communication::testing::Principal("buyer"));
    EXPECT_EQ(opened->conversation.Second(), communication::testing::Principal("merchant"));
    EXPECT_EQ(opened->conversation.StartedAt(), kNoon);
    EXPECT_EQ(opened->unread_count, 0);
}

TEST_F(OpenConversationTest, HandsBackTheExistingConversationWithReadStateAndPresence) {
    EverybodyExists();
    const auto already = communication::testing::Conversation("conv-existing", "buyer", "merchant");
    EXPECT_CALL(*conversations_, FindBetween(_, _, _))
        .WillOnce(Return(std::optional<domain::Conversation>{already}));
    EXPECT_CALL(*conversations_, Save(_)).Times(0);
    EXPECT_CALL(*read_states_, FindForPrincipal(_, _))
        .WillOnce(Return(std::vector<ports::ConversationReadSnapshot>{
            ports::ConversationReadSnapshot{
                .conversation = communication::testing::ConversationId("conv-existing"),
                .last_read_message = communication::testing::MessageId("msg-4"),
                .unread_count = 3,
            }
        }));
    EXPECT_CALL(*presence_unread_, IsOnline(communication::testing::Principal("merchant")))
        .WillOnce(Return(true));

    const auto opened = Subject().Execute("buyer", "merchant", "");

    ASSERT_TRUE(opened.has_value());
    EXPECT_EQ(opened->conversation.Id(), communication::testing::ConversationId("conv-existing"));
    EXPECT_EQ(opened->unread_count, 3);
    ASSERT_TRUE(opened->last_read_message.has_value());
    EXPECT_EQ(*opened->last_read_message, communication::testing::MessageId("msg-4"));
    EXPECT_TRUE(opened->counterpart_online);
}

TEST_F(OpenConversationTest, DoesNotAskIdentityWhenTheConversationAlreadyExists) {
    EverybodyExists();
    const auto already = communication::testing::Conversation("conv-existing", "buyer", "merchant");
    ON_CALL(*conversations_, FindBetween(_, _, _))
        .WillByDefault(Return(std::optional<domain::Conversation>{already}));
    EXPECT_CALL(*directory_, Exists(_)).Times(0);

    EXPECT_TRUE(Subject().Execute("buyer", "merchant", "").has_value());
}

TEST_F(OpenConversationTest, RemembersTheOrderWhenOneIsGiven) {
    NoExistingConversation();
    EverybodyExists();
    ON_CALL(*conversations_, Save(_))
        .WillByDefault(Return(std::expected<void, domain::CommunicationError>{}));

    const auto opened = Subject().Execute("buyer", "merchant", "KNX-20260921-7QF3");

    ASSERT_TRUE(opened.has_value());
    ASSERT_TRUE(opened->conversation.AboutOrder().has_value());
    EXPECT_EQ(opened->conversation.AboutOrder()->Value(), "KNX-20260921-7QF3");
}

TEST_F(OpenConversationTest, RefusesAnOrderThatIsPresentButUnusable) {
    const auto refused = Subject().Execute("buyer", "merchant", "\x1b[31m");
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kMalformedInput);
}

TEST_F(OpenConversationTest, RefusesAPrincipalItCannotParse) {
    EXPECT_EQ(
        Subject().Execute("", "merchant", "").error(),
        domain::CommunicationError::kMalformedInput
    );
    EXPECT_EQ(
        Subject().Execute("buyer", "   ", "").error(),
        domain::CommunicationError::kMalformedInput
    );
}

TEST_F(OpenConversationTest, RefusesAConversationWithOneself) {
    NoExistingConversation();
    EverybodyExists();
    const auto refused = Subject().Execute("buyer", "buyer", "");
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kConversationWithSelf);
}

TEST_F(OpenConversationTest, RefusesWhenIdentityDoesNotKnowTheCounterpart) {
    NoExistingConversation();
    EXPECT_CALL(*directory_, Exists(communication::testing::Principal("buyer")))
        .WillOnce(Return(true));
    EXPECT_CALL(*directory_, Exists(communication::testing::Principal("ghost")))
        .WillOnce(Return(false));
    EXPECT_CALL(*conversations_, Save(_)).Times(0);

    const auto refused = Subject().Execute("buyer", "ghost", "");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kUnknownPrincipal);
}

TEST_F(OpenConversationTest, ChecksTheRequesterToo) {
    NoExistingConversation();
    EXPECT_CALL(*directory_, Exists(communication::testing::Principal("ghost")))
        .WillOnce(Return(false));

    const auto refused = Subject().Execute("ghost", "merchant", "");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kUnknownPrincipal);
}

TEST_F(OpenConversationTest, FailsRatherThanGuessingWhenIdentityIsUnreachable) {
    NoExistingConversation();
    ON_CALL(*directory_, Exists(_))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));
    EXPECT_CALL(*conversations_, Save(_)).Times(0);

    const auto refused = Subject().Execute("buyer", "merchant", "");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

TEST_F(OpenConversationTest, ReportsAFailureToSave) {
    NoExistingConversation();
    EverybodyExists();
    ON_CALL(*conversations_, Save(_))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    const auto refused = Subject().Execute("buyer", "merchant", "");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

TEST_F(OpenConversationTest, UsesTheWinnersConversationWhenTwoDevicesOpenAtTheSameInstant) {
    const auto theirs = communication::testing::Conversation("conv-theirs", "buyer", "merchant");
    EverybodyExists();
    EXPECT_CALL(*conversations_, FindBetween(_, _, _))
        .WillOnce(Return(std::optional<domain::Conversation>{}))
        .WillOnce(Return(std::optional<domain::Conversation>{theirs}));
    EXPECT_CALL(*conversations_, Save(_))
        .WillOnce(Return(std::unexpected(domain::CommunicationError::kConversationAlreadyExists)));

    const auto opened = Subject().Execute("buyer", "merchant", "");

    ASSERT_TRUE(opened.has_value());
    EXPECT_EQ(opened->conversation.Id(), communication::testing::ConversationId("conv-theirs"));
}

TEST_F(OpenConversationTest, RefusesToInventAnAnswerWhenTheWriteAndTheReadDisagree) {
    EverybodyExists();
    EXPECT_CALL(*conversations_, FindBetween(_, _, _))
        .WillOnce(Return(std::optional<domain::Conversation>{}))
        .WillOnce(Return(std::optional<domain::Conversation>{}));
    ON_CALL(*conversations_, Save(_))
        .WillByDefault(
            Return(std::unexpected(domain::CommunicationError::kConversationAlreadyExists))
        );

    const auto refused = Subject().Execute("buyer", "merchant", "");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

TEST_F(OpenConversationTest, ReportsAFailureToLookForAnExistingConversation) {
    ON_CALL(*conversations_, FindBetween(_, _, _))
        .WillByDefault(Return(std::unexpected(domain::CommunicationError::kDependencyUnavailable)));

    const auto refused = Subject().Execute("buyer", "merchant", "");

    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), domain::CommunicationError::kDependencyUnavailable);
}

}  // namespace
}  // namespace communication::app
