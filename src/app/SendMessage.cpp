#include "app/SendMessage.hpp"

#include <utility>

#include "domain/ClientMessageId.hpp"
#include "domain/ConversationId.hpp"
#include "domain/Message.hpp"
#include "domain/MessageBody.hpp"
#include "domain/PrincipalId.hpp"

namespace communication::app {

using domain::ClientMessageId;
using domain::CommunicationError;
using domain::ConversationId;
using domain::Message;
using domain::MessageBody;
using domain::PrincipalId;

SendMessage::SendMessage(
    std::shared_ptr<ports::IConversationRepository> conversations,
    std::shared_ptr<ports::IMessageRepository> messages,
    std::shared_ptr<ports::IMessageBroadcaster> broadcaster,
    std::shared_ptr<ports::IPresenceAndUnreadStore> presence_unread,
    std::shared_ptr<ports::IIdentifierSource> identifiers,
    std::shared_ptr<ports::IClock> clock
) : conversations_(std::move(conversations)),
    messages_(std::move(messages)),
    broadcaster_(std::move(broadcaster)),
    presence_unread_(std::move(presence_unread)),
    identifiers_(std::move(identifiers)),
    clock_(std::move(clock)) {}

std::expected<SentMessage, CommunicationError> SendMessage::Execute(
    std::string_view sender,
    std::string_view conversation,
    std::string_view client_msg_id,
    std::string_view body
) {
    const auto from = PrincipalId::From(sender);
    const auto where = ConversationId::From(conversation);
    const auto client_id = ClientMessageId::From(client_msg_id);
    const auto what = MessageBody::From(body);
    if (!from || !where || !client_id || !what) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    auto found = conversations_->FindById(*where);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!found->has_value()) {
        return std::unexpected(CommunicationError::kConversationNotFound);
    }
    const auto& thread = **found;

    if (!thread.Includes(*from)) {
        return std::unexpected(CommunicationError::kNotAParticipant);
    }

    const Message candidate(
        identifiers_->NewMessageId(),
        thread.Id(),
        *from,
        *client_id,
        *what,
        clock_->Now()
    );

    auto appended = messages_->Append(candidate);
    if (!appended) {
        return std::unexpected(appended.error());
    }

    if (appended->message.BelongsTo() != thread.Id()) {
        return std::unexpected(CommunicationError::kMalformedInput);
    }

    if (appended->created) {
        static_cast<void>(presence_unread_->TouchPresence(*from));
        if (const auto recipient = thread.CounterpartOf(*from)) {
            const auto sent_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     appended->message.SentAt().time_since_epoch()
            )
                                     .count();
            static_cast<void>(presence_unread_->IncrementUnread(*recipient, thread.Id(), sent_ms));
        }
    }

    const auto published = broadcaster_->Publish(thread, appended->message);
    return SentMessage{
        .message = std::move(appended->message),
        .broadcast = published.has_value(),
        .duplicate = !appended->created,
    };
}

}  // namespace communication::app
