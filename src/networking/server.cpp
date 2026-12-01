#include "server.hpp"
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <openssl/crypto.h>
#include <sys/socket.h>
#include <thread>
namespace cta {
namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ws = beast::websocket;
using tcp = net::ip::tcp;
void serve(Device &device, Trust &trust, const Json &config,
           std::atomic_bool &running) {
  net::io_context io;
  net::ssl::context tls(net::ssl::context::tls_server);
  tls.set_options(net::ssl::context::no_sslv2 | net::ssl::context::no_sslv3 |
                  net::ssl::context::no_tlsv1 | net::ssl::context::no_tlsv1_1);
  tls.use_certificate_chain_file(config.at("certificate"));
  tls.use_private_key_file(config.at("private_key"), net::ssl::context::pem);
  SSL_CTX_set_max_early_data(tls.native_handle(), 0);
  const auto configured_port = config.value("port", Json(8443));
  if (!configured_port.is_number_integer() ||
      configured_port.get<int64_t>() < 1 ||
      configured_port.get<int64_t>() > 65535)
    throw Failure("invalid_input", "port must be an integer from 1 to 65535");
  const auto port = static_cast<uint16_t>(configured_port.get<int64_t>());
  tcp::acceptor acceptor(
      io, {net::ip::make_address(config.value("listen", "0.0.0.0")), port});
  acceptor.non_blocking(true);
  net::thread_pool workers(8);
  std::atomic_int active{0};
  while (running) {
    tcp::socket socket(io);
    boost::system::error_code ec;
    acceptor.accept(socket, ec);
    if (ec) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      continue;
    }
    if (active >= 8) {
      socket.close();
      continue;
    }
    ++active;
    net::post(workers, [&, socket = std::move(socket)]() mutable {
      std::function<void(bool)> response_complete;
      try {
        timeval timeout{5, 0};
        setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &timeout,
                   sizeof timeout);
        setsockopt(socket.native_handle(), SOL_SOCKET, SO_SNDTIMEO, &timeout,
                   sizeof timeout);
        beast::ssl_stream<tcp::socket> stream(std::move(socket), tls);
        stream.handshake(net::ssl::stream_base::server);
        beast::flat_buffer buffer;
        http::request_parser<http::string_body> parser;
        parser.body_limit(2 * 1024 * 1024);
        http::read(stream, buffer, parser);
        auto req = parser.release();
        auto header = std::string(req[http::field::authorization]);
        auto token = header.rfind("Bearer ", 0) == 0 ? header.substr(7) : "";
        bool authorized = trust.authenticate(token);
        unsigned status = authorized ? 200 : 401;
        Json result = {{"error", {{"code", "unauthenticated"}}}};
        if (req.find(http::field::origin) != req.end()) {
          authorized = false;
          status = 403;
          result = {{"error", {{"code", "forbidden"}}}};
        }
        bool enrollment = req.method() == http::verb::post &&
                          req.target() == "/v1/enrollment/wifi" &&
                          req.find(http::field::origin) == req.end();
        if (authorized && req.target() == "/v1/events" && ws::is_upgrade(req)) {
          ws::stream<beast::ssl_stream<tcp::socket>> events(std::move(stream));
          events.accept(req);
          auto instance = identifier();
          uint64_t sequence = 0;
          while (running && trust.authenticate(token)) {
            if (events.next_layer().next_layer().available() > 0) {
              beast::flat_buffer incoming;
              events.read(incoming);
            }
            auto snapshot = device.events();
            snapshot["instance_id"] = instance;
            snapshot["sequence"] = sequence++;
            events.write(net::buffer(snapshot.dump()));
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
          }
          boost::system::error_code ignored;
          events.next_layer().next_layer().close(ignored);
        } else {
          if (enrollment) {
            try {
              if (req.body().size() > 8192)
                throw Failure("invalid_input");
              result = trust.enroll_wifi(Json::parse(req.body()), config);
              status = 200;
            } catch (const Failure &e) {
              status = e.code == "invalid_input" ? 400
                       : e.code == "forbidden"   ? 403
                                                 : 503;
              result = {{"error", {{"code", e.code}}}};
            } catch (const Json::exception &) {
              status = 400;
              result = {{"error", {{"code", "invalid_input"}}}};
            }
          } else if (authorized) {
            try {
              if (req.method() == http::verb::post &&
                  req.target() == "/v1/commands") {
                auto body = Json::parse(req.body());
                if (body.value("operation", "") == "revokeTrust") {
                  trust.revoke();
                  result = {{"protocol_version", 1},
                            {"request_id", body.at("request_id")},
                            {"result", {{"accepted", true}}}};
                } else
                  result = device.request(body, false, &response_complete);
              } else if (req.method() == http::verb::get &&
                         (req.target() == "/v1/status" ||
                          req.target() == "/v1/library"))
                result = device.request(
                    {{"protocol_version", 1},
                     {"request_id", "read"},
                     {"operation",
                      req.target() == "/v1/status" ? "status" : "library"},
                     {"payload", Json::object()}});
              else if (req.method() == http::verb::post &&
                       req.target() == "/v1/trust/revoke") {
                trust.revoke();
                result = {{"accepted", true}};
              } else {
                status = 404;
                result = {{"error", {{"code", "unavailable"}}}};
              }
            } catch (const Json::exception &) {
              status = 400;
              result = {{"error", {{"code", "invalid_input"}}}};
            }
          }
          http::response<http::string_body> response{http::status(status), 11};
          response.set(http::field::content_type, "application/json");
          response.set(http::field::cache_control, "no-store");
          response.keep_alive(false);
          response.body() = result.dump();
          response.prepare_payload();
          http::write(stream, response);
          if (response_complete) {
            auto complete = std::move(response_complete);
            response_complete = {};
            complete(true);
          }
          boost::system::error_code ignored;
          stream.next_layer().close(ignored);
        }
      } catch (const std::exception &) {
        if (response_complete)
          response_complete(false);
        /* No request bodies, credentials or
                                            TLS material in logs. */
      }
      --active;
    });
  }
  workers.join();
}
} // namespace cta
