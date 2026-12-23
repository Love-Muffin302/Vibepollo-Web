/**
 * @file tests/unit/test_single_port.cpp
 * @brief Test the port that takes in all connections of Moonlight, with sockets on this machine.
 */
#include "../tests_common.h"
#include "src/single_port.h"

#include <algorithm>
#include <array>
#include <boost/asio.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

using boost::asio::ip::tcp;
using boost::system::error_code;
using namespace std::literals;

namespace {
  const auto loopback = boost::asio::ip::address_v4::loopback();

  /// A server that takes connections over, answers them with its name, and notes what it got.
  class server_t {
  public:
    explicit server_t(std::string name):
        name {std::move(name)} {
    }

    single_port::server_t take() {
      return [this](tcp::socket &accepted) {
        tcp::socket connection {io};
        ASSERT_FALSE(single_port::hand_over(accepted, connection.lowest_layer()));
        EXPECT_FALSE(accepted.is_open());
        client = connection.remote_endpoint();
        std::array<char, 256> buffer;
        request.assign(buffer.data(), connection.read_some(boost::asio::buffer(buffer)));
        boost::asio::write(connection, boost::asio::buffer(name));
      };
    }

    const std::string name;
    std::string request;
    tcp::endpoint client;

  private:
    boost::asio::io_context io;
  };

  class SinglePort: public testing::Test {
  protected:
    tcp::socket connect() {
      tcp::socket client {io};
      client.connect({loopback, port->number()});
      return client;
    }

    /// Everything that comes back until the connection is closed.
    std::string read(tcp::socket &client) {
      std::string answer;
      error_code error;
      boost::asio::read(client, boost::asio::dynamic_buffer(answer), error);
      return answer;
    }

    std::string ask(std::string_view request) {
      auto client = connect();
      boost::asio::write(client, boost::asio::buffer(request));
      return read(client);
    }

    boost::asio::io_context io;
    server_t https {"https"};
    server_t http {"http"};
    server_t rtsp {"rtsp"};
    std::optional<single_port::tcp_port_t> port {std::in_place, tcp::endpoint {loopback, 0}, single_port::servers_t {https.take(), http.take(), rtsp.take()}, 200ms};
  };
}  // namespace

TEST_F(SinglePort, FindsTheServerForAConnection) {
  EXPECT_EQ(ask("\x16\x03\x01\x02"sv), "https");
  EXPECT_EQ(https.request, "\x16\x03\x01\x02"sv);

  for (const auto request : {"GET /serverinfo HTTP/1.1\r\n"sv, "POST /pair HTTP/1.1\r\n"sv}) {
    EXPECT_EQ(ask(request), "http");
    EXPECT_EQ(http.request, request);
  }
  // The last one is encrypted, which its first bit tells.
  for (const auto request : {"OPTIONS rtsp://"sv, "DESCRIBE rtsp://"sv, "SETUP streamid=audio"sv, "ANNOUNCE streamid=control"sv, "PLAY /"sv, "\x80\x00\x01\x00"sv}) {
    EXPECT_EQ(ask(request), "rtsp");
    EXPECT_EQ(rtsp.request, request);
  }
}

TEST_F(SinglePort, ShowsTheServerWhoTheClientIs) {
  auto client = connect();
  const auto address = client.local_endpoint();
  boost::asio::write(client, boost::asio::buffer("GET /"sv));
  EXPECT_EQ(read(client), "http");
  EXPECT_EQ(http.client, address);
}

TEST_F(SinglePort, DoesNotWaitForSilentClients) {
  auto silent = connect();
  connect().close();
  // The others come through meanwhile.
  EXPECT_EQ(ask("GET /"sv), "http");

  EXPECT_EQ(read(silent), "");
  EXPECT_EQ(ask("GET /"sv), "http");
  EXPECT_TRUE(https.request.empty() && rtsp.request.empty());
}

TEST_F(SinglePort, ClosesWhatNobodyTakes) {
  port.emplace(tcp::endpoint {loopback, 0}, single_port::servers_t {[](auto &) {}, [](auto &) {}, [](auto &) {}});
  EXPECT_EQ(ask("GET /"sv), "");
}

TEST_F(SinglePort, CanBeOpenedAgainRightAfterItClosed) {
  auto waiting = connect();
  const tcp::endpoint address {loopback, port->number()};
  port.reset();
  EXPECT_EQ(read(waiting), "");
  EXPECT_NO_THROW(port.emplace(address, single_port::servers_t {}));
}

TEST_F(SinglePort, ReportsThatThePortIsTaken) {
  EXPECT_THROW((single_port::tcp_port_t {{loopback, port->number()}, {}}), boost::system::system_error);
}

TEST(SinglePortPackets, TellTheirConnection) {
  using bytes_t = std::vector<std::uint8_t>;

  // What Moonlight sends first for video and audio: the payload and a counter.
  const auto payload = "0123456789abcdef"sv;
  bytes_t ping {payload.begin(), payload.end()};
  EXPECT_FALSE(single_port::is_ping(ping, payload));
  ping.insert(ping.end(), {0, 0, 0, 1});
  EXPECT_TRUE(single_port::is_ping(ping, payload));
  EXPECT_FALSE(single_port::is_ping(ping, "0123456789abcdee"sv));
  EXPECT_FALSE(single_port::is_ping(ping, ""sv));
  EXPECT_FALSE(single_port::is_ping({}, payload));

  // How ENet asks for a connection, see ENetProtocolConnect in enet/protocol.h.
  bytes_t connect(52);
  connect[0] = 0x8F;
  connect[1] = 0xFF;
  connect[4] = 0x82;
  connect[5] = 0xFF;
  std::ranges::copy(bytes_t {0xDE, 0xAD, 0xBE, 0xEF}, connect.end() - 4);
  EXPECT_TRUE(single_port::is_control_connect(connect, 0xDEADBEEF));
  EXPECT_FALSE(single_port::is_control_connect(connect, 0xEFBEADDE));
  EXPECT_FALSE(single_port::is_control_connect(std::span {connect}.first(51), 0xDEADBEEF));
  EXPECT_FALSE(single_port::is_control_connect({}, 0));
  for (const auto i : {0, 1, 4}) {
    auto other = connect;
    other[i] ^= 1;
    EXPECT_FALSE(single_port::is_control_connect(other, 0xDEADBEEF)) << i;
  }
  EXPECT_FALSE(single_port::is_ping(connect, payload));
  EXPECT_FALSE(single_port::is_control_connect(ping, 0));
}
