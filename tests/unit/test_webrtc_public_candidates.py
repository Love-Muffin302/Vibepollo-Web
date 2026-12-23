#!/usr/bin/env python3
"""Compile the production code that hands the host's connection candidates to a browser.

The public address arrives while the browser already asks for candidates, so this
checks the order, the numbering and that nothing is sent twice. Converting a
single candidate and the fixed port are stubbed here; tests/unit/test_webrtc_ice.cpp
and tests/unit/test_webrtc_udp_port.cpp cover those.
"""
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[2]
compiler = sys.argv[2] if len(sys.argv) > 2 else "c++"
source = (root / "src/webrtc_stream.cpp").read_text()
header = (root / "src/webrtc_stream.h").read_text()


def between(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


candidate_info = between(header, "  struct IceCandidateInfo {", "\n  };") + "\n  };\n"
session_fields = between(source, "      struct LocalCandidate {", "      std::shared_ptr<platf::img_t> last_video_frame;")
append = between(source, "    void append_local_candidate(", "  }  // namespace\n")
add = between(source, "  bool add_local_candidate(std::string_view id, std::string mid, int mline_index, std::string candidate) {",
              "  bool get_local_answer(")
get = between(source, "  std::vector<IceCandidateInfo> get_local_candidates(std::string_view id, std::size_t since) {",
              "  std::string get_server_cert_fingerprint(")

program = r"""
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

int warnings = 0;
struct log_t {
  template<class T> log_t &operator<<(const T &) { return *this; }
};
#define BOOST_LOG(level) (++warnings, log_t {})

namespace webrtc_ice {
  std::optional<std::string> public_candidate(std::string_view candidate, std::string_view address, std::optional<int> port = std::nullopt) {
    if (!candidate.starts_with("lan ")) return std::nullopt;
    return "public " + std::string {candidate.substr(4)} + " at " + std::string {address} + (port ? ':' + std::to_string(*port) : "");
  }

  struct endpoint_t {
    std::string name;
    std::string address() const { return name; }
  };
  std::optional<endpoint_t> lan_endpoint(std::string_view candidate) {
    if (!candidate.starts_with("lan ")) return std::nullopt;
    return endpoint_t {std::string {candidate.substr(4)}};
  }
  std::string internet_facing_address() { return "main"; }

  std::optional<std::string> credentials(std::string_view answer) {
    if (answer.empty()) return std::nullopt;
    return "password of " + std::string {answer};
  }
  bool is_connection_check(std::span<const std::uint8_t> packet, std::string_view credentials) {
    return std::string_view {reinterpret_cast<const char *>(packet.data()), packet.size()} == credentials;
  }
}

struct browser_t {
  struct address_t {
    std::string to_string() const { return "198.51.100.9"; }
  };
  address_t address() const { return {}; }
  int port() const { return 50000; }
};

struct port_t {
  struct stream_t {
    std::function<bool(std::span<const std::uint8_t>)> recognises;
    webrtc_ice::endpoint_t address;
    std::function<void(const browser_t &)> on_client;
  };
  std::optional<stream_t> admitted;
  int number() const { return 47990; }
  std::shared_ptr<void> admit(stream_t stream) {
    admitted = std::move(stream);
    return {this, [this](void *) { admitted.reset(); }};
  }
  bool recognises(std::string_view packet) const {
    return admitted->recognises({reinterpret_cast<const std::uint8_t *>(packet.data()), packet.size()});
  }
};
std::shared_ptr<port_t> udp_port;
int attempts = 0;
std::shared_ptr<port_t> open_udp_port(int number) {
  attempts += number == 47990 ? 1 : 100;
  return udp_port;
}
""" + candidate_info + r"""
struct Session {
  std::string local_answer_sdp;
""" + session_fields + r"""
};
std::mutex session_mutex;
std::map<std::string, Session> sessions;
""" + append + add + get + r"""
#define CHECK(condition) \
  do { \
    if (!(condition)) { \
      std::cerr << "line " << __LINE__ << ": " #condition "\n"; \
      return 1; \
    } \
  } while (0)

using lines_t = std::vector<std::string>;

lines_t lines(const std::vector<IceCandidateInfo> &candidates) {
  lines_t result;
  for (const auto &candidate : candidates) {
    result.push_back(std::to_string(candidate.index) + ' ' + candidate.mid + '/' + std::to_string(candidate.mline_index) + ' ' + candidate.candidate);
  }
  return result;
}

int main() {
  // Nobody to ask for the public address.
  sessions["plain"];
  CHECK(add_local_candidate("plain", "0", 0, "lan a"));
  CHECK(lines(get_local_candidates("plain", 0)) == lines_t {"1 0/0 lan a"});
  CHECK(get_local_candidates("plain", 1).empty());

  // The address arrives after the browser already got the first candidates.
  std::promise<std::string> lookup;
  sessions["late"].public_ipv4 = lookup.get_future().share();
  add_local_candidate("late", "0", 0, "lan a");
  add_local_candidate("late", "1", 1, "other b");
  CHECK((lines(get_local_candidates("late", 0)) == lines_t {"1 0/0 lan a", "2 1/1 other b"}));
  CHECK(get_local_candidates("late", 2).empty());
  add_local_candidate("late", "1", 1, "lan c");
  lookup.set_value("203.0.113.7");
  CHECK((lines(get_local_candidates("late", 2)) == lines_t {"3 1/1 lan c", "4 0/0 public a at 203.0.113.7", "5 1/1 public c at 203.0.113.7"}));
  CHECK(get_local_candidates("late", 5).empty());

  // A candidate that is found later still gets its public counterpart, once.
  add_local_candidate("late", "0", 0, "lan d");
  CHECK((lines(get_local_candidates("late", 5)) == lines_t {"6 0/0 lan d", "7 0/0 public d at 203.0.113.7"}));
  CHECK(get_local_candidates("late", 7).empty());

  // A browser that starts over gets everything in the same order.
  CHECK((lines(get_local_candidates("late", 0)) == lines_t {
    "1 0/0 lan a", "2 1/1 other b", "3 1/1 lan c", "4 0/0 public a at 203.0.113.7", "5 1/1 public c at 203.0.113.7",
    "6 0/0 lan d", "7 0/0 public d at 203.0.113.7"
  }));
  CHECK(warnings == 0);

  // No server answered: the LAN still works, and the log says so once.
  std::promise<std::string> failed;
  sessions["failed"].public_ipv4 = failed.get_future().share();
  add_local_candidate("failed", "0", 0, "lan a");
  CHECK(get_local_candidates("failed", 0).size() == 1 && warnings == 0);
  failed.set_value("");
  add_local_candidate("failed", "0", 0, "lan b");
  CHECK((lines(get_local_candidates("failed", 0)) == lines_t {"1 0/0 lan a", "2 0/0 lan b"}));
  CHECK(get_local_candidates("failed", 2).empty() && warnings == 1);

  // The fixed port waits for the answer, which has the password, and for a LAN candidate.
  std::promise<std::string> address;
  address.set_value("203.0.113.7");
  auto &fixed = sessions["fixed"];
  fixed.public_ipv4 = address.get_future().share();
  fixed.udp_port = 47990;
  add_local_candidate("fixed", "0", 0, "lan vpn");
  CHECK((lines(get_local_candidates("fixed", 0)) == lines_t {"1 0/0 lan vpn", "2 0/0 public vpn at 203.0.113.7"}));
  fixed.local_answer_sdp = "fixed";
  fixed.local_candidates.clear();
  fixed.public_candidates_checked = 0;
  add_local_candidate("fixed", "0", 0, "other b");
  CHECK(get_local_candidates("fixed", 3).empty() && attempts == 0);
  // It belongs to the network that leads to the internet, and is offered once.
  udp_port = std::make_shared<port_t>();
  add_local_candidate("fixed", "0", 0, "lan vpn");
  add_local_candidate("fixed", "1", 1, "lan main");
  CHECK((lines(get_local_candidates("fixed", 5)) == lines_t {
    "6 0/0 public vpn at 203.0.113.7", "7 1/1 public main at 203.0.113.7", "8 1/1 public main at 203.0.113.7:47990"
  }));
  add_local_candidate("fixed", "0", 0, "lan late");
  CHECK((lines(get_local_candidates("fixed", 8)) == lines_t {"9 0/0 lan late", "10 0/0 public late at 203.0.113.7"}));
  CHECK(udp_port->admitted && udp_port->admitted->address.name == "main");
  CHECK(udp_port->recognises("password of fixed") && !udp_port->recognises("password of late"));
  CHECK(attempts == 1 && warnings == 1);
  // The way in closes with the session.
  sessions.erase("fixed");
  CHECK(!udp_port->admitted);

  // Something else uses the port: the random ones still work, and it isn't tried again and again.
  udp_port.reset();
  auto &taken = sessions["taken"];
  taken.public_ipv4 = sessions["late"].public_ipv4;
  taken.udp_port = 47990;
  taken.local_answer_sdp = "taken";
  add_local_candidate("taken", "0", 0, "lan main");
  CHECK((lines(get_local_candidates("taken", 0)) == lines_t {"1 0/0 lan main", "2 0/0 public main at 203.0.113.7"}));
  CHECK(get_local_candidates("taken", 2).empty() && attempts == 2);

  CHECK(!add_local_candidate("unknown", "0", 0, "lan a") && get_local_candidates("unknown", 0).empty());
  std::cout << "PASS: public candidates follow the lookup, keep their order and are sent once\n";
}
"""

with tempfile.TemporaryDirectory(prefix="webrtc-public-candidates-") as temp:
    directory = pathlib.Path(temp)
    cpp, binary = directory / "test.cpp", directory / "test.exe"
    cpp.write_text(program)
    subprocess.run([compiler, "-std=c++23", "-Wall", "-Wextra", "-Werror", "-pthread", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=20)
