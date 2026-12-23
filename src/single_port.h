/**
 * @file src/single_port.h
 * @brief Lets Moonlight connect through a single port number, so a router needs only that one open.
 * @details Moonlight uses six ports. It asks for information, starts apps and negotiates the stream over TCP,
 *          and exchanges video, audio and input over UDP. A client that comes in here gets the same number
 *          for all of them:
 *          - Its TCP connections come in on one port. The first bytes tell which server each one is for.
 *          - Its UDP packets come in on the port that browser streams use, see webrtc_udp_port.h. The first
 *            packet of a connection tells which stream it belongs to.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <thread>

// lib includes
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

namespace single_port {
  /// Takes a connection over, or leaves it to be closed. Called on the thread of the port, so it must be quick.
  using server_t = std::function<void(boost::asio::ip::tcp::socket &connection)>;

  struct servers_t {
    server_t https;
    server_t http;
    server_t rtsp;
  };

  /**
   * @brief Takes all TCP connections of Moonlight in on one port, and hands each one over to its server.
   */
  class tcp_port_t {
  public:
    /**
     * @brief Open the port.
     * @param patience How long a client may take until it sends something.
     * @throws boost::system::system_error if that fails, e.g. because the port is taken.
     */
    tcp_port_t(const boost::asio::ip::tcp::endpoint &address, servers_t servers, std::chrono::milliseconds patience = std::chrono::seconds {5});
    ~tcp_port_t();

    std::uint16_t number() const;

  private:
    void accept();
    void wait_for_first_bytes(boost::asio::ip::tcp::socket accepted);
    void hand_to_server(boost::asio::ip::tcp::socket &connection);

    // Only the thread uses these once it runs.
    boost::asio::io_context io {1};
    boost::asio::ip::tcp::acceptor acceptor;
    const servers_t servers;
    const std::chrono::milliseconds patience;

    const std::uint16_t port;
    std::thread thread;
  };

  /**
   * @brief Move a connection to the socket of another server.
   * @details The server then sees the client's own address, which decides about encryption, for example.
   * @param to Must not be open yet, and stays closed if this fails.
   */
  boost::system::error_code hand_over(boost::asio::ip::tcp::socket &from, boost::asio::ip::tcp::socket::lowest_layer_type &to);

  /// Whether a packet opens the video or audio connection that got this payload during the RTSP handshake.
  bool is_ping(std::span<const std::uint8_t> packet, std::string_view payload);

  /// Whether a packet opens the control connection that got this number during the RTSP handshake.
  bool is_control_connect(std::span<const std::uint8_t> packet, std::uint32_t connect_data);
}  // namespace single_port

namespace rtsp_stream {
  /// Look after a connection that another port accepted. Declared here because rtsp.h does without Boost.Asio.
  void take_connection(boost::asio::ip::tcp::socket &accepted);
}  // namespace rtsp_stream
