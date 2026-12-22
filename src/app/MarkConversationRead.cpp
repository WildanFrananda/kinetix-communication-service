#include "app/MarkConversationRead.hpp"

#include <utility>

#include "domain/ConversationId.hpp"
#include "domain/MessageId.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::CommunicationError;
using domain::ConversationId;
using domain::MessageId;
using domain::PrincipalId;

MarkConversationRead::MarkConversationRead(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::IMessageRepository> messages,
    std::shared_ptr<ports::IReadStateRepository> read_states,
    std::shared_ptr<ports::IMessageBroadcaster> broadcaster,
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
    std::shared_ptr<ports::IClock> clock
) : conversations_(std::move(conversations)),
    messages_(std::move(messages)),
    read_states_(std::move(read_states)),
    broadcaster_(std::move(broadcaster)),
    presence_unread_(std::move(presence_unread)),
    clock_(std::move(clock)) {}

std::expected<MarkedRead, CommunicationError> MarkConversationRead::Execute(
    std::string_view reader,
    std::string_view conversation,
    std::string_view last_read_message_id
) {
    const auto who = PrincipalId::From(reader);
    const auto where = ConversationId::From(conversation);
    const auto up_to = MessageId::From(last_read_message_id);
    if (!who || !where || !up_to) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found_conversation = conversations_->FindById(*where);
    if (!found_conversation) {
        return std::unexpected(found_conversation.error());
    }
    if (!found_conversation->has_value()) {
        return std::unexpected(CommunicationError::kConversationNotFound);
    }
    const auto& thread = **found_conversation;

    if (!thread.Includes(*who)) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }

    auto found_message = messages_->FindInConversation(thread.Id(), *up_to);
    if (!found_message) {
        return std::unexpected(found_message.error());
    }
    if (!found_message->has_value()) {
        return std::unexpected(CommunicationError::kMessageNotFound);
    }

    auto advanced = read_states_->Advance(thread.Id(), *who, **found_message, clock_->Now());
    if (!advanced) {
        return std::unexpected(advanced.error());
    }

    static_cast<void>(presence_unread_->TouchPresence(*who));
    static_cast<void>(presence_unread_->SetUnread(
        *who,
        thread.Id(),
        advanced->unread_count,
        advanced->last_read_sent_at_ms
    ));

    bool receipt_broadcast = false;
    if (advanced->advanced || advanced->receipt_pending) {
        const auto published =
            broadcaster_->PublishReadReceipt(thread, advanced->state, advanced->unread_count);
        if (!published) {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
        receipt_broadcast = true;
        static_cast<void>(read_states_->MarkReceiptPublished(
            thread.Id(),
            *who,
            advanced->state.LastReadMessage()
        ));
    }

    return MarkedRead{
        .state = std::move(advanced->state),
        .unread_count = advanced->unread_count,
        .advanced = advanced->advanced,
        .receipt_broadcast = receipt_broadcast,
    };
}

}  // namespace communication::app
