#!/usr/bin/env python3
"""Compile the production browser-message decoder and check the host packets it creates.

Every packet is also run through the production input validator, so a message
that decodes but would later be dropped by the host fails here. Needs the
moonlight-common-c submodule and nlohmann/json headers (AUDIT_JSON_INCLUDE can
override the include directory).
"""
import os
from pathlib import Path
import subprocess
import tempfile

from test_delayed_mouse_release import ROOT, function

PRELUDE = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
extern "C" {
#include <moonlight-common-c/src/Input.h>
#include <moonlight-common-c/src/Limelight.h>
}
#include <nlohmann/json.hpp>
#include "src/crypto_permissions_for_test.h"
#include "src/steam_controller_protocol.h"
#include "src/utility.h"
using namespace std::literals;
std::ostringstream logs;
#define BOOST_LOG(level) logs
namespace input {
'''

RECORDER = r'''
  struct input_t {};
  std::vector<std::vector<std::uint8_t>> sent;
  void passthrough(std::shared_ptr<input_t> &context, std::vector<std::uint8_t> &&packet, const crypto::PERM &permission) {
    assert(context && permission == crypto::PERM::_all_inputs);
    if (!validate_packet(packet)) {
      std::cerr << "host validator rejected a packet: " << logs.str() << '\n';
      std::abort();
    }
    sent.push_back(std::move(packet));
  }
}
struct BrowserInput {
  std::shared_ptr<input::input_t> context = std::make_shared<input::input_t>();
  std::mutex gamepad_mutex;
  std::bitset<16> gamepads;
};
std::shared_ptr<BrowserInput> browser_input = std::make_shared<BrowserInput>();
std::shared_ptr<BrowserInput> current_input_context(std::string_view) { return browser_input; }
'''

TESTS = r'''
std::uint32_t magic_of(const std::vector<std::uint8_t> &packet) {
  NV_INPUT_HEADER header;
  std::memcpy(&header, packet.data(), sizeof(header));
  return util::endian::little(header.magic);
}

std::vector<std::vector<std::uint8_t>> decode(const std::string &message) {
  input::sent.clear();
  handle_input_message(message);
  return input::sent;
}

std::vector<std::vector<std::uint8_t>> decode_text(const std::string &text) {
  return decode(nlohmann::json {{"type", "text"}, {"text", text}}.dump());
}

std::pair<int, int> relative_delta(const std::vector<std::uint8_t> &packet) {
  assert(magic_of(packet) == MOUSE_MOVE_REL_MAGIC_GEN5 && packet.size() == sizeof(NV_REL_MOUSE_MOVE_PACKET));
  NV_REL_MOUSE_MOVE_PACKET move;
  std::memcpy(&move, packet.data(), sizeof(move));
  return {util::endian::big(move.deltaX), util::endian::big(move.deltaY)};
}

// Reads text the way input::passthrough(PNV_UNICODE_PACKET) does.
std::string text_of(const std::vector<std::uint8_t> &packet) {
  assert(magic_of(packet) == UTF8_TEXT_EVENT_MAGIC);
  NV_UNICODE_PACKET text {};
  std::memcpy(&text, packet.data(), packet.size());
  return {text.text, util::endian::big(text.header.size) - sizeof(text.header.magic)};
}

// Rebuilds typed input, writing Enter as a line feed.
std::string typed(const std::vector<std::vector<std::uint8_t>> &packets) {
  std::string result;
  for (const auto &packet : packets) {
    const auto magic = magic_of(packet);
    if (magic == UTF8_TEXT_EVENT_MAGIC) {
      const auto text = text_of(packet);
      assert(!text.empty() && text.size() <= UTF8_TEXT_EVENT_MAX_COUNT);
      assert((static_cast<unsigned char>(text.front()) & 0xC0) != 0x80);  // never starts inside a character
      result += text;
      continue;
    }
    NV_KEYBOARD_PACKET key;
    assert((magic == KEY_DOWN_EVENT_MAGIC || magic == KEY_UP_EVENT_MAGIC) && packet.size() == sizeof(key));
    std::memcpy(&key, packet.data(), sizeof(key));
    assert(key.keyCode == 0x0D && key.modifiers == 0);
    if (magic == KEY_DOWN_EVENT_MAGIC) result += '\n';
  }
  return result;
}

int main() {
  // Relative mouse movement.
  auto packets = decode(R"({"type":"mouse_move_relative","dx":12,"dy":-7})");
  assert(packets.size() == 1 && relative_delta(packets[0]) == std::pair(12, -7));
  packets = decode(R"({"type":"mouse_move_relative","dx":-300.6,"dy":0.4})");
  assert(packets.size() == 1 && relative_delta(packets[0]) == std::pair(-301, 0));
  packets = decode(R"({"type":"mouse_move_relative","dx":1e12,"dy":-1e12})");
  assert(packets.size() == 1 && relative_delta(packets[0]) == std::pair(32767, -32768));
  for (const auto *message : {
         R"({"type":"mouse_move_relative"})",
         R"({"type":"mouse_move_relative","dx":0,"dy":0})",
         R"({"type":"mouse_move_relative","dx":"5","dy":null})",
         R"({"type":"mouse_move_relative","dx":[1],"dy":{"a":1}})",
         R"({"type":"mouse_move_relative","dx":1e999,"dy":1})",
       }) {
    assert(decode(message).empty());
  }

  // A captured mouse has no position, so its buttons must not move the cursor.
  packets = decode(R"({"type":"mouse_down","button":2})");
  assert(packets.size() == 1 && magic_of(packets[0]) == MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5);
  packets = decode(R"({"type":"mouse_up","button":2})");
  assert(packets.size() == 1 && magic_of(packets[0]) == MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5);
  packets = decode(R"({"type":"mouse_down","button":0,"x":0.5,"y":0.5})");
  assert(packets.size() == 2 && magic_of(packets[0]) == MOUSE_MOVE_ABS_MAGIC);

  // Text.
  packets = decode_text("a");
  assert(packets.size() == 1 && text_of(packets[0]) == "a");
  const std::string exact(UTF8_TEXT_EVENT_MAX_COUNT, 'x');
  assert(decode_text(exact).size() == 1 && typed(decode_text(exact)) == exact);
  assert(decode_text(exact + "y").size() == 2 && typed(decode_text(exact + "y")) == exact + "y");

  // Characters of every UTF-8 length cross each possible chunk boundary.
  for (const std::string character : {"z", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80"}) {
    for (std::size_t padding = 0; padding <= UTF8_TEXT_EVENT_MAX_COUNT; ++padding) {
      std::string text(padding, '-');
      for (int i = 0; i < 40; ++i) text += character;
      assert(typed(decode_text(text)) == text);
    }
  }

  // Line breaks are Enter presses, once each, in order with the text around them.
  assert(typed(decode_text("one\ntwo\r\nthree\rfour\n\n")) == "one\ntwo\nthree\nfour\n\n");
  assert(decode_text("\r\n").size() == 2);
  // Tabs are typed; other control characters are not.
  assert(typed(decode_text(std::string("a\tb\x01\x1B\x7F" "c\0d", 9))) == "a\tbcd");
  assert(decode_text("\x07").empty() && decode_text("").empty());
  assert(decode(R"({"type":"text"})").empty() && decode(R"({"type":"text","text":5})").empty());
  assert(decode("{\"type\":\"text\",\"text\":\"\xC3\"}").empty());  // malformed UTF-8 never parses

  // Oversized text is refused as a whole instead of being typed in part.
  assert(typed(decode_text(std::string(64 * 1024, 'q'))).size() == 64 * 1024);
  logs.str("");
  assert(decode_text(std::string(64 * 1024 + 1, 'q')).empty() && !logs.str().empty());

  std::cout << "PASS: relative mouse, captured buttons, text chunks, line breaks and rejected messages\n";
}
'''


def main():
    source = (ROOT / 'src/webrtc_stream.cpp').read_text()
    input_source = (ROOT / 'src/input.cpp').read_text()
    crypto = (ROOT / 'src/crypto.h').read_text()

    validator_start = input_source.index('  struct validated_input_packet_t {')
    validator = input_source[validator_start:input_source.index('  /**', validator_start)]
    constants = '\n'.join(line for line in source.splitlines()
                          if line.strip().startswith(('constexpr short kAbsCoordinateMax', 'constexpr std::size_t kMaxTextInputBytes')))
    decoder = source[source.index('    uint8_t modifiers_from_json(const nlohmann::json &input)'):
                     source.index('#ifdef SUNSHINE_ENABLE_WEBRTC\n    struct SessionIceContext {')]

    permissions = 'namespace crypto {\n' + function(crypto, 'enum class PERM : uint32_t') + ';\n}\n'
    includes = ['-I', str(ROOT), '-I', str(ROOT / 'third-party')]
    if json_include := os.environ.get('AUDIT_JSON_INCLUDE'):
        includes += ['-I', json_include]
    with tempfile.TemporaryDirectory(prefix='browser-messages-') as temp:
        directory = Path(temp)
        (directory / 'src').mkdir()
        (directory / 'src/crypto_permissions_for_test.h').write_text(permissions)
        cpp, binary = directory / 'test.cpp', directory / 'test'
        cpp.write_text(PRELUDE + validator + RECORDER + constants + '\n' + decoder + TESTS)
        subprocess.run(['c++', '-I', temp, *includes, '-std=c++23', '-Wall', '-Wextra', '-Wno-missing-field-initializers',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
