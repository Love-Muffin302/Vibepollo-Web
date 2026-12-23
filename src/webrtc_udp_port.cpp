/**
 * @file src/webrtc_udp_port.cpp
 * @brief One UDP port for all streams from outside the home network.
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
    // A client uses an address or two. More only pile up when it changes networks.
    constexpr std::size_t max_paths_per_stream = 8;

    /// Make room for the largest video frames, whose packets come in one burst.
    void enlarge_buffers(udp::socket &socket) {
      constexpr int size = 4 * 1024 * 1024;
      error_code ignored;
      socket.set_option(asio::socket_base::receive_buffer_size {size}, ignored);
      socket.set_option(asio::socket_base::send_buffer_size {size}, ignored);
    }
  }  // namespace

  /// One address of a client. The stream tells them apart by where packets come from, so each has its own socket.
  struct udp_port_t::path_t {
    std::shared_ptr<const stream_t> stream;
    endpoint_t client;
    udp::socket socket;
    std::chrono::steady_clock::time_point last_used;
    packet_t buffer;
    bool ending = false;

    /// Wait for the packets that the stream sent last. Without them, its client wouldn't notice the end right away.
    void close_if_done() {
      error_code ignored;
      if (ending && socket.available(ignored) == 0) {
        socket.close(ignored);
      }
    }
  };

  std::shared_ptr<udp_port_t> udp_port_t::open(const endpoint_t &address, std::function<void()> on_start) {
    return std::shared_ptr<udp_port_t> {new udp_port_t {address, std::move(on_start)}};
  }

  udp_port_t::udp_port_t(const endpoint_t &address, std::function<void()> on_start):
      socket {io, address},
      port {socket.local_endpoint().port()} {
    enlarge_buffers(socket);
    receive_from_clients();
    thread = std::thread {[this, on_start = std::move(on_start)] {
      if (on_start) {
        on_start();
      }
      io.run();
    }};
  }

  udp_port_t::~udp_port_t() {
    // All streams are over. The thread ends once their last packets are on the way.
    asio::post(io, [this] {
      closing = true;
      error_code ignored;
      socket.cancel(ignored);
    });
    thread.join();
  }

  std::uint16_t udp_port_t::number() const {
    return port;
  }

  std::shared_ptr<void> udp_port_t::admit(stream_t stream) {
    const auto admitted = std::make_shared<stream_t>(std::move(stream));
    asio::post(io, [this, admitted] {
      streams.push_back(admitted);
    });
    return {admitted.get(), [self = shared_from_this(), admitted](void *) {
              // This may be the last user of the port. The task doesn't count as one,
              // because the thread that runs it can't destroy itself.
              asio::post(self->io, [&port = *self, admitted] {
                port.remove(admitted);
              });
            }};
  }

  void udp_port_t::receive_from_clients() {
    socket.async_receive_from(asio::buffer(buffer), sender, [this](const error_code &error, std::size_t size) {
      if (closing) {
        return;
      }
      // An error only concerns one packet, e.g. an earlier one that a client no longer accepted.
      if (!error) {
        pass_to_stream(std::span {buffer}.first(size));
      }
      receive_from_clients();
    });
  }

  void udp_port_t::receive_from_stream(std::shared_ptr<path_t> path) {
    auto &source = *path;
    source.socket.async_receive(asio::buffer(source.buffer), [this, path = std::move(path)](const error_code &error, std::size_t size) mutable {
      if (!error) {
        error_code ignored;
        socket.send_to(asio::buffer(path->buffer, size), path->client, 0, ignored);
      }
      path->close_if_done();
      if (path->socket.is_open()) {
        receive_from_stream(std::move(path));
      }
    });
  }

  void udp_port_t::pass_to_stream(std::span<const std::uint8_t> packet) {
    auto path = paths.find(sender);
    // Look at known addresses, too: a router may have passed one on to the client of another stream.
    const auto stream = std::ranges::find_if(streams, [&](const auto &candidate) {
      return candidate->recognises(packet);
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

  udp_port_t::paths_t::iterator udp_port_t::open_path(const std::shared_ptr<const stream_t> &stream) {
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
    path->socket.connect(stream->address, error);
    if (error) {
      return paths.end();
    }
    enlarge_buffers(path->socket);
    receive_from_stream(path);
    if (stream->on_client) {
      stream->on_client(sender);
    }
    return paths.emplace(sender, path).first;
  }

  udp_port_t::paths_t::iterator udp_port_t::close_path(paths_t::iterator path) {
    // The receive still holds on to the path until the socket is closed.
    path->second->ending = true;
    path->second->close_if_done();
    return paths.erase(path);
  }

  void udp_port_t::remove(const std::shared_ptr<const stream_t> &stream) {
    std::erase(streams, stream);
    for (auto path = paths.begin(); path != paths.end();) {
      path = path->second->stream == stream ? close_path(path) : std::next(path);
    }
  }
}  // namespace webrtc_ice
