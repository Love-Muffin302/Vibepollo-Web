/**
 * @file src/webrtc_ice.h
 * @brief Helps browsers outside the home network reach the host.
 */
#pragma once

// standard includes
#include <array>
#include <cstdint>
#include <future>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include <boost/asio/ip/udp.hpp>
#include <nlohmann/json.hpp>

namespace webrtc_ice {
  /**
   * @brief STUN and TURN servers as written in the settings.
   */
  struct settings_t {
    std::string stun_servers;  ///< Separated by commas, such as "stun.example.com:3478"
    std::string turn_servers;  ///< Separated by commas, such as "turn.example.com:3478?transport=tcp"
    std::string turn_username;
    std::string turn_password;
  };

  struct browser_servers_t {
    nlohmann::json list = nlohmann::json::array();  ///< `iceServers` for the browser's RTCPeerConnection
    std::vector<std::string> problems;  ///< What was left out and why. Safe to log.
  };

  /**
   * @brief Convert the settings into the list a browser takes.
   * @details A browser refuses to connect at all when a single entry is wrong,
   *          so entries it would refuse are left out.
   * @param settings The servers from the settings.
   * @param replacement What SUNSHINE_WEBRTC_ICE_SERVERS contains, or nothing. A
   *                    list in there is used as it is, instead of the settings.
   */
  browser_servers_t browser_servers(const settings_t &settings, std::string_view replacement = {});

  struct stun_server_t {
    std::string host;
    std::string port;
    friend bool operator==(const stun_server_t &, const stun_server_t &) = default;
  };

  /**
   * @brief List the servers in an `iceServers` list that can tell the host its public address.
   */
  std::vector<stun_server_t> stun_servers(const nlohmann::json &browser_list);

  using transaction_id_t = std::array<std::uint8_t, 12>;

  /**
   * @brief Build the STUN request that asks a server where our packets come from.
   */
  std::array<std::uint8_t, 20> stun_request(const transaction_id_t &id);

  /**
   * @brief Read the address out of a server's answer.
   * @return The IPv4 address, or nothing if this isn't a valid answer to the request with this ID.
   */
  std::optional<std::string> address_from_stun_answer(std::span<const std::uint8_t> answer, const transaction_id_t &id);

  /**
   * @brief Find the IPv4 address under which the internet sees this host.
   * @param external_ip The address from the settings, or anything else to ask the servers.
   * @param browser_list The `iceServers` list. Its servers are asked in order, on a separate thread.
   * @return The address, or an empty string if no server answered. Never holds an
   *         exception. Not valid if there is no address and no server to ask.
   */
  std::shared_future<std::string> find_public_ipv4(const std::string &external_ip, const nlohmann::json &browser_list);

  /**
   * @brief Repeat one of the host's connection candidates with its public address.
   * @details The host only knows its LAN addresses, which a browser elsewhere
   *          can't reach. Most home routers keep the port when they forward a
   *          connection, so the public address with the same port works there. A
   *          TURN server also needs it: it only relays packets that come from an
   *          address the browser was told about.
   * @param fixed_port The port of a udp_port_t to offer in place of the candidate's own.
   * @return The candidate line, or nothing if this one has no public counterpart.
   */
  std::optional<std::string> public_candidate(std::string_view candidate, std::string_view public_ipv4, std::optional<std::uint16_t> fixed_port = std::nullopt);

  /**
   * @brief Read where libwebrtc waits for packets out of one of the host's candidates.
   * @return Nothing if this candidate has no public counterpart.
   */
  std::optional<boost::asio::ip::udp::endpoint> lan_endpoint(std::string_view candidate);

  /**
   * @brief Find the address this host uses towards the internet, as it can have several.
   * @return An unspecified address if there is no way to the internet.
   */
  boost::asio::ip::address internet_facing_address();

  /**
   * @brief How the host and a browser recognise each other (RFC 8445, section 5.3).
   */
  struct credentials_t {
    std::string ufrag;  ///< The name of the stream
    std::string password;
  };

  /**
   * @brief Read the host's credentials out of its answer to a browser.
   */
  std::optional<credentials_t> credentials(std::string_view answer_sdp);

  /**
   * @brief Check whether a packet is a connection check for the stream with these credentials.
   * @details A browser opens every connection with one. It is signed with the
   *          password, so nobody else can make one.
   */
  bool is_connection_check(std::span<const std::uint8_t> packet, const credentials_t &credentials);
}  // namespace webrtc_ice
