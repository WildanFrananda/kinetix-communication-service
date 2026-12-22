#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <json/json.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include "adapters/auth/JwksPrincipalAuthenticator.hpp"
#include "adapters/observability/Metrics.hpp"
#include "support/FixedClock.hpp"
#include "support/Sample.hpp"

namespace communication::adapters::auth {
namespace {

using communication::testing::kNoon;
using domain::CommunicationError;

struct RsaKeyPair {
    std::shared_ptr<EVP_PKEY> pkey;
    std::string n_b64url;
    std::string e_b64url;
};

std::string Base64UrlEncode(const std::uint8_t* data, std::size_t len) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0U;
        const std::uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0U;
        const std::uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlphabet[(triple >> 18) & 0x3FU]);
        out.push_back(kAlphabet[(triple >> 12) & 0x3FU]);
        if (i + 1 < len) {
            out.push_back(kAlphabet[(triple >> 6) & 0x3FU]);
        }
        if (i + 2 < len) {
            out.push_back(kAlphabet[triple & 0x3FU]);
        }
    }
    return out;
}

std::string Base64UrlEncode(std::string_view text) {
    return Base64UrlEncode(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

std::string BnToBase64Url(const BIGNUM* bn) {
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(BN_num_bytes(bn)));
    BN_bn2bin(bn, buf.data());
    return Base64UrlEncode(buf.data(), buf.size());
}

RsaKeyPair GenerateRsaKeyPair() {
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
        EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr),
        &EVP_PKEY_CTX_free
    );
    EXPECT_NE(ctx, nullptr);
    EXPECT_EQ(EVP_PKEY_keygen_init(ctx.get()), 1);
    EXPECT_EQ(EVP_PKEY_CTX_set_rsa_keygen_bits(ctx.get(), 2048), 1);

    EVP_PKEY* raw = nullptr;
    EXPECT_EQ(EVP_PKEY_generate(ctx.get(), &raw), 1);
    std::shared_ptr<EVP_PKEY> pkey(raw, &EVP_PKEY_free);

    BIGNUM* n_raw = nullptr;
    BIGNUM* e_raw = nullptr;
    EXPECT_EQ(EVP_PKEY_get_bn_param(pkey.get(), OSSL_PKEY_PARAM_RSA_N, &n_raw), 1);
    EXPECT_EQ(EVP_PKEY_get_bn_param(pkey.get(), OSSL_PKEY_PARAM_RSA_E, &e_raw), 1);
    std::unique_ptr<BIGNUM, decltype(&BN_free)> n(n_raw, &BN_free);
    std::unique_ptr<BIGNUM, decltype(&BN_free)> e(e_raw, &BN_free);

    return RsaKeyPair{
        .pkey = std::move(pkey),
        .n_b64url = BnToBase64Url(n.get()),
        .e_b64url = BnToBase64Url(e.get()),
    };
}

std::string MakeJwks(const std::string& kid, const RsaKeyPair& kp) {
    Json::Value jwk;
    jwk["kty"] = "RSA";
    jwk["use"] = "sig";
    jwk["alg"] = "RS256";
    jwk["kid"] = kid;
    jwk["n"] = kp.n_b64url;
    jwk["e"] = kp.e_b64url;

    Json::Value root;
    root["keys"].append(jwk);
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, root);
}

std::string SignJwt(
    const RsaKeyPair& kp,
    const std::string& alg,
    const std::string& kid,
    const Json::Value& claims
) {
    Json::Value header;
    header["alg"] = alg;
    header["typ"] = "JWT";
    header["kid"] = kid;

    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    const std::string input = Base64UrlEncode(Json::writeString(writer, header)) + "." +
                              Base64UrlEncode(Json::writeString(writer, claims));

    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> md(
        EVP_MD_CTX_new(),
        &EVP_MD_CTX_free
    );
    EXPECT_EQ(EVP_DigestSignInit(md.get(), nullptr, EVP_sha256(), nullptr, kp.pkey.get()), 1);
    EXPECT_EQ(EVP_DigestSignUpdate(md.get(), input.data(), input.size()), 1);

    std::size_t sig_len = 0;
    EXPECT_EQ(EVP_DigestSignFinal(md.get(), nullptr, &sig_len), 1);
    std::vector<std::uint8_t> sig(sig_len);
    EXPECT_EQ(EVP_DigestSignFinal(md.get(), sig.data(), &sig_len), 1);
    sig.resize(sig_len);

    return input + "." + Base64UrlEncode(sig.data(), sig.size());
}

Json::Value ValidClaims() {
    const auto exp =
        std::chrono::duration_cast<std::chrono::seconds>((kNoon + std::chrono::minutes(15)).time_since_epoch())
            .count();
    Json::Value claims;
    claims["iss"] = "https://identity.kinetix.test";
    claims["aud"] = "kinetix";
    claims["token_use"] = "access";
    claims["sub"] = "buyer-123";
    claims["exp"] = static_cast<Json::Int64>(exp);
    return claims;
}

class JwksPrincipalAuthenticatorTest : public ::testing::Test {
  protected:
    static void SetUpTestSuite() {
        key1_ = GenerateRsaKeyPair();
        key2_ = GenerateRsaKeyPair();
    }

    static RsaKeyPair key1_;
    static RsaKeyPair key2_;

    std::shared_ptr<communication::testing::FixedClock> clock_ =
        std::make_shared<communication::testing::FixedClock>(kNoon);
    std::shared_ptr<observability::Metrics> metrics_ = std::make_shared<observability::Metrics>();

    JwksPrincipalAuthenticator::Config BaseConfig() {
        return JwksPrincipalAuthenticator::Config{
            .jwks_url = "http://127.0.0.1:5000/.well-known/jwks.json",
            .issuer = "https://identity.kinetix.test",
            .audience = "kinetix",
            .refresh_interval = std::chrono::seconds(300),
            .min_forced_refresh_gap = std::chrono::seconds(0),
        };
    }
};

RsaKeyPair JwksPrincipalAuthenticatorTest::key1_{};
RsaKeyPair JwksPrincipalAuthenticatorTest::key2_{};

TEST_F(JwksPrincipalAuthenticatorTest, AcceptsValidRs256AccessToken) {
    JwksPrincipalAuthenticator auth(
        BaseConfig(),
        clock_,
        metrics_,
        []() -> std::expected<std::string, CommunicationError> {
            return MakeJwks("kid-1", key1_);
        }
    );

    const std::string token = SignJwt(key1_, "RS256", "kid-1", ValidClaims());
    const auto result = auth.Authenticate(token);

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->Value(), "buyer-123");
    EXPECT_TRUE(auth.IsReady());
}

TEST_F(JwksPrincipalAuthenticatorTest, RejectsAlgorithmConfusionRefreshTokenAndWrongClaims) {
    JwksPrincipalAuthenticator auth(
        BaseConfig(),
        clock_,
        metrics_,
        []() -> std::expected<std::string, CommunicationError> {
            return MakeJwks("kid-1", key1_);
        }
    );

    EXPECT_EQ(
        auth.Authenticate(SignJwt(key1_, "none", "kid-1", ValidClaims())).error(),
        CommunicationError::kNotAuthenticated
    );
    EXPECT_EQ(
        auth.Authenticate(SignJwt(key1_, "HS256", "kid-1", ValidClaims())).error(),
        CommunicationError::kNotAuthenticated
    );

    auto refresh = ValidClaims();
    refresh["token_use"] = "refresh";
    EXPECT_EQ(
        auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", refresh)).error(),
        CommunicationError::kNotAuthenticated
    );

    auto wrong_iss = ValidClaims();
    wrong_iss["iss"] = "https://evil.example";
    EXPECT_EQ(
        auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", wrong_iss)).error(),
        CommunicationError::kNotAuthenticated
    );

    auto wrong_aud = ValidClaims();
    wrong_aud["aud"] = "other-audience";
    EXPECT_EQ(
        auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", wrong_aud)).error(),
        CommunicationError::kNotAuthenticated
    );

    auto expired = ValidClaims();
    expired["exp"] = static_cast<Json::Int64>(
        std::chrono::duration_cast<std::chrono::seconds>(
            (kNoon - std::chrono::seconds(1)).time_since_epoch()
        )
            .count()
    );
    EXPECT_EQ(
        auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", expired)).error(),
        CommunicationError::kNotAuthenticated
    );

    EXPECT_EQ(
        auth.Authenticate(SignJwt(key2_, "RS256", "kid-1", ValidClaims())).error(),
        CommunicationError::kNotAuthenticated
    );
}

TEST_F(JwksPrincipalAuthenticatorTest, RotatesKeyOnUnknownKidAndReturns503OnJwksOutage) {
    int fetch_count = 0;
    JwksPrincipalAuthenticator rotating(
        BaseConfig(),
        clock_,
        metrics_,
        [&]() -> std::expected<std::string, CommunicationError> {
            ++fetch_count;
            return fetch_count == 1 ? MakeJwks("kid-1", key1_) : MakeJwks("kid-2", key2_);
        }
    );

    ASSERT_TRUE(rotating.Authenticate(SignJwt(key1_, "RS256", "kid-1", ValidClaims())).has_value());
    const auto rotated = rotating.Authenticate(SignJwt(key2_, "RS256", "kid-2", ValidClaims()));
    ASSERT_TRUE(rotated.has_value());
    EXPECT_EQ(rotated->Value(), "buyer-123");
    EXPECT_EQ(fetch_count, 2);

    JwksPrincipalAuthenticator outage(
        BaseConfig(),
        clock_,
        metrics_,
        []() -> std::expected<std::string, CommunicationError> {
            return std::unexpected(CommunicationError::kDependencyUnavailable);
        }
    );

    const auto failed = outage.Authenticate(SignJwt(key1_, "RS256", "kid-1", ValidClaims()));
    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error(), CommunicationError::kDependencyUnavailable);
    EXPECT_FALSE(outage.IsReady());
}

TEST_F(JwksPrincipalAuthenticatorTest, SkipsMalformedNonStringKtyWithoutThrowing) {
    Json::Value bad_jwk;
    bad_jwk["kty"] = Json::Value(Json::objectValue);

    Json::Value good_jwk;
    good_jwk["kty"] = "RSA";
    good_jwk["use"] = "sig";
    good_jwk["alg"] = "RS256";
    good_jwk["kid"] = "kid-1";
    good_jwk["n"] = key1_.n_b64url;
    good_jwk["e"] = key1_.e_b64url;

    Json::Value root;
    root["keys"].append(bad_jwk);
    root["keys"].append(good_jwk);
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    const std::string jwks_payload = Json::writeString(writer, root);

    JwksPrincipalAuthenticator auth(
        BaseConfig(),
        clock_,
        metrics_,
        [jwks_payload]() -> std::expected<std::string, CommunicationError> { return jwks_payload; }
    );

    ASSERT_TRUE(auth.WarmUp());
    const auto result = auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", ValidClaims()));
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->Value(), "buyer-123");
}

TEST_F(JwksPrincipalAuthenticatorTest, BacksOffFailedScheduledRefreshAndPreserves503DuringThrottle) {
    auto mutable_clock = std::make_shared<communication::testing::FixedClock>(kNoon);
    auto cfg = BaseConfig();
    cfg.refresh_interval = std::chrono::seconds(60);
    cfg.min_forced_refresh_gap = std::chrono::seconds(10);

    int fetch_count = 0;
    bool fail_fetches = false;
    JwksPrincipalAuthenticator auth(
        cfg,
        mutable_clock,
        metrics_,
        [&]() -> std::expected<std::string, CommunicationError> {
            ++fetch_count;
            if (fail_fetches) {
                return std::unexpected(CommunicationError::kDependencyUnavailable);
            }
            return MakeJwks("kid-1", key1_);
        }
    );

    ASSERT_TRUE(auth.WarmUp());
    EXPECT_EQ(fetch_count, 1);

    // Advance past min_forced_refresh_gap, then trigger unknown kid during JWKS outage -> must return
    // 503 BOTH on first failed fetch AND within the subsequent throttle window.
    mutable_clock->Advance(std::chrono::seconds(11));
    fail_fetches = true;
    const auto first_unknown = auth.Authenticate(SignJwt(key2_, "RS256", "kid-unknown", ValidClaims()));
    ASSERT_FALSE(first_unknown.has_value());
    EXPECT_EQ(first_unknown.error(), CommunicationError::kDependencyUnavailable);
    EXPECT_EQ(fetch_count, 2);

    const auto throttled_unknown = auth.Authenticate(SignJwt(key2_, "RS256", "kid-unknown", ValidClaims()));
    ASSERT_FALSE(throttled_unknown.has_value());
    EXPECT_EQ(throttled_unknown.error(), CommunicationError::kDependencyUnavailable);
    EXPECT_EQ(fetch_count, 2);

    // After refresh_interval expires while JWKS is down, scheduled refresh fails once and then backs off for known keys.
    mutable_clock->Advance(std::chrono::seconds(65));
    const auto known_first = auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", ValidClaims()));
    ASSERT_TRUE(known_first.has_value());
    EXPECT_EQ(fetch_count, 3);

    const auto known_during_backoff = auth.Authenticate(SignJwt(key1_, "RS256", "kid-1", ValidClaims()));
    ASSERT_TRUE(known_during_backoff.has_value());
    EXPECT_EQ(fetch_count, 3);
}

}  // namespace
}  // namespace communication::adapters::auth
