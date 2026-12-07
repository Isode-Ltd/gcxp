// This file is part of GCXP which is copyright Isode Limited
// and others and released under a MIT license. For details, see the
// COPYRIGHT.md file in the top-level folder of the GCXP software
// distribution.

//
// consumer program: half of the producer/consumer pair of testing programs
//
#include <gcxp/message.h>
#include <gcxp/stream.h>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/lexical_cast.hpp>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <list>
#include <memory>
#include <set>
#include <utility>

namespace Consumer {
bool respond = true;
// Flag to control whether to respond to healthcheck messages, useful for testing.
bool healthcheckRespond = true;

class Connection : public std::enable_shared_from_this<Connection> {
public:
    Connection(boost::asio::ip::tcp::socket socket, boost::asio::ssl::context& tls) : stream_(std::move(socket), tls) {
    }

    void start() {
        auto self(shared_from_this());
        stream_.socket().lowest_layer().set_option(boost::asio::ip::tcp::no_delay(true));
        stream_.socket().async_handshake(
            boost::asio::ssl::stream_base::server, [this, self](const boost::system::error_code& e) { handleHandshake(e); });
    }

    void write(const Gcxp::Message& msg) {
        auto self(shared_from_this());
        stream_.asyncWrite(msg, [this, self](const boost::system::error_code& e, std::size_t) { handleWrite(e); });
    }

private:
    void handleHandshake(const boost::system::error_code& e) {
        auto self(shared_from_this());
        if (e) {
            std::cerr << "Stream TLS handshake: " << e.message() << "\n";
            return stream_.socket().lowest_layer().close();
        }
        std::cerr << "Stream TLS handshake: completed\n";
        stream_.asyncWrite(Gcxp::gcxpVersion, [this, self](const boost::system::error_code& e, std::size_t) { handleWrite(e); });
        stream_.asyncRead(preamble_, [this, self](const boost::system::error_code& e) { handlePreamble(e); });
    }

    void handlePreamble(const boost::system::error_code& e) {
        auto self(shared_from_this());
        if (e.value() == boost::asio::error::operation_aborted) {
            std::cerr << "Stream Preamble aborted... shutting down TLS...\n";
            stream_.socket().async_shutdown([this, self](const boost::system::error_code& e) { handleShutdown(e); });
            return;
        }
        if (e) {
            std::cerr << "Stream Preamble Read: " << e.message() << "\n";
            stream_.socket().async_shutdown([this, self](const boost::system::error_code& e) { handleShutdown(e); });
            return;
        }

        std::cout << "GCXP version=" << boost::lexical_cast<std::string>(preamble_) << "\n";
        stream_.asyncRead(msg_, [this, self](const boost::system::error_code& e) { handleRead(e); });
    }

    void handleRead(const boost::system::error_code& e) {
        auto self(shared_from_this());
        if (e) {
            if (e.value() == boost::asio::error::operation_aborted) {
                std::cerr << "Stream (read) operation aborted... shutting down TLS...\n";
            } else {
                std::cerr << "Stream Read: " << e.message() << "\n";
            }
            stream_.socket().async_shutdown([this, self](const boost::system::error_code& e) { handleShutdown(e); });
            return;
        }

        if (msg_.type == Gcxp::Message::Type::healthcheck) {
            handleHealthcheckMessage();
        } else {
            handleRequestMessage();
        }

        msg_ = Gcxp::Message();
        stream_.asyncRead(msg_, [this, self](const boost::system::error_code& e) { handleRead(e); });
    }

    void handleHealthcheckMessage() {
        std::cout << "Received healthcheck message.";
        if (healthcheckRespond) {
            std::cout << " Preparing healthcheck response..." << std::endl;
            Gcxp::Message rsp;
            rsp.id = std::move(msg_.id);
            rsp.type = Gcxp::Message::Type::healthcheck;
            rsp.setHealthcheckType(Gcxp::Message::HealthcheckType::response);
            write(rsp);
            std::cout << "Sent healthcheck response.";
        }
        std::cout << std::endl;
    }

    void handleRequestMessage() {
        std::cout << "id=" << Gcxp::Message::idToString(msg_.id)
                  << " payload=" << std::string(msg_.payload.data(), msg_.payload.size()) << "\n";

        if (respond) {
            Gcxp::Message rsp;
            rsp.id = std::move(msg_.id);
            rsp.type = Gcxp::Message::Type::response;
            rsp.accepted = true;
            write(rsp);
        }
    }

    void handleWrite(const boost::system::error_code& e) {
        if (e) {
            std::cerr << "Stream Write: " << e.message() << "\n";
            return stream_.socket().lowest_layer().cancel();
        }
    }

    void handleShutdown(const boost::system::error_code& e) {
        if (e && e.value() != boost::asio::error::eof) {
            std::cerr << "Stream Shutdown: " << e.message() << "\n";
        }
        std::cerr << "Stream TLS shutdown completed.\n";
        stream_.socket().lowest_layer().close();
    }

    Gcxp::Stream stream_;
    Gcxp::Version preamble_;
    Gcxp::Message msg_;
};

class Server {
public:
    Server(boost::asio::io_context& io_service, boost::asio::ssl::context& tls,
        boost::asio::ip::basic_resolver_results<boost::asio::ip::tcp>::iterator& endpoint_iterator)
        : acceptor_(io_service), socket_(io_service), tls_(std::move(tls)) {
        boost::asio::ip::tcp::endpoint endpoint = *endpoint_iterator;
        acceptor_.open(endpoint.protocol());
        acceptor_.set_option(boost::asio::ip::tcp::no_delay(true));
        acceptor_.set_option(boost::asio::ip::tcp::acceptor::reuse_address(true));
        acceptor_.bind(endpoint);
        acceptor_.listen();
        accept();
    }

private:
    void accept() {
        acceptor_.async_accept(socket_, [this](const boost::system::error_code& e) {
            std::cerr << "Incoming connection from " << socket_.remote_endpoint() << "\n";
            if (e) {
                std::cerr << "Accept failed:" << e.message() << "\n";
            } else {
                std::make_shared<Connection>(std::move(socket_), tls_)->start();
            }
            accept();
        });
    }

    boost::asio::ip::tcp::acceptor acceptor_;
    boost::asio::ip::tcp::socket socket_;
    boost::asio::ssl::context tls_;
};
} // namespace Consumer

void inline print_usage() {
    std::cerr << "Usage: consumer [-r] [-nh] <peer> <address> <port>\n";
}

int main(int argc, char* argv[]) {
    try {
        argc--;
        argv++;

        while (argc > 0 && boost::algorithm::starts_with(argv[0], "-")) {
            if (std::string(argv[0]) == std::string("-r")) {
                Consumer::respond = false;
                argc--;
                argv++;
            } 
            else if (std::string(argv[0]) == std::string("-nh")) {
                Consumer::healthcheckRespond = false;
                argc--;
                argv++;
            }
            else {
                print_usage();
                return EXIT_FAILURE;
            }
        }

        if (argc != 3) {
            print_usage();
            return EXIT_FAILURE;
        }

        const auto peer = argv[0];
        const auto address = argv[1];
        const auto port = argv[2];

        boost::asio::io_context io_service;
        boost::asio::ip::tcp::resolver resolver(io_service);
        auto endpoint_iterator = resolver.resolve(address, port).begin();

        boost::asio::ssl::context tls(boost::asio::ssl::context::tls_server);
        auto native_handle = tls.native_handle();
        SSL_CTX_set_min_proto_version(native_handle, TLS1_3_VERSION);
        {
            auto param = X509_VERIFY_PARAM_new();
            X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_PARTIAL_CHAIN);
            SSL_CTX_set1_param(native_handle, param);
            X509_VERIFY_PARAM_free(param);
        }
        if (SSL_CTX_config(native_handle, "gcxp") == 0) {
            std::cerr << "Unable to load GCXP TLS configuration\n";
            return EXIT_FAILURE;
        }
        tls.set_verify_mode(boost::asio::ssl::verify_peer | boost::asio::ssl::verify_fail_if_no_peer_cert);
        tls.set_verify_callback(boost::asio::ssl::host_name_verification(peer));

        Consumer::Server server(io_service, tls, endpoint_iterator);
        io_service.run();
        return EXIT_SUCCESS;

    } catch (const Gcxp::Exception& e) {
        std::cerr << e.what() << "\n";

    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";

    } catch (...) {
        std::cerr << "Unknown exception\n";
    }

    return EXIT_FAILURE;
}
