/**
 * @file tests/unit/test_webrtc_udp_port.cpp
 * @brief Test the UDP port that all streams share, with sockets on this machine.
 */
#include "../tests_common.h"
#include "src/webrtc_ice.h"
#include "src/webrtc_udp_port.h"

#include <atomic>
#include <boost/asio.hpp>
#include <chrono>
#include <openssl/evp.h>
#include <openssl/hmac.h>

using boost::asio::ip::udp;
using boost::system::error_code;
using webrtc_ice::credentials_t;
using webrtc_ice::udp_port_t;
using namespace std::literals;

namespace {
  using bytes_t = std::vector<std::uint8_t>;

  const credentials_t alice {"alic", "the password of the first stream"};
  const credentials_t bob {"bobb", "the password of the second stream"};

  bytes_t bytes(std::string_view text) {
    return {text.begin(), text.end()};
  }

  /// The packet that a browser opens a connection with. The number tells several of them apart.
  bytes_t connection_check(const credentials_t &credentials, std::uint8_t number = 0) {
    const auto user = credentials.ufrag + ":them";
    bytes_t packet {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42, number, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    packet.insert(packet.end(), {0x00, 0x06, 0x00, static_cast<std::uint8_t>(user.size())});
    packet.insert(packet.end(), user.begin(), user.end());
    packet.resize((packet.size() + 3) / 4 * 4);
    packet[3] = static_cast<std::uint8_t>(packet.size() - 20 + 24);

    std::array<std::uint8_t, EVP_MAX_MD_SIZE> signature;
    HMAC(EVP_sha1(), credentials.password.data(), static_cast<int>(credentials.password.size()), packet.data(), packet.size(), signature.data(), nullptr);
    packet.insert(packet.end(), {0x00, 0x08, 0x00, 20});
    packet.insert(packet.end(), signature.begin(), signature.begin() + 20);
    return packet;
  }

  /// A browser, or libwebrtc.
  class peer_t {
  public:
    udp::endpoint address() const {
      return socket.local_endpoint();
    }

    void send(const udp::endpoint &to, const bytes_t &packet) {
      socket.send_to(boost::asio::buffer(packet), to);
    }

    /// The next packet, or an empty one if none comes.
    bytes_t receive(std::chrono::milliseconds timeout = 5s) {
      bytes_t packet;
      start(packet);
      io.restart();
      io.run_for(timeout);
      if (!io.stopped()) {
        socket.cancel();
        io.run();
      }
      return packet;
    }

    udp::endpoint sender;  // of the last packet

  private:
    void start(bytes_t &packet) {
      packet.resize(2048);
      socket.async_receive_from(boost::asio::buffer(packet), sender, [this, &packet](const error_code &error, std::size_t size) {
        packet.resize(error ? 0 : size);
        // Windows reports here that nobody took an earlier packet.
        if (error && error != boost::asio::error::operation_aborted) {
          start(packet);
        }
      });
    }

    boost::asio::io_context io;
    udp::socket socket {io, udp::endpoint {boost::asio::ip::address_v4::loopback(), 0}};
  };

  class WebRtcUdpPort: public testing::Test {
  protected:
    /// Let the browser in that knows this password.
    std::shared_ptr<void> admit(const credentials_t &credentials, const peer_t &libwebrtc) {
      return port->admit({
        [credentials](auto packet) {
          return webrtc_ice::is_connection_check(packet, credentials);
        },
        libwebrtc.address(),
        [this](const auto &) {
          ++browsers;
        },
      });
    }

    /// Let a browser in, and return the address that libwebrtc sees it at.
    udp::endpoint connect(peer_t &browser, peer_t &libwebrtc, const credentials_t &credentials, std::uint8_t number = 0) {
      const auto check = connection_check(credentials, number);
      browser.send(address, check);
      EXPECT_EQ(libwebrtc.receive(), check);
      return libwebrtc.sender;
    }

    std::atomic<int> browsers = 0;
    std::shared_ptr<udp_port_t> port = udp_port_t::open({boost::asio::ip::address_v4::loopback(), 0});
    const udp::endpoint address {boost::asio::ip::address_v4::loopback(), port->number()};
  };
}  // namespace

TEST_F(WebRtcUdpPort, PassesPacketsBothWays) {
  peer_t browser, libwebrtc;
  const auto access = admit(alice, libwebrtc);
  const auto seen_as = connect(browser, libwebrtc, alice);
  EXPECT_NE(seen_as, browser.address());

  libwebrtc.send(seen_as, bytes("video"));
  EXPECT_EQ(browser.receive(), bytes("video"));
  // The browser only takes packets from the address it knows.
  EXPECT_EQ(browser.sender, address);

  browser.send(address, bytes("input"));
  EXPECT_EQ(libwebrtc.receive(), bytes("input"));
  EXPECT_EQ(libwebrtc.sender, seen_as);

  const bytes_t large(1500, 7);
  libwebrtc.send(seen_as, large);
  EXPECT_EQ(browser.receive(), large);
  EXPECT_EQ(browsers, 1);
}

TEST_F(WebRtcUdpPort, IgnoresStrangers) {
  peer_t stranger, browser, libwebrtc;
  const auto access = admit(alice, libwebrtc);

  auto changed = connection_check(alice);
  changed.back() ^= 1;
  stranger.send(address, changed);
  stranger.send(address, bytes("video"));
  stranger.send(address, {});
  stranger.send(address, bytes_t(3000, 0));
  stranger.send(address, connection_check(bob));
  stranger.send(address, connection_check({alice.ufrag, bob.password}));

  // The first packet to arrive is the browser's, although the others came before it.
  connect(browser, libwebrtc, alice);
  EXPECT_EQ(browsers, 1);
  EXPECT_TRUE(stranger.receive(50ms).empty());
}

TEST_F(WebRtcUdpPort, KeepsTheAddressesOfABrowserApart) {
  peer_t wifi, cable, libwebrtc;
  const auto access = admit(alice, libwebrtc);
  const auto wifi_seen_as = connect(wifi, libwebrtc, alice, 1);
  const auto cable_seen_as = connect(cable, libwebrtc, alice, 2);
  EXPECT_NE(wifi_seen_as, cable_seen_as);

  libwebrtc.send(cable_seen_as, bytes("to cable"));
  libwebrtc.send(wifi_seen_as, bytes("to wifi"));
  EXPECT_EQ(wifi.receive(), bytes("to wifi"));
  EXPECT_EQ(cable.receive(), bytes("to cable"));

  // Checking again keeps the connection.
  EXPECT_EQ(connect(wifi, libwebrtc, alice, 3), wifi_seen_as);
  EXPECT_EQ(browsers, 2);
}

TEST_F(WebRtcUdpPort, SharesThePortBetweenStreams) {
  peer_t first_browser, second_browser, first_libwebrtc, second_libwebrtc;
  auto first = admit(alice, first_libwebrtc);
  const auto second = admit(bob, second_libwebrtc);
  const auto first_seen_as = connect(first_browser, first_libwebrtc, alice);
  const auto second_seen_as = connect(second_browser, second_libwebrtc, bob);

  first.reset();
  // The end of a stream closes the way in both directions, and for new addresses.
  peer_t late_browser;
  first_browser.send(address, bytes("input"));
  late_browser.send(address, connection_check(alice));
  second_browser.send(address, bytes("input"));
  EXPECT_EQ(second_libwebrtc.receive(), bytes("input"));
  first_libwebrtc.send(first_seen_as, bytes("video"));
  second_libwebrtc.send(second_seen_as, bytes("video"));
  EXPECT_EQ(second_browser.receive(), bytes("video"));
  EXPECT_TRUE(first_libwebrtc.receive(50ms).empty());
  EXPECT_TRUE(first_browser.receive(50ms).empty());
  EXPECT_EQ(browsers, 2);
}

TEST_F(WebRtcUdpPort, PassesOnWhatAStreamSentLast) {
  peer_t browser, libwebrtc;
  // The end of the last stream closes the port as well.
  for (const bool last : {false, true}) {
    auto access = admit(alice, libwebrtc);
    const auto seen_as = connect(browser, libwebrtc, alice);
    if (last) {
      port.reset();
    }
    for (std::uint8_t i = 0; i < 100; ++i) {
      libwebrtc.send(seen_as, {i});
    }
    access.reset();
    for (std::uint8_t i = 0; i < 100; ++i) {
      ASSERT_EQ(browser.receive(1s), bytes_t {i}) << last;
    }
  }
}

TEST_F(WebRtcUdpPort, GivesAnAddressToTheStreamThatUsesItNow) {
  peer_t browser, first_libwebrtc, second_libwebrtc;
  const auto first = admit(alice, first_libwebrtc);
  const auto second = admit(bob, second_libwebrtc);
  connect(browser, first_libwebrtc, alice);

  const auto seen_as = connect(browser, second_libwebrtc, bob);
  second_libwebrtc.send(seen_as, bytes("video"));
  EXPECT_EQ(browser.receive(), bytes("video"));
  browser.send(address, bytes("input"));
  EXPECT_EQ(second_libwebrtc.receive(), bytes("input"));
  EXPECT_TRUE(first_libwebrtc.receive(50ms).empty());
}

TEST_F(WebRtcUdpPort, ForgetsTheAddressThatWasQuietTheLongest) {
  peer_t libwebrtc;
  const auto access = admit(alice, libwebrtc);
  std::array<peer_t, 9> places;
  std::array<udp::endpoint, 9> seen_as;
  for (std::uint8_t i = 0; i < 8; ++i) {
    seen_as[i] = connect(places[i], libwebrtc, alice, i);
  }
  // The first one stays in use, so the ninth takes the place of the second.
  places[0].send(address, bytes("input"));
  EXPECT_EQ(libwebrtc.receive(), bytes("input"));
  seen_as[8] = connect(places[8], libwebrtc, alice, 8);

  places[1].send(address, bytes("forgotten"));
  for (const auto i : {0, 2, 8}) {
    places[i].send(address, bytes("input"));
    EXPECT_EQ(libwebrtc.receive(), bytes("input"));
    EXPECT_EQ(libwebrtc.sender, seen_as[i]);
  }
  // It gets in again the same way as before.
  connect(places[1], libwebrtc, alice, 9);
}

TEST_F(WebRtcUdpPort, GoesOnWhenAPeerIsGone) {
  peer_t browser, libwebrtc;
  auto gone_browser = std::make_unique<peer_t>();
  auto gone_libwebrtc = std::make_unique<peer_t>();
  const auto access = admit(alice, libwebrtc);
  const auto other_access = admit(bob, *gone_libwebrtc);
  const auto seen_as = connect(browser, libwebrtc, alice, 1);
  const auto gone_seen_as = connect(*gone_browser, libwebrtc, alice, 2);
  peer_t unlucky_browser;
  connect(unlucky_browser, *gone_libwebrtc, bob);

  gone_browser.reset();
  gone_libwebrtc.reset();
  for (int i = 0; i < 20; ++i) {
    libwebrtc.send(gone_seen_as, bytes("lost"));
    unlucky_browser.send(address, bytes("lost"));
    libwebrtc.send(seen_as, bytes("video"));
    EXPECT_EQ(browser.receive(), bytes("video"));
    browser.send(address, bytes("input"));
    EXPECT_EQ(libwebrtc.receive(), bytes("input"));
  }
}

TEST_F(WebRtcUdpPort, StaysOpenAsLongAsAStreamNeedsIt) {
  peer_t browser, libwebrtc;
  auto access = admit(alice, libwebrtc);
  port.reset();
  connect(browser, libwebrtc, alice);
  EXPECT_THROW((void) udp_port_t::open(address), boost::system::system_error);

  access.reset();
  EXPECT_NO_THROW((void) udp_port_t::open(address));
}

TEST(WebRtcUdpPortThread, IsPreparedFirst) {
  std::atomic<bool> started = false;
  std::thread::id thread;
  {
    peer_t client, stream;
    const auto port = udp_port_t::open({boost::asio::ip::address_v4::loopback(), 0}, [&] {
      thread = std::this_thread::get_id();
      started = true;
    });
    const auto access = port->admit({
      [&](auto) {
        return started.load();
      },
      stream.address(),
    });
    client.send({boost::asio::ip::address_v4::loopback(), port->number()}, bytes("hello"));
    EXPECT_EQ(stream.receive(), bytes("hello"));
  }
  EXPECT_TRUE(started);
  EXPECT_NE(thread, std::this_thread::get_id());
}
