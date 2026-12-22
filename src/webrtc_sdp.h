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
   * @brief Name the chosen bitrate as the limit for the video in a browser's offer.
   * @param offer The browser's offer.
   * @param kbps The bitrate chosen for the stream.
   * @return The offer with that limit, or with the browser's own one if it names any.
   * @note Browsers usually name none. libwebrtc then stops at its default, 2500 kbit/s from about 1080p on.
   *       `local_video_bandwidth_kbps` in its wrapper doesn't help: it only reaches video with the mid "video".
   */
  inline std::string with_video_bitrate(std::string_view offer, int kbps) {
    std::string result;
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
        missing = kbps > 0 && line.starts_with("m=video ");
      }
      result += line;
    }
    return result;
  }
}  // namespace webrtc_sdp
