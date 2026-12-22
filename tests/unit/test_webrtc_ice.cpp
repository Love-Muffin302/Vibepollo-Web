/**
 * @file tests/unit/test_webrtc_ice.cpp
 * @brief Test the server list for browsers and the search for the host's public address.
 */
#include "../tests_common.h"
#include "src/webrtc_ice.h"

#include <atomic>
#include <boost/asio.hpp>
#include <chrono>
#include <functional>
#include <thread>

using boost::asio::ip::udp;
using namespace std::literals;

namespace {
  using bytes_t = std::vector<std::uint8_t>;
  using replies_t = std::vector<bytes_t>;

  constexpr webrtc_ice::transaction_id_t transaction_id {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

  bytes_t attribute(std::uint16_t type, bytes_t value) {
    bytes_t result {
      static_cast<std::uint8_t>(type >> 8),
      static_cast<std::uint8_t>(type),
      static_cast<std::uint8_t>(value.size() >> 8),
      static_cast<std::uint8_t>(value.size()),
    };
    value.resize((value.size() + 3) / 4 * 4);
    result.insert(result.end(), value.begin(), value.end());
    return result;
  }

  // 203.0.113.7:50000, as it is and combined with the magic cookie 21 12 A4 42.
  const bytes_t mapped_address = attribute(0x0001, {0, 1, 0xC3, 0x50, 203, 0, 113, 7});
  const bytes_t xor_mapped_address = attribute(0x0020, {0, 1, 0xC3 ^ 0x21, 0x50 ^ 0x12, 203 ^ 0x21, 0 ^ 0x12, 113 ^ 0xA4, 7 ^ 0x42});

  template<class Id>
  bytes_t answer(const Id &id, std::initializer_list<bytes_t> attributes) {
    bytes_t body;
    for (const auto &each : attributes) {
      body.insert(body.end(), each.begin(), each.end());
    }
    bytes_t message {0x01, 0x01, static_cast<std::uint8_t>(body.size() >> 8), static_cast<std::uint8_t>(body.size()), 0x21, 0x12, 0xA4, 0x42};
    message.insert(message.end(), std::begin(id), std::end(id));
    message.insert(message.end(), body.begin(), body.end());
    return message;
  }

  /// Answers STUN requests on this machine the way a test tells it to.
  class fake_server_t {
  public:
    using reply_t = std::function<replies_t(int request_number, std::span<const std::uint8_t> id)>;

    explicit fake_server_t(reply_t reply):
        reply {std::move(reply)} {
      receive();
      worker = std::thread {[this] {
        io.run();
      }};
    }

    ~fake_server_t() {
      io.stop();
      worker.join();
    }

    std::string url() const {
      return "stun:127.0.0.1:" + std::to_string(socket.local_endpoint().port());
    }

    std::atomic<int> requests = 0;

  private:
    void receive() {
      socket.async_receive_from(boost::asio::buffer(request), client, [this](const boost::system::error_code &error, std::size_t size) {
        if (!error && size == 20) {
          for (const auto &message : reply(++requests, std::span {request}.subspan(8, 12))) {
            boost::system::error_code ignored;
            socket.send_to(boost::asio::buffer(message), client, 0, ignored);
          }
        }
        receive();
      });
    }

    reply_t reply;
    boost::asio::io_context io;
    udp::socket socket {io, udp::endpoint {boost::asio::ip::address_v4::loopback(), 0}};
    udp::endpoint client;
    std::array<std::uint8_t, 64> request {};
    std::thread worker;
  };

  replies_t stay_silent(int, std::span<const std::uint8_t>) {
    return {};
  }

  replies_t reply_with_address(int, std::span<const std::uint8_t> id) {
    return {answer(id, {xor_mapped_address})};
  }

  nlohmann::json server_list(const std::vector<std::string> &urls) {
    return nlohmann::json::array({{{"urls", urls}}});
  }
}  // namespace

TEST(WebRtcIceServers, NothingConfiguredMeansNoServers) {
  const auto servers = webrtc_ice::browser_servers({});
  EXPECT_EQ(servers.list, nlohmann::json::array());
  EXPECT_TRUE(servers.problems.empty());
}

TEST(WebRtcIceServers, AcceptsWhatPeopleWrite) {
  const auto servers = webrtc_ice::browser_servers({
    .stun_servers = "stun.example.com:3478, STUN:Stun2.Example.com ,stun://stun3.example.com:19302,,stuns:stun4.example.com [2001:db8::1]:3478",
    .turn_servers = "turn.example.com:3478?transport=TCP,turns:turn.example.com:443?transport=tcp, turn:198.51.100.4",
    .turn_username = "player",
    .turn_password = "secret",
  });
  EXPECT_TRUE(servers.problems.empty());
  const auto expected = nlohmann::json::parse(R"([
    {"urls": ["stun:stun.example.com:3478", "stun:stun2.example.com", "stun:stun3.example.com:19302", "stuns:stun4.example.com", "stun:[2001:db8::1]:3478"]},
    {"urls": ["turn:turn.example.com:3478?transport=tcp", "turns:turn.example.com:443?transport=tcp", "turn:198.51.100.4"], "username": "player", "credential": "secret"}
  ])");
  EXPECT_EQ(servers.list, expected);
}

TEST(WebRtcIceServers, SortsServersInTheWrongFieldByTheirScheme) {
  const auto servers = webrtc_ice::browser_servers({
    .stun_servers = "turn:turn.example.com",
    .turn_servers = "stun:stun.example.com",
    .turn_username = "player",
    .turn_password = "secret",
  });
  const auto expected = nlohmann::json::parse(R"([
    {"urls": ["stun:stun.example.com"]},
    {"urls": ["turn:turn.example.com"], "username": "player", "credential": "secret"}
  ])");
  EXPECT_EQ(servers.list, expected);
}

TEST(WebRtcIceServers, LeavesOutWhatABrowserWouldRefuse) {
  const std::vector<std::string> refused {
    "https://stun.example.com",
    "stun.example.com:0",
    "stun.example.com:65536",
    "stun.example.com:port",
    "stun.example.com:",
    "stun.example.com:3478/",
    "stun.example.com?transport=udp",
    "turn:turn.example.com?transport=tls",
    "turn:turn.example.com?transport=udp&ttl=1",
    "stun:",
    "stun:stun:stun.example.com",
    "[2001:db8::1",
    "[fe80::1%eth0]",
    "[stun.example.com]",
    "2001:db8::1",
    "stün.example.com",
  };
  for (const auto &entry : refused) {
    const auto servers = webrtc_ice::browser_servers({
      .stun_servers = "stun.example.com," + entry,
      .turn_servers = {},
      .turn_username = "player",
      .turn_password = "secret",
    });
    EXPECT_EQ(servers.list, server_list({"stun:stun.example.com"})) << entry;
    ASSERT_EQ(servers.problems.size(), 1) << entry;
    EXPECT_NE(servers.problems[0].find("entry 2 of webrtc_stun_servers"), std::string::npos) << servers.problems[0];
  }
}

TEST(WebRtcIceServers, LeavesOutTurnWithoutCredentials) {
  // A browser refuses the whole list when a TURN server lacks one of them.
  for (const auto &[username, password] : {std::pair {""s, ""s}, {"player"s, ""s}, {""s, "secret"s}}) {
    const auto servers = webrtc_ice::browser_servers({
      .stun_servers = "stun.example.com",
      .turn_servers = "turn.example.com",
      .turn_username = username,
      .turn_password = password,
    });
    EXPECT_EQ(servers.list, server_list({"stun:stun.example.com"}));
    ASSERT_EQ(servers.problems.size(), 1);
    EXPECT_NE(servers.problems[0].find("webrtc_turn_password"), std::string::npos);
  }
}

TEST(WebRtcIceServers, ProblemsNeverContainPasswords) {
  const auto servers = webrtc_ice::browser_servers({
    .stun_servers = {},
    .turn_servers = "turn:player:hunter2@turn.example.com",
    .turn_username = {},
    .turn_password = "hunter2",
  });
  EXPECT_EQ(servers.list, nlohmann::json::array());
  ASSERT_FALSE(servers.problems.empty());
  for (const auto &problem : servers.problems) {
    EXPECT_EQ(problem.find("hunter2"), std::string::npos) << problem;
  }
}

TEST(WebRtcIceServers, EnvironmentReplacesTheSettings) {
  const webrtc_ice::settings_t settings {.stun_servers = "stun.example.com", .turn_servers = {}, .turn_username = {}, .turn_password = {}};
  const auto from_settings = server_list({"stun:stun.example.com"});

  // Also an empty list, and options this program doesn't know.
  for (const auto list : {"[]", R"([{"urls": "turn:turn.example.com", "username": "a", "credential": "b", "credentialType": "password"}])"}) {
    const auto servers = webrtc_ice::browser_servers(settings, list);
    EXPECT_EQ(servers.list, nlohmann::json::parse(list));
    EXPECT_TRUE(servers.problems.empty());
  }

  for (const auto wrong : {R"([{"credential": "hunter2")", R"({"credential": "hunter2"})", "\"hunter2\""}) {
    const auto servers = webrtc_ice::browser_servers(settings, wrong);
    EXPECT_EQ(servers.list, from_settings);
    ASSERT_EQ(servers.problems.size(), 1);
    EXPECT_NE(servers.problems[0].find("SUNSHINE_WEBRTC_ICE_SERVERS"), std::string::npos);
    EXPECT_EQ(servers.problems[0].find("hunter2"), std::string::npos);
  }
  EXPECT_EQ(webrtc_ice::browser_servers(settings, "").list, from_settings);
}

TEST(WebRtcStun, ListsServersThatCanTellThePublicAddress) {
  // Also the forms that SUNSHINE_WEBRTC_ICE_SERVERS allows, and nonsense in it.
  const auto list = nlohmann::json::parse(R"([
    {"urls": "stun:stun.example.com:19302"},
    {"urls": ["turn:turn.example.com?transport=udp", "turn:turn.example.com:3478?transport=tcp", "turns:turn2.example.com:443?transport=tcp"]},
    {"urls": ["stun:[2001:db8::1]:3478", "stun.example.com", 5]},
    {"url": "stun:old.example.com"},
    "stun:text.example.com",
    {"urls": null},
    null
  ])");
  const std::vector<webrtc_ice::stun_server_t> expected {
    {"stun.example.com", "19302"},
    {"turn.example.com", "3478"},
    {"turn2.example.com", "3478"},
  };
  EXPECT_EQ(webrtc_ice::stun_servers(list), expected);
}

TEST(WebRtcStun, RequestFollowsTheProtocol) {
  const std::array<std::uint8_t, 20> expected {0, 1, 0, 0, 0x21, 0x12, 0xA4, 0x42, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  EXPECT_EQ(webrtc_ice::stun_request(transaction_id), expected);
}

TEST(WebRtcStun, ReadsTheAddress) {
  using webrtc_ice::address_from_stun_answer;
  const auto software = attribute(0x8022, {'t', 'e', 's', 't', '!'});
  EXPECT_EQ(address_from_stun_answer(answer(transaction_id, {xor_mapped_address}), transaction_id), "203.0.113.7");
  EXPECT_EQ(address_from_stun_answer(answer(transaction_id, {software, xor_mapped_address}), transaction_id), "203.0.113.7");
  EXPECT_EQ(address_from_stun_answer(answer(transaction_id, {mapped_address}), transaction_id), "203.0.113.7");

  // The plain form may have been rewritten on the way, so the other one wins.
  const auto rewritten = attribute(0x0001, {0, 1, 0xC3, 0x50, 192, 168, 1, 5});
  EXPECT_EQ(address_from_stun_answer(answer(transaction_id, {rewritten, xor_mapped_address}), transaction_id), "203.0.113.7");

  // The example answer from RFC 5769, section 2.2.
  // clang-format off
  const bytes_t example {
    0x01, 0x01, 0x00, 0x3c, 0x21, 0x12, 0xa4, 0x42, 0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
    0x80, 0x22, 0x00, 0x0b, 0x74, 0x65, 0x73, 0x74, 0x20, 0x76, 0x65, 0x63, 0x74, 0x6f, 0x72, 0x20,
    0x00, 0x20, 0x00, 0x08, 0x00, 0x01, 0xa1, 0x47, 0xe1, 0x12, 0xa6, 0x43,
    0x00, 0x08, 0x00, 0x14, 0x2b, 0x91, 0xf5, 0x99, 0xfd, 0x9e, 0x90, 0xc3, 0x8c, 0x74, 0x89, 0xf9, 0x2a, 0xf9, 0xba, 0x53, 0xf0, 0x6b, 0xe7, 0xd7,
    0x80, 0x28, 0x00, 0x04, 0xc0, 0x7d, 0x4c, 0x96
  };
  // clang-format on
  const webrtc_ice::transaction_id_t example_id {0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae};
  EXPECT_EQ(address_from_stun_answer(example, example_id), "192.0.2.1");
}

TEST(WebRtcStun, RejectsWrongAnswers) {
  using webrtc_ice::address_from_stun_answer;
  const auto good = answer(transaction_id, {xor_mapped_address});

  // Every shortened answer is invalid, and none may be read past its end.
  for (std::size_t size = 0; size < good.size(); ++size) {
    EXPECT_FALSE(address_from_stun_answer(std::span {good}.first(size), transaction_id)) << size;
  }
  // The type, length, cookie and ID all have to match.
  for (std::size_t index = 0; index < 20; ++index) {
    auto changed = good;
    changed[index] ^= 1;
    EXPECT_FALSE(address_from_stun_answer(changed, transaction_id)) << index;
  }
  // An attribute that claims to be longer than the answer.
  auto too_long = good;
  too_long[23] = 200;
  EXPECT_FALSE(address_from_stun_answer(too_long, transaction_id));

  // No address, IPv6 only, and addresses nobody can reach.
  EXPECT_FALSE(address_from_stun_answer(answer(transaction_id, {}), transaction_id));
  EXPECT_FALSE(address_from_stun_answer(answer(transaction_id, {attribute(0x0020, bytes_t(20, 2))}), transaction_id));
  for (const auto &address : {bytes_t {0, 0, 0, 0}, {127, 0, 0, 1}, {224, 0, 0, 1}, {255, 255, 255, 255}}) {
    EXPECT_FALSE(address_from_stun_answer(answer(transaction_id, {attribute(0x0001, {0, 1, 0, 80, address[0], address[1], address[2], address[3]})}), transaction_id));
  }
}

TEST(WebRtcPublicAddress, UsesTheSettingWithoutAskingAnyone) {
  fake_server_t server {stay_silent};
  const auto address = webrtc_ice::find_public_ipv4("198.51.100.4", server_list({server.url()}));
  ASSERT_TRUE(address.valid());
  ASSERT_EQ(address.wait_for(0s), std::future_status::ready);
  EXPECT_EQ(address.get(), "198.51.100.4");
  EXPECT_EQ(server.requests, 0);
}

TEST(WebRtcPublicAddress, WithoutServersThereIsNothingToWaitFor) {
  EXPECT_FALSE(webrtc_ice::find_public_ipv4("", nlohmann::json::array()).valid());
  EXPECT_FALSE(webrtc_ice::find_public_ipv4("my-pc.example.com", nlohmann::json::array()).valid());
}

TEST(WebRtcPublicAddress, AsksTheServer) {
  fake_server_t server {reply_with_address};
  // Something else than an IPv4 address in the setting doesn't prevent that.
  EXPECT_EQ(webrtc_ice::find_public_ipv4("2001:db8::1", server_list({server.url()})).get(), "203.0.113.7");
  EXPECT_EQ(server.requests, 1);
}

TEST(WebRtcPublicAddress, AsksAgainWhenAPacketGetsLost) {
  fake_server_t server {[](int request_number, auto id) {
    return request_number < 3 ? replies_t {} : reply_with_address(request_number, id);
  }};
  EXPECT_EQ(webrtc_ice::find_public_ipv4("", server_list({server.url()})).get(), "203.0.113.7");
  EXPECT_EQ(server.requests, 3);
}

TEST(WebRtcPublicAddress, SkipsAnswersToOtherRequests) {
  fake_server_t server {[](int, auto id) {
    const auto wrong = attribute(0x0001, {0, 1, 0, 80, 192, 0, 2, 66});
    return replies_t {{1, 2, 3}, answer(transaction_id, {wrong}), answer(id, {xor_mapped_address})};
  }};
  EXPECT_EQ(webrtc_ice::find_public_ipv4("", server_list({server.url()})).get(), "203.0.113.7");
}

TEST(WebRtcPublicAddress, TriesTheNextServer) {
  // Nothing listens on this port once the server is gone.
  const auto closed_port = fake_server_t {stay_silent}.url();
  fake_server_t silent {stay_silent};
  fake_server_t server {reply_with_address};
  // No name can be this long, so looking it up fails without asking the network.
  const auto unknown_name = "stun:" + std::string(300, 'x');
  const auto urls = server_list({unknown_name, closed_port, silent.url(), server.url()});
  EXPECT_EQ(webrtc_ice::find_public_ipv4("", urls).get(), "203.0.113.7");
  EXPECT_EQ(silent.requests, 3);
}

TEST(WebRtcPublicAddress, GivesUpWhenNobodyAnswers) {
  fake_server_t silent {stay_silent};
  const auto started = std::chrono::steady_clock::now();
  const auto address = webrtc_ice::find_public_ipv4("", server_list({silent.url()}));
  // The caller goes on with the session in the meantime.
  EXPECT_LT(std::chrono::steady_clock::now() - started, 1s);
  EXPECT_EQ(address.get(), "");
  EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

TEST(WebRtcPublicCandidate, RepeatsALanCandidate) {
  EXPECT_EQ(
    webrtc_ice::public_candidate("candidate:842163049 1 udp 2122260223 192.168.1.5 53422 typ host generation 0 ufrag abcd network-id 1 network-cost 10", "203.0.113.7"),
    "candidate:842163049p 1 udp 1686052607 203.0.113.7 53422 typ srflx raddr 192.168.1.5 rport 53422 generation 0 ufrag abcd network-id 1 network-cost 10"
  );
  // Without anything after the type, and with the upper case of the RFC's examples.
  EXPECT_EQ(
    webrtc_ice::public_candidate("candidate:1 2 UDP 2130706430 10.0.1.1 8998 typ host", "203.0.113.7"),
    "candidate:1p 2 udp 1694498814 203.0.113.7 8998 typ srflx raddr 10.0.1.1 rport 8998"
  );
}

TEST(WebRtcPublicCandidate, OffersTheFixedPortFirst) {
  const auto lan = "candidate:842163049 1 udp 2122260223 192.168.1.5 53422 typ host generation 0 ufrag abcd network-id 1 network-cost 10";
  EXPECT_EQ(
    webrtc_ice::public_candidate(lan, "203.0.113.7", 47990),
    "candidate:842163049f 1 udp 1702829823 203.0.113.7 47990 typ srflx raddr 192.168.1.5 rport 47990 generation 0 ufrag abcd network-id 1 network-cost 10"
  );
  // It also helps a host that is on the internet itself, but has a firewall.
  EXPECT_EQ(
    webrtc_ice::public_candidate("candidate:1 1 udp 2122260223 203.0.113.7 53422 typ host", "203.0.113.7", 47990),
    "candidate:1f 1 udp 1702829823 203.0.113.7 47990 typ srflx raddr 203.0.113.7 rport 47990"
  );
  EXPECT_FALSE(webrtc_ice::public_candidate("candidate:1 1 udp 2122197247 2001:db8::5 53423 typ host", "203.0.113.7", 47990));
}

TEST(WebRtcPublicCandidate, SkipsCandidatesWithoutPublicCounterpart) {
  const std::vector<std::string> skipped {
    "",
    "candidate:1 1 udp 2122260223 192.168.1.5 53422 typ",
    "candidate:1 1 tcp 1518280447 192.168.1.5 9 typ host tcptype active generation 0",
    "candidate:1 1 udp 2122197247 2001:db8::5 53423 typ host generation 0",
    "candidate:1 1 udp 2122197247 0b1c2d3e.local 53423 typ host generation 0",
    "candidate:1 1 udp 1686052607 203.0.113.9 53422 typ srflx raddr 192.168.1.5 rport 53422",
    "candidate:1 1 udp 2122260223 127.0.0.1 53422 typ host",
    "candidate:1 1 udp -1 192.168.1.5 53422 typ host",
    // The host is on the internet itself.
    "candidate:1 1 udp 2122260223 203.0.113.7 53422 typ host",
  };
  for (const auto &candidate : skipped) {
    EXPECT_FALSE(webrtc_ice::public_candidate(candidate, "203.0.113.7")) << candidate;
  }
  const auto good = "candidate:1 1 udp 2122260223 192.168.1.5 53422 typ host";
  EXPECT_TRUE(webrtc_ice::public_candidate(good, "203.0.113.7"));
  EXPECT_FALSE(webrtc_ice::public_candidate(good, ""));
  EXPECT_FALSE(webrtc_ice::public_candidate(good, "example.com"));
  // Its own result has no public counterpart either.
  EXPECT_FALSE(webrtc_ice::public_candidate(*webrtc_ice::public_candidate(good, "203.0.113.7"), "203.0.113.7"));
}

TEST(WebRtcFixedPort, ReadsWhereLibwebrtcWaits) {
  EXPECT_EQ(
    webrtc_ice::lan_endpoint("candidate:842163049 1 udp 2122260223 192.168.1.5 53422 typ host generation 0"),
    (udp::endpoint {boost::asio::ip::make_address("192.168.1.5"), 53422})
  );
  EXPECT_FALSE(webrtc_ice::lan_endpoint("candidate:1 1 udp 2122197247 2001:db8::5 53423 typ host"));
  EXPECT_FALSE(webrtc_ice::lan_endpoint("candidate:1 1 udp 1686052607 203.0.113.9 53422 typ srflx raddr 192.168.1.5 rport 53422"));
  EXPECT_FALSE(webrtc_ice::lan_endpoint(""));
}

TEST(WebRtcFixedPort, FindsTheAddressTowardsTheInternet) {
  // This machine may have no network at all, but loopback is never the way out.
  const auto address = webrtc_ice::internet_facing_address();
  EXPECT_TRUE(address.is_v4());
  EXPECT_FALSE(address.is_loopback());
}

TEST(WebRtcFixedPort, ReadsTheCredentialsOfAnAnswer) {
  const auto credentials = webrtc_ice::credentials(
    "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\na=group:BUNDLE 0 1\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96\r\na=ice-ufrag:evtj\r\na=ice-pwd:VOkJxbRl1RmTxUk/WvJxBt\r\na=ice-options:trickle\r\n"
    "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=ice-ufrag:evtj\r\na=ice-pwd:VOkJxbRl1RmTxUk/WvJxBt\r\n"
  );
  ASSERT_TRUE(credentials);
  EXPECT_EQ(credentials->ufrag, "evtj");
  EXPECT_EQ(credentials->password, "VOkJxbRl1RmTxUk/WvJxBt");

  EXPECT_FALSE(webrtc_ice::credentials(""));
  EXPECT_FALSE(webrtc_ice::credentials("v=0\r\na=ice-ufrag:evtj\r\n"));
  EXPECT_FALSE(webrtc_ice::credentials("v=0\r\na=ice-ufrag:\r\na=ice-pwd:VOkJxbRl1RmTxUk/WvJxBt\r\n"));
}

TEST(WebRtcFixedPort, RecognisesABrowserByItsSignature) {
  // The example from RFC 5769, section 2.1, with one attribute per line.
  // clang-format off
  const bytes_t request {
    0x00, 0x01, 0x00, 0x58, 0x21, 0x12, 0xA4, 0x42, 0xB7, 0xE7, 0xA7, 0x01, 0xBC, 0x34, 0xD6, 0x86, 0xFA, 0x87, 0xDF, 0xAE,
    0x80, 0x22, 0x00, 0x10, 0x53, 0x54, 0x55, 0x4E, 0x20, 0x74, 0x65, 0x73, 0x74, 0x20, 0x63, 0x6C, 0x69, 0x65, 0x6E, 0x74,
    0x00, 0x24, 0x00, 0x04, 0x6E, 0x00, 0x01, 0xFF,
    0x80, 0x29, 0x00, 0x08, 0x93, 0x2F, 0xF9, 0xB1, 0x51, 0x26, 0x3B, 0x36,
    0x00, 0x06, 0x00, 0x09, 0x65, 0x76, 0x74, 0x6A, 0x3A, 0x68, 0x36, 0x76, 0x59, 0x20, 0x20, 0x20,
    0x00, 0x08, 0x00, 0x14, 0x9A, 0xEA, 0xA7, 0x0C, 0xBF, 0xD8, 0xCB, 0x56, 0x78, 0x1E, 0xF2, 0xB5, 0xB2, 0xD3, 0xF2, 0x49, 0xC1, 0xB5, 0x71, 0xA2,
    0x80, 0x28, 0x00, 0x04, 0xE5, 0x7A, 0x3B, 0xCF
  };
  // clang-format on
  const webrtc_ice::credentials_t credentials {"evtj", "VOkJxbRl1RmTxUk/WvJxBt"};
  EXPECT_TRUE(webrtc_ice::is_connection_check(request, credentials));

  EXPECT_FALSE(webrtc_ice::is_connection_check(request, {"evtj", "VOkJxbRl1RmTxUk/WvJxBu"}));
  EXPECT_FALSE(webrtc_ice::is_connection_check(request, {"evt", credentials.password}));
  EXPECT_FALSE(webrtc_ice::is_connection_check(request, {"evtj:h6vY", credentials.password}));

  // Every byte up to the end of the signature counts. Only a checksum follows it.
  constexpr std::size_t checksum_size = 8;
  for (std::size_t i = 0; i < request.size() - checksum_size; ++i) {
    auto changed = request;
    changed[i] ^= 1;
    EXPECT_FALSE(webrtc_ice::is_connection_check(changed, credentials)) << i;
  }
  for (std::size_t size = 0; size < request.size(); ++size) {
    EXPECT_FALSE(webrtc_ice::is_connection_check(std::span {request}.first(size), credentials)) << size;
  }
}
