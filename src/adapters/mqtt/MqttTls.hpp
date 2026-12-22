#pragma once

#include <string>

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/verify_mode.hpp>
#include <openssl/ssl.h>
#include <trantor/utils/Logger.h>

namespace communication::adapters::mqtt {

[[nodiscard]] inline bool ConfigureMutualTls(
    boost::asio::ssl::context& ctx,
    const std::string& pki_directory,
    const std::string& expected_host
) {
    try {
        ctx.set_options(
            boost::asio::ssl::context::default_workarounds |
            boost::asio::ssl::context::no_sslv2 |
            boost::asio::ssl::context::no_sslv3 |
            boost::asio::ssl::context::no_tlsv1 |
            boost::asio::ssl::context::no_tlsv1_1
        );
        ctx.load_verify_file(pki_directory + "/ca.pem");
        ctx.use_certificate_chain_file(pki_directory + "/tls.crt");
        ctx.use_private_key_file(
            pki_directory + "/tls.key",
            boost::asio::ssl::context::pem
        );
        ctx.set_verify_mode(boost::asio::ssl::verify_peer);
        ctx.set_verify_callback(boost::asio::ssl::host_name_verification(expected_host));
        return true;
    } catch (const std::exception& e) {
        LOG_FATAL << "failed to load MQTT mTLS material from " << pki_directory << ": " << e.what();
        return false;
    }
}

inline void ApplyTlsSniIfHostname(SSL* ssl, const std::string& host) {
    if (ssl == nullptr || host.empty()) {
        return;
    }
    boost::system::error_code ec;
    static_cast<void>(boost::asio::ip::make_address(host, ec));
    if (ec) {
        static_cast<void>(SSL_set_tlsext_host_name(ssl, host.c_str()));
    }
}

}  // namespace communication::adapters::mqtt
