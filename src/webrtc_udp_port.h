/**
 * @file src/webrtc_udp_port.h
 * @brief One UDP port for all browser streams from outside the home network.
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

// local includes
#include "webrtc_ice.h"

namespace webrtc_ice {
  /**
   * @brief Takes the connections of all browser streams in on one UDP port.
   * @details libwebrtc opens random ports, and our wrapper has no setting for
   *          them, so a router would have to forward thousands of ports. This
   *          passes packets on between one known port and libwebrtc's instead.
   *          Whoever doesn't know the password of a stream gets no answer.
   */
  class udp_port_t: public std::enable_shared_from_this<udp_port_t> {
  public:
    using endpoint_t = boost::asio::ip::udp::endpoint;

    /// Called on the thread that passes the packets on, so they must be quick.
    struct hooks_t {
      std::function<void()> on_start;
      std::function<void(const endpoint_t &browser)> on_browser;  ///< A browser came in from a new address
    };

    /**
     * @brief Open the port.
     * @throws boost::system::system_error if that fails, e.g. because the port is taken.
     */
    static std::shared_ptr<udp_port_t> open(const endpoint_t &address, hooks_t hooks = {});

    ~udp_port_t();

    std::uint16_t number() const;

    /**
     * @brief Let the browser of one stream in.
     * @param libwebrtc Where libwebrtc waits for the packets of this stream.
     * @return Keep this until the stream ends. It keeps the port open, too.
     */
    [[nodiscard]] std::shared_ptr<void> admit(credentials_t credentials, const endpoint_t &libwebrtc);

  private:
    struct stream_t;
    struct path_t;
    using packet_t = std::array<std::uint8_t, 2048>;  // WebRTC stays below the usual limit of 1500 bytes.
    using paths_t = std::map<endpoint_t, std::shared_ptr<path_t>>;

    udp_port_t(const endpoint_t &address, hooks_t hooks);

    void receive_from_browsers();
    void receive_from_libwebrtc(std::shared_ptr<path_t> path);
    void pass_to_libwebrtc(std::span<const std::uint8_t> packet);
    paths_t::iterator open_path(const std::shared_ptr<stream_t> &stream);
    paths_t::iterator close_path(paths_t::iterator path);
    void remove(const std::shared_ptr<stream_t> &stream);

    // Only the thread uses these once it runs.
    boost::asio::io_context io {1};
    hooks_t hooks;
    boost::asio::ip::udp::socket socket;
    packet_t buffer;
    endpoint_t sender;  // of the packet in the buffer
    std::vector<std::shared_ptr<stream_t>> streams;
    paths_t paths;  // by the browser's address

    const std::uint16_t port;
    std::thread thread;
  };
}  // namespace webrtc_ice
