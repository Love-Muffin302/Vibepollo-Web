/**
 * @file tests/unit/test_webrtc_sdp.cpp
 * @brief Test that a browser's offer names the bitrate chosen for the stream.
 */
#include "../tests_common.h"
#include "src/webrtc_sdp.h"

namespace {
  using webrtc_sdp::with_video_bitrate;

  // The parts of an offer in the order in which browsers write them, shortened.
  const std::string session = "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0 1 2\r\n";
  const std::string audio = "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\nc=IN IP4 0.0.0.0\r\na=mid:0\r\n";
  const std::string video_head = "m=video 9 UDP/TLS/RTP/SAVPF 96 97\r\nc=IN IP4 0.0.0.0\r\n";
  const std::string video_rest = "a=rtcp:9 IN IP4 0.0.0.0\r\na=mid:1\r\na=fmtp:97 apt=96\r\n";
  const std::string data = "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\nc=IN IP4 0.0.0.0\r\na=mid:2\r\n";
}  // namespace

TEST(WebrtcSdpTest, NamesTheBitrateForTheVideoOnly) {
  EXPECT_EQ(
    with_video_bitrate(session + audio + video_head + video_rest + data, 20000),
    session + audio + video_head + "b=AS:20000\r\n" + video_rest + data
  );
}

TEST(WebrtcSdpTest, KeepsTheBrowsersOwnLimit) {
  for (const std::string limit : {"b=AS:3000\r\n", "b=TIAS:3000000\r\n", "b=RS:0\r\nb=AS:3000\r\n"}) {
    const auto offer = session + video_head + limit + video_rest + data;
    EXPECT_EQ(with_video_bitrate(offer, 20000), offer);
  }
}

TEST(WebrtcSdpTest, PutsTheLimitWhereItIsAllowed) {
  // Behind the title, the address and other bandwidth lines, and in the video part even if nothing else follows there.
  EXPECT_EQ(with_video_bitrate("m=video 9 X 96\r\ni=screen\r\nc=IN IP4 0.0.0.0\r\nb=RS:0\r\na=mid:1\r\n", 5000), "m=video 9 X 96\r\ni=screen\r\nc=IN IP4 0.0.0.0\r\nb=RS:0\r\nb=AS:5000\r\na=mid:1\r\n");
  EXPECT_EQ(with_video_bitrate("m=video 9 X 96\r\na=mid:1\r\n", 5000), "m=video 9 X 96\r\nb=AS:5000\r\na=mid:1\r\n");
  EXPECT_EQ(with_video_bitrate(video_head + data, 5000), video_head + "b=AS:5000\r\n" + data);
}

TEST(WebrtcSdpTest, LeavesOtherOffersAlone) {
  EXPECT_EQ(with_video_bitrate(session + audio + data, 20000), session + audio + data);
  EXPECT_EQ(with_video_bitrate(session + video_head + video_rest, 0), session + video_head + video_rest);
  EXPECT_EQ(with_video_bitrate("", 20000), "");
  EXPECT_EQ(with_video_bitrate("m=audio 9 X 111\r\na=mid:0", 20000), "m=audio 9 X 111\r\na=mid:0");
}
