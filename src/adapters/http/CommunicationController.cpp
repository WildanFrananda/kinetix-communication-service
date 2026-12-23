#include "adapters/http/CommunicationController.hpp"

#include <cctype>
#include <cstddef>
#include <string_view>
#include <utility>

#include "communication/v1/call.pb.h"
#include "communication/v1/chat.pb.h"

#include "adapters/http/HttpStatus.hpp"
#include "adapters/wire/ChatWire.hpp"

namespace communication::adapters::http {
namespace {

using domain::CommunicationError;

[[nodiscard]] drogon::HttpResponsePtr JsonResponse(
    std::string body,
    drogon::HttpStatusCode code
) {
    auto response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(code);
    response->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    response->setBody(std::move(body));
    return response;
}

[[nodiscard]] drogon::HttpResponsePtr Failure(
    CommunicationError error,
    CommunicationError not_participant_alias = CommunicationError::kConversationNotFound
) {
    const auto external_error =
        error == CommunicationError::kNotAParticipant ? not_participant_alias : error;
    return JsonResponse(wire::ErrorJson(external_error), HttpStatusFor(error));
}

[[nodiscard]] drogon::HttpResponsePtr ProtoSuccess(
    const google::protobuf::Message& payload,
    drogon::HttpStatusCode code
) {
    auto encoded = wire::ToProtoJson(payload);
    if (!encoded) {
        return Failure(encoded.error());
    }
    return JsonResponse(std::move(*encoded), code);
}

[[nodiscard]] std::string BearerToken(const drogon::HttpRequestPtr& request) {
    const std::string& header = request->getHeader("authorization");
    constexpr std::string_view kScheme = "bearer ";

    if (header.size() <= kScheme.size()) {
        return {};
    }

    for (std::size_t at = 0; at < kScheme.size(); ++at) {
        if (std::tolower(static_cast<unsigned char>(header[at])) != kScheme[at]) {
            return {};
        }
    }

    return header.substr(kScheme.size());
}

[[nodiscard]] std::size_t Limit(const drogon::HttpRequestPtr& request) {
    const std::string raw = request->getParameter("limit");
    if (raw.empty()) {
        return 0;
    }

    try {
        const long long asked = std::stoll(raw);
        return asked <= 0 ? 0 : static_cast<std::size_t>(asked);
    } catch (const std::exception&) {
        return 0;
    }
}

}  // namespace

CommunicationController::CommunicationController(
    std::shared_ptr<ports::IPrincipalAuthenticator> authenticator,
    std::shared_ptr<app::OpenConversation> open,
    std::shared_ptr<app::ListMessages> messages,
    std::shared_ptr<app::ListConversations> conversations,
    std::shared_ptr<app::MintIceServers> mint_ice_servers,
    std::shared_ptr<app::GetCall> get_call,
    std::shared_ptr<app::ListCalls> list_calls,
    std::shared_ptr<RequestWorkers> workers
) : authenticator_(std::move(authenticator)),
    open_(std::move(open)),
    messages_(std::move(messages)),
    conversations_(std::move(conversations)),
    mint_ice_servers_(std::move(mint_ice_servers)),
    get_call_(std::move(get_call)),
    list_calls_(std::move(list_calls)),
    workers_(std::move(workers)) {}

void CommunicationController::OpenConversation(
    const drogon::HttpRequestPtr& request,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond
) {
    const std::string token = BearerToken(request);
    std::string raw_body(request->body());

    if (!workers_->Submit([this, token, raw_body = std::move(raw_body), respond = std::move(respond)] {
            const auto caller = authenticator_->Authenticate(token);
            if (!caller) {
                respond(Failure(caller.error()));
                return;
            }

            const auto parsed = wire::ParseOpenConversationJson(raw_body);
            if (!parsed) {
                respond(Failure(parsed.error()));
                return;
            }

            const std::string order =
                parsed->has_order_number() ? parsed->order_number() : std::string();

            const auto opened = open_->Execute(caller->Value(), parsed->counterpart(), order);
            if (!opened) {
                respond(Failure(opened.error()));
                return;
            }

            ::communication::v1::OpenConversationResponse response;
            *response.mutable_conversation() = wire::ToProto(*opened, *caller);
            respond(ProtoSuccess(response, drogon::k200OK));
        })) {
        respond(Failure(CommunicationError::kDependencyUnavailable));
    }
}

void CommunicationController::ListConversations(
    const drogon::HttpRequestPtr& request,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond
) {
    const std::string token = BearerToken(request);
    const std::size_t limit = Limit(request);

    if (!workers_->Submit([this, token, limit, respond = std::move(respond)] {
            const auto caller = authenticator_->Authenticate(token);
            if (!caller) {
                respond(Failure(caller.error()));
                return;
            }

            const auto listed = conversations_->Execute(caller->Value(), limit);
            if (!listed) {
                respond(Failure(listed.error()));
                return;
            }

            ::communication::v1::ListConversationsResponse response;
            for (const auto& view : *listed) {
                *response.add_conversations() = wire::ToProto(view, *caller);
            }
            respond(ProtoSuccess(response, drogon::k200OK));
        })) {
        respond(Failure(CommunicationError::kDependencyUnavailable));
    }
}

void CommunicationController::ListMessages(
    const drogon::HttpRequestPtr& request,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond,
    std::string conversation
) {
    const std::string token = BearerToken(request);
    const std::string before = request->getParameter("before");
    const std::size_t limit = Limit(request);

    if (!workers_->Submit([this,
                           token,
                           before,
                           limit,
                           conversation = std::move(conversation),
                           respond = std::move(respond)] {
            const auto caller = authenticator_->Authenticate(token);
            if (!caller) {
                respond(Failure(caller.error()));
                return;
            }

            const auto listed = messages_->Execute(caller->Value(), conversation, before, limit);
            if (!listed) {
                respond(Failure(listed.error()));
                return;
            }

            ::communication::v1::ListMessagesResponse response;
            for (const auto& message : *listed) {
                *response.add_messages() = wire::ToProto(message);
            }
            if (!listed->empty()) {
                response.set_next_before(listed->front().Id().Value());
            }
            respond(ProtoSuccess(response, drogon::k200OK));
        })) {
        respond(Failure(CommunicationError::kDependencyUnavailable));
    }
}

void CommunicationController::MintIceServers(
    const drogon::HttpRequestPtr& request,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond
) {
    const std::string token = BearerToken(request);
    std::string raw_body(request->body());

    if (!workers_->Submit([this, token, raw_body = std::move(raw_body), respond = std::move(respond)] {
            const auto caller = authenticator_->Authenticate(token);
            if (!caller) {
                respond(Failure(caller.error()));
                return;
            }

            const auto parsed = wire::ParseMintIceServersJson(raw_body);
            if (!parsed) {
                respond(Failure(parsed.error()));
                return;
            }

            const std::string call_id =
                parsed->has_call_id() ? parsed->call_id() : std::string();

            const auto minted =
                mint_ice_servers_->Execute(caller->Value(), parsed->conversation_id(), call_id);
            if (!minted) {
                respond(Failure(minted.error()));
                return;
            }

            ::communication::v1::MintIceServersResponse response;
            *response.mutable_ice() = wire::ToProto(*minted);
            respond(ProtoSuccess(response, drogon::k200OK));
        })) {
        respond(Failure(CommunicationError::kDependencyUnavailable));
    }
}

void CommunicationController::GetCall(
    const drogon::HttpRequestPtr& request,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond,
    std::string call_id
) {
    const std::string token = BearerToken(request);

    if (!workers_->Submit([this, token, call_id = std::move(call_id), respond = std::move(respond)] {
            const auto caller = authenticator_->Authenticate(token);
            if (!caller) {
                respond(Failure(caller.error(), CommunicationError::kCallNotFound));
                return;
            }

            const auto found = get_call_->Execute(caller->Value(), call_id);
            if (!found) {
                respond(Failure(found.error(), CommunicationError::kCallNotFound));
                return;
            }

            respond(ProtoSuccess(wire::ToProto(*found), drogon::k200OK));
        })) {
        respond(Failure(CommunicationError::kDependencyUnavailable));
    }
}

void CommunicationController::ListCalls(
    const drogon::HttpRequestPtr& request,
    std::function<void(const drogon::HttpResponsePtr&)>&& respond,
    std::string conversation
) {
    const std::string token = BearerToken(request);
    const std::string before = request->getParameter("before");
    const std::size_t limit = Limit(request);

    if (!workers_->Submit([this,
                           token,
                           before,
                           limit,
                           conversation = std::move(conversation),
                           respond = std::move(respond)] {
            const auto caller = authenticator_->Authenticate(token);
            if (!caller) {
                respond(Failure(caller.error()));
                return;
            }

            const auto listed = list_calls_->Execute(caller->Value(), conversation, before, limit);
            if (!listed) {
                respond(Failure(listed.error()));
                return;
            }

            ::communication::v1::ListCallsResponse response;
            for (const auto& call : *listed) {
                *response.add_calls() = wire::ToProto(call);
            }
            if (!listed->empty()) {
                response.set_next_before(listed->back().Id().Value());
            }
            respond(ProtoSuccess(response, drogon::k200OK));
        })) {
        respond(Failure(CommunicationError::kDependencyUnavailable));
    }
}

}  // namespace communication::adapters::http
