/**
 * @file src/webrtc_udp_port.cpp
 * @brief One UDP port for all browser streams from outside the home network.
 */
// class header include
#include "webrtc_udp_port.h"

// standard includes
#include <algorithm>
#include <chrono>
#include <utility>

// lib includes
#include <boost/asio/buffer.hpp>
#include <boost/asio/post.hpp>

namespace asio = boost::asio;
using asio::ip::udp;
using boost::system::error_code;

namespace webrtc_ice {
  namespace {
    // A browser uses an address or two. More only pile up when it changes networks.
    constexpr std::size_t max_paths_per_stream = 8;

    /// Make room for the largest video frames, whose packets come in one burst.
    void enlarge_buffers(udp::socket &socket) {
      constexpr int size = 4 * 1024 * 1024;
      error_code ignored;
      socket.set_option(asio::socket_base::receive_buffer_size {size}, ignored);
      socket.set_option(asio::socket_base::send_buffer_size {size}, ignored);
    }
  }  // namespace

  struct udp_port_t::stream_t {
    credentials_t credentials;
    endpoint_t libwebrtc;
  };

  /// One address of a browser. libwebrtc tells them apart by where packets come from, so each has its own socket.
  struct udp_port_t::path_t {
    std::shared_ptr<stream_t> stream;
    endpoint_t browser;
    udp::socket socket;
    std::chrono::steady_clock::time_point last_used;
    packet_t buffer;
  };

  std::shared_ptr<udp_port_t> udp_port_t::open(const endpoint_t &address, hooks_t hooks) {
    return std::shared_ptr<udp_port_t> {new udp_port_t {address, std::move(hooks)}};
  }

  udp_port_t::udp_port_t(const endpoint_t &address, hooks_t hooks):
      hooks {std::move(hooks)},
      socket {io, address},
      port {socket.local_endpoint().port()} {
    enlarge_buffers(socket);
    receive_from_browsers();
    thread = std::thread {[this] {
      if (this->hooks.on_start) {
        this->hooks.on_start();
      }
      io.run();
    }};
  }

  udp_port_t::~udp_port_t() {
    io.stop();
    thread.join();
  }

  std::uint16_t udp_port_t::number() const {
    return port;
  }

  std::shared_ptr<void> udp_port_t::admit(credentials_t credentials, const endpoint_t &libwebrtc) {
    const auto stream = std::make_shared<stream_t>(stream_t {std::move(credentials), libwebrtc});
    asio::post(io, [this, stream] {
      streams.push_back(stream);
    });
    return {stream.get(), [self = shared_from_this(), stream](void *) {
              // This may be the last user of the port. The task doesn't count as one,
              // because the thread that runs it can't destroy itself.
              asio::post(self->io, [&port = *self, stream] {
                port.remove(stream);
              });
            }};
  }

  void udp_port_t::receive_from_browsers() {
    socket.async_receive_from(asio::buffer(buffer), sender, [this](const error_code &error, std::size_t size) {
      // An error only concerns one packet, e.g. an earlier one that a browser no longer accepted.
      if (!error) {
        pass_to_libwebrtc(std::span {buffer}.first(size));
      }
      receive_from_browsers();
    });
  }

  void udp_port_t::receive_from_libwebrtc(std::shared_ptr<path_t> path) {
    auto &source = *path;
    source.socket.async_receive(asio::buffer(source.buffer), [this, path = std::move(path)](const error_code &error, std::size_t size) mutable {
      if (!path->socket.is_open()) {
        return;
      }
      if (!error) {
        error_code ignored;
        socket.send_to(asio::buffer(path->buffer, size), path->browser, 0, ignored);
      }
      receive_from_libwebrtc(std::move(path));
    });
  }

  void udp_port_t::pass_to_libwebrtc(std::span<const std::uint8_t> packet) {
    auto path = paths.find(sender);
    // Look at known addresses, too: a router may have passed one on to the browser of another stream.
    const auto stream = std::ranges::find_if(streams, [&](const auto &candidate) {
      return is_connection_check(packet, candidate->credentials);
    });
    if (stream != streams.end() && (path == paths.end() || path->second->stream != *stream)) {
      path = open_path(*stream);
    }
    if (path == paths.end()) {
      return;
    }

    path->second->last_used = std::chrono::steady_clock::now();
    error_code ignored;
    path->second->socket.send(asio::buffer(packet.data(), packet.size()), 0, ignored);
  }

  udp_port_t::paths_t::iterator udp_port_t::open_path(const std::shared_ptr<stream_t> &stream) {
    if (const auto previous = paths.find(sender); previous != paths.end()) {
      close_path(previous);
    }
    std::size_t count = 0;
    auto oldest = paths.end();
    for (auto path = paths.begin(); path != paths.end(); ++path) {
      if (path->second->stream == stream) {
        ++count;
        if (oldest == paths.end() || path->second->last_used < oldest->second->last_used) {
          oldest = path;
        }
      }
    }
    if (count >= max_paths_per_stream) {
      close_path(oldest);
    }

    const auto path = std::make_shared<path_t>(path_t {stream, sender, udp::socket {io}, {}, {}});
    error_code error;
    path->socket.connect(stream->libwebrtc, error);
    if (error) {
      return paths.end();
    }
    enlarge_buffers(path->socket);
    receive_from_libwebrtc(path);
    if (hooks.on_browser) {
      hooks.on_browser(sender);
    }
    return paths.emplace(sender, path).first;
  }

  udp_port_t::paths_t::iterator udp_port_t::close_path(paths_t::iterator path) {
    // Ends the receive, which still holds on to the path.
    error_code ignored;
    path->second->socket.close(ignored);
    return paths.erase(path);
  }

  void udp_port_t::remove(const std::shared_ptr<stream_t> &stream) {
    std::erase(streams, stream);
    for (auto path = paths.begin(); path != paths.end();) {
      path = path->second->stream == stream ? close_path(path) : std::next(path);
    }
  }
}  // namespace webrtc_ice
