/**
 * @file src/webrtc_udp_port.h
 * @brief One UDP port for all streams from outside the home network.
 */
#pragma once

// standard includes
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <thread>
#include <vector>

// lib includes
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>

namespace webrtc_ice {
  /**
   * @brief Takes the connections of all streams in on one UDP port.
   * @details libwebrtc opens random ports, and our wrapper has no setting for
   *          them, so a router would have to forward thousands of ports. This
   *          passes packets on between one known port and libwebrtc's instead.
   *          It does the same for the three ports of Moonlight, see single_port.h.
   *          Whoever doesn't know the secret of a stream gets no answer.
   */
  class udp_port_t: public std::enable_shared_from_this<udp_port_t> {
  public:
    using endpoint_t = boost::asio::ip::udp::endpoint;

    /// The functions are called on the thread that passes the packets on, so they must be quick.
    struct stream_t {
      /// Whether a packet shows that its sender belongs to this stream. A client opens each connection with one.
      std::function<bool(std::span<const std::uint8_t> packet)> recognises;
      endpoint_t address;  ///< Where the stream waits for its packets
      std::function<void(const endpoint_t &client)> on_client {};  ///< A client came in from a new address
    };

    /**
     * @brief Open the port.
     * @param on_start Called on the thread that passes the packets on.
     * @throws boost::system::system_error if that fails, e.g. because the port is taken.
     */
    static std::shared_ptr<udp_port_t> open(const endpoint_t &address, std::function<void()> on_start = {});

    ~udp_port_t();

    std::uint16_t number() const;

    /**
     * @brief Let the client of a stream in.
     * @return Keep this until the stream ends. It keeps the port open, too.
     */
    [[nodiscard]] std::shared_ptr<void> admit(stream_t stream);

  private:
    struct path_t;
    using packet_t = std::array<std::uint8_t, 2048>;  // All streams stay below the usual limit of 1500 bytes.
    using paths_t = std::map<endpoint_t, std::shared_ptr<path_t>>;

    udp_port_t(const endpoint_t &address, std::function<void()> on_start);

    void receive_from_clients();
    void receive_from_stream(std::shared_ptr<path_t> path);
    void pass_to_stream(std::span<const std::uint8_t> packet);
    paths_t::iterator open_path(const std::shared_ptr<const stream_t> &stream);
    paths_t::iterator close_path(paths_t::iterator path);
    void remove(const std::shared_ptr<const stream_t> &stream);

    // Only the thread uses these once it runs.
    boost::asio::io_context io {1};
    boost::asio::ip::udp::socket socket;
    packet_t buffer;
    endpoint_t sender;  // of the packet in the buffer
    std::vector<std::shared_ptr<const stream_t>> streams;
    paths_t paths;  // by the client's address
    bool closing = false;

    const std::uint16_t port;
    std::thread thread;
  };
}  // namespace webrtc_ice
