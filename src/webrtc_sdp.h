/**
 * @file src/webrtc_sdp.h
 * @brief Changes to a browser's offer before libwebrtc reads it.
 */
#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace webrtc_sdp {
  /**
   * @brief The highest bitrate in kbit/s that a stream starts with.
   * @note With more, a stream isn't at its full bitrate any sooner. With this, a connection of only 1000 kbit/s starts
   *       about a second late.
   */
  constexpr int max_start_kbps = 5000;

  /**
   * @brief Name the chosen bitrate in a browser's offer: as the limit for the video, and as the value to start with.
   * @param offer The browser's offer.
   * @param kbps The bitrate chosen for the stream.
   * @return The offer with these values, or with the browser's own ones if it names any.
   * @note Browsers usually name none. libwebrtc then stops at its default, 2500 kbit/s from about 1080p on.
   *       `local_video_bandwidth_kbps` in its wrapper doesn't help: it only reaches video with the mid "video".
   * @note Without a start value libwebrtc begins at 300 kbit/s and tests the connection with a few packets. The bursts of
   *       a mobile connection can spoil that test, and then the bitrate only rises by some 7 % a second: a phone needed
   *       40 s to reach 2800 kbit/s where 12900 were possible.
   */
  inline std::string with_video_bitrate(std::string_view offer, int kbps) {
    std::string result;
    bool video = false;
    bool missing = false;
    while (!offer.empty()) {
      const auto line = offer.substr(0, std::min(offer.find('\n'), offer.size() - 1) + 1);
      offer.remove_prefix(line.size());
      if (line.starts_with("b=AS:") || line.starts_with("b=TIAS:")) {
        missing = false;
      } else if (missing && !line.starts_with("i=") && !line.starts_with("c=") && !line.starts_with("b=")) {
        // A limit has to stand behind these lines and before all others.
        result += "b=AS:" + std::to_string(kbps) + "\r\n";
        missing = false;
      }
      if (line.starts_with("m=")) {
        video = kbps > 0 && line.starts_with("m=video ");
        missing = video;
      }
      result += line;
      // Formats for packets that are sent again (apt) take their bitrate from the one that they belong to.
      if (video && line.starts_with("a=fmtp:") && line.find(" apt=") == line.npos && line.find("x-google-start-bitrate=") == line.npos) {
        result.insert(result.find_last_not_of("\r\n") + 1, ";x-google-start-bitrate=" + std::to_string(std::min(kbps, max_start_kbps)));
      }
    }
    return result;
  }
}  // namespace webrtc_sdp
