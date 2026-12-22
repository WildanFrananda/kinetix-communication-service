#pragma once

#include <string>

#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/verify_mode.hpp>
#include <trantor/utils/Logger.h>

namespace communication::adapters::mqtt {

[[nodiscard]] inline bool ConfigureMutualTls(
    boost::asio::ssl::context& ctx,
    const std::string& pki_directory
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
        return true;
    } catch (const std::exception& e) {
        LOG_FATAL << "failed to load MQTT mTLS material from " << pki_directory << ": " << e.what();
        return false;
    }
}

}  // namespace communication::adapters::mqtt
