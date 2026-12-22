/**
 * @file src/webrtc_ice.cpp
 * @brief Helps browsers outside the home network reach the host.
 */
// class header include
#include "webrtc_ice.h"

// standard includes
#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <random>
#include <system_error>
#include <thread>
#include <utility>

// lib includes
#include <boost/asio.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

namespace asio = boost::asio;
using asio::ip::udp;
using namespace std::literals;

namespace webrtc_ice {
  namespace {
    // Only ASCII matters in addresses, and the locale must not.
    bool is_digit(char c) {
      return c >= '0' && c <= '9';
    }

    bool is_letter(char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    std::string lowercase(std::string_view text) {
      std::string result {text};
      std::ranges::transform(result, result.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
      });
      return result;
    }

    template<class T>
    std::optional<T> parse_number(std::string_view text) {
      T value {};
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      if (error != std::errc {} || end != text.data() + text.size()) {
        return std::nullopt;
      }
      return value;
    }

    std::vector<std::string_view> split(std::string_view text, std::string_view separators) {
      std::vector<std::string_view> parts;
      while (true) {
        const auto begin = text.find_first_not_of(separators);
        if (begin == std::string_view::npos) {
          return parts;
        }
        const auto end = std::min(text.find_first_of(separators, begin), text.size());
        parts.push_back(text.substr(begin, end - begin));
        text.remove_prefix(end);
      }
    }

    struct server_url_t {
      std::string scheme;  // stun, stuns, turn or turns
      std::string host;  // with brackets around an IPv6 address
      std::string port;  // empty for the default
      std::string transport;  // udp, tcp or empty

      bool is_turn() const {
        return scheme.starts_with("turn");
      }

      bool is_encrypted() const {
        return scheme.ends_with('s');
      }

      std::string text() const {
        return scheme + ':' + host + (port.empty() ? ""s : ':' + port) + (transport.empty() ? ""s : "?transport=" + transport);
      }
    };

    bool is_host(std::string_view host) {
      if (host.starts_with('[')) {
        boost::system::error_code error;
        const bool closed = host.size() > 2 && host.ends_with(']');
        const auto address = closed ? host.substr(1, host.size() - 2) : ""sv;
        asio::ip::make_address_v6(std::string {address}, error);
        // Browsers don't take a network interface behind the address.
        return !error && !address.contains('%');
      }
      return !host.empty() && std::ranges::all_of(host, [](char c) {
        return is_letter(c) || is_digit(c) || c == '.' || c == '-' || c == '_';
      });
    }

    /**
     * Read one server the way browsers do (RFC 7064 and RFC 7065), but also
     * accept what people tend to write: no scheme at all, or slashes after it.
     */
    std::optional<server_url_t> parse_server(std::string_view text, std::string_view default_scheme) {
      server_url_t url {.scheme = std::string {default_scheme}, .host = {}, .port = {}, .transport = {}};
      for (const auto scheme : {"stun"sv, "stuns"sv, "turn"sv, "turns"sv}) {
        if (text.size() > scheme.size() && text[scheme.size()] == ':' && lowercase(text.substr(0, scheme.size())) == scheme) {
          url.scheme = scheme;
          text.remove_prefix(scheme.size() + 1);
          if (text.starts_with("//")) {
            text.remove_prefix(2);
          }
          break;
        }
      }
      if (url.scheme.empty()) {
        return std::nullopt;
      }

      if (const auto query = text.find('?'); query != std::string_view::npos) {
        const auto option = lowercase(text.substr(query + 1));
        if (!url.is_turn() || (option != "transport=udp" && option != "transport=tcp")) {
          return std::nullopt;
        }
        url.transport = option.substr("transport="sv.size());
        text = text.substr(0, query);
      }

      const auto host_end = text.starts_with('[') ? text.find(']') : 0;
      if (host_end == std::string_view::npos) {
        return std::nullopt;
      }
      if (const auto colon = text.find(':', host_end); colon != std::string_view::npos) {
        const auto port = parse_number<std::uint16_t>(text.substr(colon + 1));
        if (!port || *port == 0) {
          return std::nullopt;
        }
        url.port = std::to_string(*port);
        text = text.substr(0, colon);
      }
      if (!is_host(text)) {
        return std::nullopt;
      }
      url.host = lowercase(text);
      return url;
    }

    /// Whether an address can belong to a machine that others can reach.
    bool is_reachable(const asio::ip::address_v4 &address) {
      return !address.is_unspecified() && !address.is_loopback() && !address.is_multicast() && address != asio::ip::address_v4::broadcast();
    }

    std::optional<asio::ip::address_v4> parse_ipv4(std::string_view text) {
      boost::system::error_code error;
      const auto address = asio::ip::make_address_v4(std::string {text}, error);
      return !error && is_reachable(address) ? std::optional {address} : std::nullopt;
    }

    std::uint32_t read_big_endian(std::span<const std::uint8_t> bytes) {
      std::uint32_t value = 0;
      for (const auto byte : bytes) {
        value = value << 8 | byte;
      }
      return value;
    }

    constexpr std::size_t stun_header_size = 20;
    constexpr std::array<std::uint8_t, 4> stun_magic_cookie {0x21, 0x12, 0xA4, 0x42};

    struct stun_attribute_t {
      std::uint32_t type;
      std::span<const std::uint8_t> value;
    };

    /// Take a STUN message of one type apart. Returns nothing for any other packet.
    std::optional<std::vector<stun_attribute_t>> stun_attributes(std::span<const std::uint8_t> packet, std::uint32_t message_type) {
      const bool complete = packet.size() >= stun_header_size && read_big_endian(packet.subspan(2, 2)) == packet.size() - stun_header_size;
      if (!complete || read_big_endian(packet.first(2)) != message_type || !std::ranges::equal(packet.subspan(4, 4), stun_magic_cookie)) {
        return std::nullopt;
      }

      std::vector<stun_attribute_t> attributes;
      auto rest = packet.subspan(stun_header_size);
      while (rest.size() >= 4) {
        const auto type = read_big_endian(rest.first(2));
        const std::size_t size = read_big_endian(rest.subspan(2, 2));
        rest = rest.subspan(4);
        if (size > rest.size()) {
          return std::nullopt;
        }
        attributes.push_back({type, rest.first(size)});
        // Attributes are padded to four bytes.
        rest = rest.subspan(std::min((size + 3) & ~std::size_t {3}, rest.size()));
      }
      return attributes;
    }

    transaction_id_t random_transaction_id() {
      std::random_device random;
      std::uniform_int_distribution<int> byte {0, 255};
      transaction_id_t id;
      std::ranges::generate(id, [&] {
        return static_cast<std::uint8_t>(byte(random));
      });
      return id;
    }

    std::string ask_stun_server(const stun_server_t &server) {
      constexpr int attempts = 3;
      constexpr auto wait_per_attempt = 500ms;

      asio::io_context io;
      boost::system::error_code error;
      const auto endpoints = udp::resolver {io}.resolve(udp::v4(), server.host, server.port, error);
      if (error || endpoints.empty()) {
        return {};
      }

      udp::socket socket {io};
      socket.open(udp::v4(), error);
      if (!error) {
        // A connected socket only takes packets from this server.
        socket.connect(endpoints.begin()->endpoint(), error);
      }
      if (error) {
        return {};
      }

      const auto id = random_transaction_id();
      const auto request = stun_request(id);
      std::array<std::uint8_t, 1500> answer;
      for (int attempt = 0; attempt < attempts; ++attempt) {
        socket.send(asio::buffer(request), 0, error);
        const auto next_attempt = std::chrono::steady_clock::now() + wait_per_attempt;
        while (true) {
          std::optional<std::size_t> received;
          socket.async_receive(asio::buffer(answer), [&](const boost::system::error_code &receive_error, std::size_t size) {
            received = receive_error ? 0 : size;
          });
          io.restart();
          io.run_until(next_attempt);
          if (!received) {
            // The pending receive refers to variables of this function.
            socket.cancel(error);
            io.restart();
            io.run();
            break;
          }
          if (*received == 0) {
            // The packet was refused. The next attempt may still get through.
            std::this_thread::sleep_until(next_attempt);
            break;
          }
          if (auto address = address_from_stun_answer({answer.data(), *received}, id)) {
            return *address;
          }
        }
      }
      return {};
    }

    std::shared_future<std::string> known_address(std::string address) {
      std::promise<std::string> promise;
      promise.set_value(std::move(address));
      return promise.get_future().share();
    }

    struct lan_candidate_t {
      std::vector<std::string_view> fields;
      std::uint32_t priority;
      udp::endpoint endpoint;
    };

    /// Read a candidate that another network may reach under the public address.
    std::optional<lan_candidate_t> parse_lan_candidate(std::string_view candidate) {
      // candidate:<foundation> <component> udp <priority> <address> <port> typ host [<name> <value>]...
      auto fields = split(candidate, " ");
      if (fields.size() < 8 || lowercase(fields[2]) != "udp" || fields[6] != "typ" || fields[7] != "host") {
        return std::nullopt;
      }
      const auto priority = parse_number<std::uint32_t>(fields[3]);
      const auto address = parse_ipv4(fields[4]);
      const auto port = parse_number<std::uint16_t>(fields[5]);
      if (!priority || !address || !port) {
        return std::nullopt;
      }
      return lan_candidate_t {std::move(fields), *priority, {*address, *port}};
    }
  }  // namespace

  browser_servers_t browser_servers(const settings_t &settings, std::string_view replacement) {
    browser_servers_t result;
    if (!replacement.empty()) {
      auto list = nlohmann::json::parse(replacement, nullptr, false);
      if (list.is_array()) {
        result.list = std::move(list);
        return result;
      }
      // Without the parser's message, which can quote a password.
      result.problems.emplace_back("SUNSHINE_WEBRTC_ICE_SERVERS is not a JSON list, so the settings are used instead");
    }

    auto stun_urls = nlohmann::json::array();
    auto turn_urls = nlohmann::json::array();

    const auto read = [&](std::string_view option, std::string_view text, std::string_view default_scheme) {
      const auto entries = split(text, ", \t");
      for (std::size_t index = 0; index < entries.size(); ++index) {
        if (const auto url = parse_server(entries[index], default_scheme)) {
          (url->is_turn() ? turn_urls : stun_urls).push_back(url->text());
        } else {
          // Not the entry itself, which may contain a password in the old user:password@host form.
          result.problems.push_back(std::format("entry {} of {} is not a server address such as {}.example.com:3478", index + 1, option, default_scheme));
        }
      }
    };
    read("webrtc_stun_servers", settings.stun_servers, "stun");
    read("webrtc_turn_servers", settings.turn_servers, "turn");

    if (!stun_urls.empty()) {
      result.list.push_back({{"urls", std::move(stun_urls)}});
    }
    if (!turn_urls.empty()) {
      if (settings.turn_username.empty() || settings.turn_password.empty()) {
        result.problems.emplace_back("TURN servers need both webrtc_turn_username and webrtc_turn_password");
      } else {
        result.list.push_back({{"urls", std::move(turn_urls)}, {"username", settings.turn_username}, {"credential", settings.turn_password}});
      }
    }
    return result;
  }

  std::vector<stun_server_t> stun_servers(const nlohmann::json &browser_list) {
    std::vector<stun_server_t> servers;
    const auto add = [&](const nlohmann::json &text) {
      const auto url = text.is_string() ? parse_server(text.get_ref<const std::string &>(), "") : std::nullopt;
      // The question goes out over IPv4, because that is the address it's about.
      if (!url || url->host.starts_with('[')) {
        return;
      }
      // An encrypted port doesn't answer plain questions, but the same server may on the usual one.
      stun_server_t server {url->host, url->is_encrypted() || url->port.empty() ? "3478" : url->port};
      if (std::ranges::find(servers, server) == servers.end()) {
        servers.push_back(std::move(server));
      }
    };

    for (const auto &entry : browser_list) {
      const auto urls = entry.is_object() ? entry.find("urls") : entry.end();
      if (urls == entry.end()) {
        continue;
      }
      // Browsers take a list or a single URL.
      if (urls->is_array()) {
        std::ranges::for_each(*urls, add);
      } else {
        add(*urls);
      }
    }
    return servers;
  }

  std::array<std::uint8_t, 20> stun_request(const transaction_id_t &id) {
    // A Binding request without attributes.
    std::array<std::uint8_t, 20> request {0x00, 0x01, 0x00, 0x00};
    std::ranges::copy(stun_magic_cookie, request.begin() + 4);
    std::ranges::copy(id, request.begin() + 8);
    return request;
  }

  std::optional<std::string> address_from_stun_answer(std::span<const std::uint8_t> answer, const transaction_id_t &id) {
    constexpr std::uint32_t binding_success = 0x0101;
    constexpr std::uint32_t mapped_address = 0x0001;
    constexpr std::uint32_t xor_mapped_address = 0x0020;
    constexpr std::uint8_t ipv4_family = 0x01;

    const auto attributes = stun_attributes(answer, binding_success);
    if (!attributes || !std::ranges::equal(answer.subspan(8, 12), id)) {
      return std::nullopt;
    }

    std::optional<std::string> plain_address;
    for (const auto &[type, value] : *attributes) {
      if ((type == xor_mapped_address || type == mapped_address) && value.size() >= 8 && value[1] == ipv4_family) {
        auto bits = read_big_endian(value.subspan(4, 4));
        if (type == xor_mapped_address) {
          bits ^= read_big_endian(stun_magic_cookie);
        }
        if (const asio::ip::address_v4 address {bits}; is_reachable(address)) {
          if (type == xor_mapped_address) {
            return address.to_string();
          }
          // Some routers rewrite addresses they find in packets, so this form is only a fallback.
          plain_address = address.to_string();
        }
      }
    }
    return plain_address;
  }

  std::shared_future<std::string> find_public_ipv4(const std::string &external_ip, const nlohmann::json &browser_list) {
    if (const auto address = parse_ipv4(external_ip)) {
      return known_address(address->to_string());
    }
    auto servers = stun_servers(browser_list);
    if (servers.empty()) {
      return {};
    }
    // More than a few dead servers aren't worth waiting for.
    servers.resize(std::min<std::size_t>(servers.size(), 4));

    std::promise<std::string> promise;
    auto result = promise.get_future().share();
    try {
      // Detached because a name lookup can't be cancelled and may take long
      // without internet. The thread only touches what it owns.
      std::thread([promise = std::move(promise), servers = std::move(servers)]() mutable {
        std::string address;
        try {
          for (const auto &server : servers) {
            address = ask_stun_server(server);
            if (!address.empty()) {
              break;
            }
          }
        } catch (const std::exception &) {
          // Without the public address, browsers on the LAN still connect.
          address.clear();
        }
        promise.set_value(std::move(address));
      }).detach();
    } catch (const std::system_error &) {
      return known_address({});
    }
    return result;
  }

  std::optional<std::string> public_candidate(std::string_view candidate, std::string_view public_ipv4, std::optional<std::uint16_t> fixed_port) {
    const auto lan = parse_lan_candidate(candidate);
    const auto public_address = parse_ipv4(public_ipv4);
    // Without a router in between, only the fixed port adds anything to what the browser knows.
    if (!lan || !public_address || (!fixed_port && *public_address == lan->endpoint.address())) {
      return std::nullopt;
    }

    // Rank it below every LAN address, which is the better path when both work
    // (RFC 8445, section 5.1.2): the highest byte stands for the candidate type.
    // The fixed port comes first: it is the one that a router forwards for sure.
    const std::uint32_t public_address_preference = fixed_port ? 101 : 100;
    const auto public_priority = public_address_preference << 24 | (lan->priority & 0xFFFFFF);

    // The added letter keeps the foundation different from the LAN candidate's.
    const auto &fields = lan->fields;
    const auto port = fixed_port.value_or(lan->endpoint.port());
    auto line = std::format("{}{} {} udp {} {} {} typ srflx raddr {} rport {}", fields[0], fixed_port ? 'f' : 'p', fields[1], public_priority, public_address->to_string(), port, fields[4], port);
    for (const auto field : std::span {fields}.subspan(8)) {
      line.append(" ").append(field);
    }
    return line;
  }

  std::optional<udp::endpoint> lan_endpoint(std::string_view candidate) {
    const auto lan = parse_lan_candidate(candidate);
    return lan ? std::optional {lan->endpoint} : std::nullopt;
  }

  asio::ip::address internet_facing_address() {
    asio::io_context io;
    udp::socket probe {io};
    boost::system::error_code error;
    // This picks a route like any packet to the internet would, but sends nothing.
    probe.connect({asio::ip::make_address_v4("192.0.2.1"), 9}, error);
    const auto local = probe.local_endpoint(error);
    return error ? asio::ip::address {} : local.address();
  }

  std::optional<credentials_t> credentials(std::string_view answer_sdp) {
    constexpr auto ufrag = "a=ice-ufrag:"sv;
    constexpr auto password = "a=ice-pwd:"sv;

    // Every part of the answer repeats them, because video, audio and input share a connection.
    credentials_t result;
    for (const auto line : split(answer_sdp, "\r\n")) {
      if (result.ufrag.empty() && line.starts_with(ufrag)) {
        result.ufrag = line.substr(ufrag.size());
      } else if (result.password.empty() && line.starts_with(password)) {
        result.password = line.substr(password.size());
      }
    }
    return result.ufrag.empty() || result.password.empty() ? std::nullopt : std::optional {std::move(result)};
  }

  bool is_connection_check(std::span<const std::uint8_t> packet, const credentials_t &credentials) {
    constexpr std::uint32_t binding_request = 0x0001;
    constexpr std::uint32_t username = 0x0006;
    constexpr std::uint32_t message_integrity = 0x0008;
    constexpr std::size_t signature_size = 20;

    const auto attributes = stun_attributes(packet, binding_request);
    if (!attributes) {
      return false;
    }

    // The username is "<our ufrag>:<the browser's>".
    const auto name = std::ranges::find(*attributes, username, &stun_attribute_t::type);
    const auto prefix = credentials.ufrag + ':';
    if (name == attributes->end() || name->value.size() < prefix.size() || !std::ranges::equal(name->value.first(prefix.size()), prefix, {}, {}, [](char c) {
          return static_cast<std::uint8_t>(c);
        })) {
      return false;
    }
    // Nothing behind the signature is protected by it.
    const auto signature = std::ranges::find(name, attributes->end(), message_integrity, &stun_attribute_t::type);
    if (signature == attributes->end() || signature->value.size() != signature_size) {
      return false;
    }

    // It covers all that comes before it, but with a length that includes it (RFC 5389, section 15.4).
    const auto covered_size = static_cast<std::size_t>(signature->value.data() - packet.data()) - 4;
    const auto length = covered_size + 4 + signature_size - stun_header_size;
    std::vector<std::uint8_t> covered {packet.begin(), packet.begin() + static_cast<std::ptrdiff_t>(covered_size)};
    covered[2] = static_cast<std::uint8_t>(length >> 8);
    covered[3] = static_cast<std::uint8_t>(length);

    std::array<std::uint8_t, EVP_MAX_MD_SIZE> expected;
    unsigned int expected_size = 0;
    return HMAC(EVP_sha1(), credentials.password.data(), static_cast<int>(credentials.password.size()), covered.data(), covered.size(), expected.data(), &expected_size) &&
           expected_size == signature_size &&
           CRYPTO_memcmp(expected.data(), signature->value.data(), signature_size) == 0;
  }
}  // namespace webrtc_ice
