#!/usr/bin/env python3
"""Compile the production input batching and queue dispatch with recorded OS output.

Movement and scrolling that wait in the queue are combined before they reach the
OS. The batch functions, the dispatch and the relative-mouse and scroll handlers
are production code; the packets, the worker and the OS are fakes. Run directly
with Python; no platform backend, Moonlight, or configured build is needed.
--source can point at an older input.cpp to verify regression failures.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

from test_delayed_mouse_release import ROOT, function

PRELUDE = r'''
#include "src/controller_speaker_pcm.h"
#include "src/input_scroll_policy.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
struct worker_t {
  std::deque<std::function<void()>> tasks;
  template<class Function, class... Args>
  void push(Function f, Args... args) { tasks.push_back([=] { f(args...); }); }
  void drain() {
    while (!tasks.empty()) {
      auto f = std::move(tasks.front()); tasks.pop_front(); f();
    }
  }
} task_pool;
namespace config { struct { bool mouse = true, controller = true, high_resolution_scrolling = true; } input; }
// Amounts are big-endian on the wire; adding them without converting gives a wrong sum.
namespace util::endian {
  template<class T> T big(T value) {
    auto bytes = reinterpret_cast<std::uint8_t *>(&value);
    std::reverse(bytes, bytes + sizeof(value));
    return value;
  }
  template<class T> T little(T value) { return value; }
}
constexpr std::uint32_t KEY_DOWN_EVENT_MAGIC = 0x03, KEY_UP_EVENT_MAGIC = 0x04, UTF8_TEXT_EVENT_MAGIC = 0x17;
constexpr std::uint32_t MOUSE_MOVE_ABS_MAGIC = 0x05, MOUSE_MOVE_REL_MAGIC_GEN5 = 0x07;
constexpr std::uint32_t MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5 = 0x08, MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5 = 0x09;
constexpr std::uint32_t SCROLL_MAGIC_GEN5 = 0x0a, MULTI_CONTROLLER_MAGIC_GEN5 = 0x0c;
constexpr std::uint32_t SS_HSCROLL_MAGIC = 0x55000001, SS_TOUCH_MAGIC = 0x55000002, SS_PEN_MAGIC = 0x55000003;
constexpr std::uint32_t SS_CONTROLLER_ARRIVAL_MAGIC = 0x55000004, SS_CONTROLLER_TOUCH_MAGIC = 0x55000005;
constexpr std::uint32_t SS_CONTROLLER_MOTION_MAGIC = 0x55000006, SS_CONTROLLER_BATTERY_MAGIC = 0x55000007;
constexpr std::uint32_t SS_STEAM_CONTROLLER_ATTRIBUTES_MAGIC = 0x55000008;
#pragma pack(push, 1)
struct NV_INPUT_HEADER { std::uint32_t size, magic; };
struct NV_REL_MOUSE_MOVE_PACKET { NV_INPUT_HEADER header; short deltaX, deltaY; };
struct NV_ABS_MOUSE_MOVE_PACKET { NV_INPUT_HEADER header; short x, y, unused, width, height; };
struct NV_MOUSE_BUTTON_PACKET { NV_INPUT_HEADER header; std::uint8_t button; };
struct NV_SCROLL_PACKET { NV_INPUT_HEADER header; short scrollAmt1, scrollAmt2, zero3; };
struct SS_HSCROLL_PACKET { NV_INPUT_HEADER header; short scrollAmount; };
struct NV_KEYBOARD_PACKET { NV_INPUT_HEADER header; char flags; short keyCode; char modifiers; short zero2; };
#pragma pack(pop)
using PNV_INPUT_HEADER = NV_INPUT_HEADER *;
using PNV_REL_MOUSE_MOVE_PACKET = NV_REL_MOUSE_MOVE_PACKET *;
using PNV_ABS_MOUSE_MOVE_PACKET = NV_ABS_MOUSE_MOVE_PACKET *;
using PNV_MOUSE_BUTTON_PACKET = NV_MOUSE_BUTTON_PACKET *;
using PNV_SCROLL_PACKET = NV_SCROLL_PACKET *;
using PSS_HSCROLL_PACKET = SS_HSCROLL_PACKET *;
using PNV_KEYBOARD_PACKET = NV_KEYBOARD_PACKET *;
// The dispatch names these types, but no case queues them.
template<int N> struct unused_packet {};
using PNV_UNICODE_PACKET = unused_packet<0> *;
using PNV_MULTI_CONTROLLER_PACKET = unused_packet<1> *;
using PSS_TOUCH_PACKET = unused_packet<2> *;
using PSS_PEN_PACKET = unused_packet<3> *;
using PSS_CONTROLLER_ARRIVAL_PACKET = unused_packet<4> *;
using PSS_CONTROLLER_TOUCH_PACKET = unused_packet<5> *;
using PSS_CONTROLLER_MOTION_PACKET = unused_packet<6> *;
using PSS_CONTROLLER_BATTERY_PACKET = unused_packet<7> *;
using PSS_STEAM_CONTROLLER_ATTRIBUTES_PACKET = unused_packet<8> *;
struct event_t {
  std::string what;
  int x = 0, y = 0;
  bool operator==(const event_t &) const = default;
};
std::vector<event_t> events;
struct controller_t {
  int x = 0, y = 0;
  void move_relative(std::array<int, 2> delta) {
    x += delta[0]; y += delta[1];
    events.push_back({"move", delta[0], delta[1]});
  }
} controller;
auto mouse_controller = &controller;
namespace platf {
  struct input_t {};
  void scroll(input_t &, int amount) { events.push_back({"vertical scroll", amount}); }
  void hscroll(input_t &, int amount) { events.push_back({"horizontal scroll", amount}); }
  bool mouse_requires_scroll_ticks(input_t &) { return false; }
}
platf::input_t platf_input;
'''

# Placed in the production namespace, after the production queue entry and batch result types.
FAKES = r'''
struct gamepad_t { int id = -1; bool guide_key_down = false; };
struct input_t {
  std::list<queued_input_packet_t> input_queue;
  std::mutex input_queue_lock;
  std::atomic_bool input_queue_task_scheduled {false};
  std::atomic_uint64_t guide_permission_state {1};
  std::vector<gamepad_t> gamepads;
  controller_speaker_pcm::owner_bindings speaker_bindings;
  bool mouse_left_button_delay = true;
  std::int32_t accumulated_vscroll_delta = 0, accumulated_hscroll_delta = 0;
};
void refresh_input_geometry(const std::shared_ptr<input_t> &) {}
void send_gamepad_state(const gamepad_t &) {}
void print(void *) {}
void passthrough(std::shared_ptr<input_t> &, PNV_ABS_MOUSE_MOVE_PACKET packet) {
  events.push_back({"position", util::endian::big(packet->x), util::endian::big(packet->y)});
}
// Record where the pointer is, because that is where the click lands.
void passthrough(std::shared_ptr<input_t> &, PNV_MOUSE_BUTTON_PACKET packet) {
  const bool release = packet->header.magic == MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5;
  events.push_back({release ? "release at" : "press at", controller.x, controller.y});
}
void passthrough(std::shared_ptr<input_t> &, PNV_KEYBOARD_PACKET packet, bool) {
  events.push_back({packet->header.magic == KEY_UP_EVENT_MAGIC ? "key up" : "key down", packet->keyCode});
}
void passthrough(PNV_UNICODE_PACKET) { std::abort(); }
template<int N> void passthrough(std::shared_ptr<input_t> &, unused_packet<N> *) { std::abort(); }
template<int N> batch_result_e batch(unused_packet<N> *, unused_packet<N> *) { std::abort(); }
'''

TESTS = r'''
using namespace input;
short wire(int amount) { return util::endian::big(static_cast<short>(amount)); }
NV_REL_MOUSE_MOVE_PACKET movement(int x, int y) { return {{0, MOUSE_MOVE_REL_MAGIC_GEN5}, wire(x), wire(y)}; }
NV_ABS_MOUSE_MOVE_PACKET position(int x, int y) {
  return {{0, MOUSE_MOVE_ABS_MAGIC}, wire(x), wire(y), 0, wire(1920), wire(1080)};
}
NV_SCROLL_PACKET vertical(int amount) { return {{0, SCROLL_MAGIC_GEN5}, wire(amount), wire(amount), 0}; }
SS_HSCROLL_PACKET horizontal(int amount) { return {{0, SS_HSCROLL_MAGIC}, wire(amount)}; }
NV_MOUSE_BUTTON_PACKET button(bool release) {
  return {{0, release ? MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5 : MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5}, 1};
}
NV_KEYBOARD_PACKET key(short code, bool release) {
  return {{0, release ? KEY_UP_EVENT_MAGIC : KEY_DOWN_EVENT_MAGIC}, 0, code, 0, 0};
}
// Batch through the header overload, like the dispatch does.
template<class Packet> batch_result_e combine(Packet &first, Packet &second) {
  return batch((PNV_INPUT_HEADER) &first, (PNV_INPUT_HEADER) &second);
}
template<class Packet> void expect_sum(Packet first, Packet second, Packet sum) {
  assert(combine(first, second) == batch_result_e::batched);
  assert(std::memcmp(&first, &sum, sizeof(first)) == 0);
}
template<class Packet> void expect_ends_batch(Packet first, Packet second) {
  const auto unchanged = first;
  assert(combine(first, second) == batch_result_e::terminate_batch);
  assert(std::memcmp(&first, &unchanged, sizeof(first)) == 0);
}
// Queue everything before the worker runs, as when the OS is slower than the client.
template<class... Packets> void deliver(const Packets &...packets) {
  auto client = std::make_shared<input_t>();
  const auto queue = [&](const auto &packet) {
    const auto bytes = reinterpret_cast<const std::uint8_t *>(&packet);
    client->input_queue.push_back({{bytes, bytes + sizeof(packet)}});
  };
  (queue(packets), ...);
  client->input_queue_task_scheduled = true;
  task_pool.push(passthrough_next_message, client);
  task_pool.drain();
  assert(client->input_queue.empty() && !client->input_queue_task_scheduled);
}
void expect(std::initializer_list<event_t> wanted) {
  if (events != std::vector<event_t>(wanted)) {
    std::cerr << "Unexpected OS input:\n";
    for (const auto &event : events) std::cerr << "  " << event.what << ' ' << event.x << ' ' << event.y << '\n';
    std::exit(1);
  }
}
int main(int argc, char **argv) {
  assert(argc == 2);
  const std::string test = argv[1];
  if (test == "movement_sum") {
    expect_sum(movement(3, 4), movement(10, 20), movement(13, 24));
  } else if (test == "movement_negative_sum") {
    expect_sum(movement(-3, -4), movement(-10, -20), movement(-13, -24));
    expect_sum(movement(5, -7), movement(-20, 3), movement(-15, -4));
  } else if (test == "movement_limits") {
    expect_sum(movement(32000, -32000), movement(767, -768), movement(32767, -32768));
  } else if (test == "movement_overflow") {
    expect_ends_batch(movement(32767, 32767), movement(1, 1));
    expect_ends_batch(movement(-32768, -32768), movement(-1, -1));
    // One axis is enough, and the other one must not be half applied.
    expect_ends_batch(movement(32767, 1), movement(1, 1));
    expect_ends_batch(movement(-32768, 1), movement(-1, 1));
    expect_ends_batch(movement(1, 32767), movement(1, 1));
    expect_ends_batch(movement(1, -32768), movement(1, -1));
  } else if (test == "vertical_scroll_sum") {
    expect_sum(vertical(120), vertical(240), vertical(360));
  } else if (test == "vertical_scroll_negative_sum") {
    expect_sum(vertical(-120), vertical(-240), vertical(-360));
    expect_sum(vertical(120), vertical(-360), vertical(-240));
  } else if (test == "vertical_scroll_limits") {
    expect_sum(vertical(32000), vertical(767), vertical(32767));
    expect_sum(vertical(-32000), vertical(-768), vertical(-32768));
  } else if (test == "vertical_scroll_overflow") {
    expect_ends_batch(vertical(32767), vertical(1));
    expect_ends_batch(vertical(-32768), vertical(-1));
  } else if (test == "horizontal_scroll_sum") {
    expect_sum(horizontal(120), horizontal(240), horizontal(360));
  } else if (test == "horizontal_scroll_negative_sum") {
    expect_sum(horizontal(-120), horizontal(-240), horizontal(-360));
    expect_sum(horizontal(120), horizontal(-360), horizontal(-240));
  } else if (test == "horizontal_scroll_limits") {
    expect_sum(horizontal(32000), horizontal(767), horizontal(32767));
    expect_sum(horizontal(-32000), horizontal(-768), horizontal(-32768));
  } else if (test == "horizontal_scroll_overflow") {
    expect_ends_batch(horizontal(32767), horizontal(1));
    expect_ends_batch(horizontal(-32768), horizontal(-1));
  } else if (test == "queued_movement_becomes_one") {
    deliver(movement(1, 2), movement(30, -40), movement(-6, 8));
    expect({{"move", 25, -30}});
  } else if (test == "queued_overflow_loses_nothing") {
    deliver(movement(30000, 0), movement(30000, 0), movement(-5, 0));
    expect({{"move", 30000, 0}, {"move", 29995, 0}});
  } else if (test == "click_between_movements") {
    deliver(movement(10, 0), movement(5, 3), button(false), movement(-2, -2), movement(-3, 0), button(true),
            movement(1, 1));
    expect({{"move", 15, 3}, {"press at", 15, 3}, {"move", -5, -2}, {"release at", 10, 1}, {"move", 1, 1}});
  } else if (test == "key_between_movements") {
    deliver(movement(1, 0), movement(2, 0), key(0x41, false), movement(3, 0), movement(4, 0), key(0x41, true),
            movement(5, 0));
    expect({{"move", 3, 0}, {"key down", 0x41}, {"move", 7, 0}, {"key up", 0x41}, {"move", 5, 0}});
  } else if (test == "different_types_stay_separate") {
    deliver(movement(1, 2), movement(3, 4), vertical(120), vertical(120), horizontal(120), horizontal(120),
            vertical(-120), position(5, 6), movement(7, 8));
    expect({{"move", 4, 6}, {"vertical scroll", 240}, {"horizontal scroll", 240}, {"vertical scroll", -120},
            {"position", 5, 6}, {"move", 7, 8}});
  } else if (test == "whole_ticks_are_kept") {
    config::input.high_resolution_scrolling = false;
    deliver(vertical(60), vertical(60), vertical(120), horizontal(-60), horizontal(-60), horizontal(-120));
    expect({{"vertical scroll", 240}, {"horizontal scroll", -240}});
  } else if (test == "opposite_scrolls_send_nothing") {
    // Combining must not turn two real scrolls into an empty one.
    deliver(vertical(120), vertical(-120), horizontal(-120), horizontal(120));
    expect({});
  } else { return 2; }
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT / 'src/input.cpp')
    args = parser.parse_args()
    source = args.source.read_text(encoding='utf-8')
    types = '\n'.join(function(source, signature) + ';' for signature in (
        'struct queued_input_packet_t {',
        'enum class batch_result_e {',
    ))
    handlers = '\n'.join(function(source, signature) for signature in (
        'void passthrough(std::shared_ptr<input_t> &input, PNV_REL_MOUSE_MOVE_PACKET packet)',
        'void passthrough(std::shared_ptr<input_t> &input, PNV_SCROLL_PACKET packet)',
        'void passthrough(std::shared_ptr<input_t> &input, PSS_HSCROLL_PACKET packet)',
        'batch_result_e batch(PNV_REL_MOUSE_MOVE_PACKET dest, PNV_REL_MOUSE_MOVE_PACKET src)',
        'batch_result_e batch(PNV_ABS_MOUSE_MOVE_PACKET dest, PNV_ABS_MOUSE_MOVE_PACKET src)',
        'batch_result_e batch(PNV_SCROLL_PACKET dest, PNV_SCROLL_PACKET src)',
        'batch_result_e batch(PSS_HSCROLL_PACKET dest, PSS_HSCROLL_PACKET src)',
        'batch_result_e batch(PNV_INPUT_HEADER dest, PNV_INPUT_HEADER src)',
        'void passthrough_next_message(std::shared_ptr<input_t> input)',
    ))
    cases = re.findall(r'test == "([^"]+)"', TESTS)
    failures = []
    with tempfile.TemporaryDirectory(prefix='input-batching-') as temp:
        cpp = Path(temp) / 'test.cpp'
        binary = Path(temp) / 'test'
        cpp.write_text(f'{PRELUDE}\nnamespace input {{\n{types}{FAKES}{handlers}\n}}\n{TESTS}', encoding='utf-8')
        subprocess.run(['c++', '-I', str(ROOT), '-std=c++20', '-Wall', '-Wextra', '-Wno-sign-compare',
                        str(cpp), '-o', str(binary)], check=True)
        for case in cases:
            result = subprocess.run([str(binary), case], capture_output=True, text=True)
            print(f'{"PASS" if result.returncode == 0 else "FAIL"}: {case}')
            if result.returncode:
                failures.append(case)
                print(result.stderr, end='')
    print(f'{len(cases) - len(failures)}/{len(cases)} passed')
    return bool(failures)


if __name__ == '__main__':
    raise SystemExit(main())
