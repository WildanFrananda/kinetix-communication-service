#include <chrono>
#include <gtest/gtest.h>

#include "domain/Call.hpp"
#include "domain/IceCandidateData.hpp"
#include "domain/SdpPayload.hpp"

namespace {

using communication::domain::Call;
using communication::domain::CallEndReason;
using communication::domain::CallId;
using communication::domain::CallState;
using communication::domain::ClientCallId;
using communication::domain::CommunicationError;
using communication::domain::ConversationId;
using communication::domain::IceCandidateData;
using communication::domain::OrderNumber;
using communication::domain::PrincipalId;
using communication::domain::SdpPayload;
using communication::domain::SessionId;

TEST(SdpPayloadTest, AcceptsAudioOnlySdpAndRejectsVideo) {
    const auto audio = SdpPayload::From("v=0\r\no=- 123 2 IN IP4 127.0.0.1\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\n");
    ASSERT_TRUE(audio.has_value());

    const auto with_video = SdpPayload::From(
        "v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
    );
    EXPECT_FALSE(with_video.has_value());

    const auto missing_audio = SdpPayload::From("v=0\r\ns=-\r\n");
    EXPECT_FALSE(missing_audio.has_value());
}

TEST(IceCandidateDataTest, RejectsEmptyOrNegativeMlineIndex) {
    EXPECT_TRUE(IceCandidateData::From("candidate:1 1 UDP 1 198.51.100.1 50000 typ relay", "0", 0).has_value());
    EXPECT_FALSE(IceCandidateData::From("   ", "0", 0).has_value());
    EXPECT_FALSE(IceCandidateData::From("candidate:1", "0", -1).has_value());
}

TEST(CallDomainTest, EnforcesStateMachineAndComputesDuration) {
    const auto t0 = std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}};
    auto started = Call::Start(
        *CallId::From("call-1"),
        *ConversationId::From("conv-1"),
        *OrderNumber::From("ORD-20261223-0001"),
        *PrincipalId::From("buyer-1"),
        *PrincipalId::From("courier-1"),
        *ClientCallId::From("ccall-1"),
        *SessionId::From("sess-buyer-1"),
        t0
    );
    ASSERT_TRUE(started.has_value());
    EXPECT_EQ(started->State(), CallState::kInitiated);

    auto ringing = started->MarkRinging();
    ASSERT_TRUE(ringing.has_value());
    EXPECT_EQ(ringing->State(), CallState::kRinging);

    auto active = ringing->Accept(*SessionId::From("sess-courier-1"), t0 + std::chrono::seconds{5});
    ASSERT_TRUE(active.has_value());
    EXPECT_EQ(active->State(), CallState::kActive);
    EXPECT_EQ(active->CalleeSession()->Value(), "sess-courier-1");

    EXPECT_EQ(active->Cancel(t0 + std::chrono::seconds{6}).error(), CommunicationError::kInvalidCallState);

    auto ended = active->End(CallEndReason::kHangup, t0 + std::chrono::seconds{125});
    ASSERT_TRUE(ended.has_value());
    EXPECT_EQ(ended->State(), CallState::kEnded);
    EXPECT_EQ(ended->EndReason(), CallEndReason::kHangup);
    EXPECT_EQ(ended->DurationSeconds(), 120);
    EXPECT_EQ(ended->End(CallEndReason::kHangup, t0 + std::chrono::seconds{130}).error(),
              CommunicationError::kInvalidCallState);
}

TEST(CallDomainTest, RejectsCallWithSelf) {
    const auto t0 = std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}};
    auto self = Call::Start(
        *CallId::From("call-1"),
        *ConversationId::From("conv-1"),
        *OrderNumber::From("ORD-20261223-0001"),
        *PrincipalId::From("buyer-1"),
        *PrincipalId::From("buyer-1"),
        *ClientCallId::From("ccall-1"),
        *SessionId::From("sess-1"),
        t0
    );
    ASSERT_FALSE(self.has_value());
    EXPECT_EQ(self.error(), CommunicationError::kConversationWithSelf);
}

}  // namespace
