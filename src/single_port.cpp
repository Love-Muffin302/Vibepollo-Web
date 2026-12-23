/**
 * @file src/single_port.cpp
 * @brief Lets Moonlight connect through a single port number, so a router needs only that one open.
 */
// class header include
#include "single_port.h"

// standard includes
#include <algorithm>
#include <array>
#include <memory>
#include <utility>

// lib includes
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>

namespace asio = boost::asio;
using asio::ip::tcp;
using boost::system::error_code;

namespace single_port {
  namespace {
#ifdef _WIN32
    constexpr bool reuse_address = false;  // Windows would let another program share the port.
#else
    constexpr bool reuse_address = true;  // Otherwise the port stays blocked for a while after a restart.
#endif
  }  // namespace

  tcp_port_t::tcp_port_t(const tcp::endpoint &address, servers_t servers, std::chrono::milliseconds patience):
      acceptor {io, address, reuse_address},
      servers {std::move(servers)},
      patience {patience},
      port {acceptor.local_endpoint().port()} {
    accept();
    thread = std::thread {[this] {
      io.run();
    }};
  }

  tcp_port_t::~tcp_port_t() {
    io.stop();
    thread.join();
  }

  std::uint16_t tcp_port_t::number() const {
    return port;
  }

  void tcp_port_t::accept() {
    acceptor.async_accept([this](const error_code &error, tcp::socket accepted) {
      if (!error) {
        wait_for_first_bytes(std::move(accepted));
      }
      accept();
    });
  }

  void tcp_port_t::wait_for_first_bytes(tcp::socket accepted) {
    const auto connection = std::make_shared<tcp::socket>(std::move(accepted));
    connection->async_wait(tcp::socket::wait_read, asio::cancel_after(patience, [this, connection](const error_code &error) {
      if (!error) {
        hand_to_server(*connection);
      }
    }));
  }

  void tcp_port_t::hand_to_server(tcp::socket &connection) {
    error_code error;
    // Moonlight also connects only to see whether it can, and sends nothing.
    if (connection.available(error) == 0) {
      return;
    }
    // Only look at the bytes, because the server needs them, too.
    std::array<std::uint8_t, 2> first {};
    connection.receive(asio::buffer(first), tcp::socket::message_peek, error);
    if (error) {
      return;
    }

    if (first[0] == 0x16) {  // A TLS handshake
      servers.https(connection);
    } else if (first[0] == 'G' || (first[0] == 'P' && first[1] == 'O')) {  // GET or POST
      servers.http(connection);
    } else {  // An RTSP command, e.g. PLAY, or an encrypted one
      servers.rtsp(connection);
    }
  }

  error_code hand_over(tcp::socket &from, tcp::socket::lowest_layer_type &to) {
    error_code error;
    const auto protocol = from.local_endpoint(error).protocol();
    if (error) {
      return error;
    }
    const auto handle = from.release(error);
    if (error) {
      return error;
    }
    to.assign(protocol, handle, error);
    if (error) {
      // Nobody would close it otherwise.
      error_code ignored;
      from.assign(protocol, handle, ignored);
    }
    return error;
  }

  bool is_ping(std::span<const std::uint8_t> packet, std::string_view payload) {
    // A counter follows the payload.
    return !payload.empty() && packet.size() > payload.size() &&
           std::ranges::equal(packet.first(payload.size()), payload, {}, {}, [](char character) {
             return static_cast<std::uint8_t>(character);
           });
  }

  bool is_control_connect(std::span<const std::uint8_t> packet, std::uint32_t connect_data) {
    // An ENet packet without a peer yet, whose only command asks to connect. The number is its last field.
    constexpr std::size_t header_size = 4;
    constexpr std::size_t connect_size = 48;
    if (packet.size() < header_size + connect_size || packet[0] != 0x8F || packet[1] != 0xFF || packet[header_size] != 0x82) {
      return false;
    }
    const auto data = packet.subspan(header_size + connect_size - 4);
    return (std::uint32_t {data[0]} << 24 | std::uint32_t {data[1]} << 16 | std::uint32_t {data[2]} << 8 | data[3]) == connect_data;
  }
}  // namespace single_port
