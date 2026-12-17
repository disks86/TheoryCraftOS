/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The kernel's side of scripts/hil-run.py (docs/HardwareTesting.md), without the kernel: the request file with every truncation and bit flip,
// the runner's commands, and the log's ring, read by threads while another writes round and round it.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "HardwareTest/HardwareTestLog.hpp"
#include "HardwareTest/HardwareTestRequest.hpp"

using namespace hardware_test;

static int failures = 0;
#define CHECK(c)                                          \
  do {                                                    \
    if (!(c)) {                                           \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      ++failures;                                         \
    }                                                     \
  } while (0)

static Optional<Request> parse(const std::string& text) {
  const std::vector<char> exact(text.begin(), text.end());   // (no NUL after it: an over-read is a sanitizer report)
  return parse_request(StringView(exact.data(), exact.size()));
}

static void test_request() {
  const std::string head = "tcos-hardware-test 1\n", where = "host=192.168.37.33\nport=47110\n", token = "token=0123456789abcdefABCDEF\n";
  const std::string good = head + where + token;
  Optional<Request> r = parse(good);
  CHECK(r.has_value());
  if (r) {
    CHECK(r->host == network::Ipv4Address::make(192, 168, 37, 33));
    CHECK(r->port == 47110);
    CHECK(r->token.view() == "0123456789abcdefABCDEF");
    CHECK(r->restart_at_end && r->boot_disk_only && r->panic_restart_seconds == 60);   // (the careful defaults)
  }
  r = parse("tcos-hardware-test 1\r\n# a comment\r\n\r\n host = 10.0.2.2 \r\nport=1\r\n" + token + "end=poweroff\r\ndisks=all\r\npanic-restart=0\r\nlater=thing");
  CHECK(r && !r->restart_at_end && !r->boot_disk_only && r->panic_restart_seconds == 0 && r->port == 1);

  for (const std::string& bad : {std::string(), head, where + token, head + where, head + token, "tcos-hardware-test 2\n" + where + token, head + "port=1\n" + token,
                                 good + "no equals sign\n", good + "port=0\n", good + "port=65536\n", good + "port=-1\n", good + "port=99999999999999999999\n",
                                 good + "host=1.2.3\n", good + "host=1.2.3.256\n", good + "host=1.2.3.4.5\n", good + "host=1..3.4\n", good + "host=0001.2.3.4\n", good + "host=0.0.0.0\n",
                                 good + "token=short\n", good + "token=" + std::string(65, 'a') + "\n", good + "token=0123456789abcde/\n", good + "end=explode\n", good + "disks=some\n",
                                 good + "panic-restart=3601\n", good + std::string(5000, '\n')})
    CHECK(!parse(bad).has_value());
  CHECK(parse(good + "token=" + std::string(64, 'z') + "\n").has_value());

  // Truncated anywhere: refused until the token is long enough, never out of bounds.
  for (size_t n = 0; n < good.size(); ++n) CHECK(parse(good.substr(0, n)).has_value() == (n >= head.size() + where.size() + 6 + Request::kMinTokenBytes));
  // Every bit flip: whatever is accepted is within the limits.
  for (size_t i = 0; i < good.size(); ++i)
    for (int bit = 0; bit < 8; ++bit) {
      std::string flipped = good;
      flipped[i] = char(flipped[i] ^ (1 << bit));
      const Optional<Request> f = parse(flipped);
      if (f) CHECK(f->port != 0 && !f->host.is_unspecified() && f->token.size() >= Request::kMinTokenBytes);
      if (i < head.size() - 1) CHECK(!f.has_value());
    }
}

static void test_commands() {
  const auto feed = [](const std::string& text) {
    HostCommandReader reader;
    std::vector<HostCommand> got;
    for (char c : text)
      if (const HostCommand command = reader.take(c); command != HostCommand::None) got.push_back(command);
    return got;
  };
  CHECK(feed("restart\n") == std::vector<HostCommand>{HostCommand::Restart});
  CHECK(feed("poweroff\r\nrestart\n") == (std::vector<HostCommand>{HostCommand::PowerOff, HostCommand::Restart}));
  CHECK(feed("picture\npicture\npoweroff\n") == (std::vector<HostCommand>{HostCommand::Picture, HostCommand::Picture, HostCommand::PowerOff}));
  CHECK(feed("restart").empty());
  CHECK(feed("\nRESTART\nrestart now\n").empty());
  CHECK(feed(std::string(1000, 'x') + "restart\n").empty());                                                          // (too long: the whole line is dropped)
  CHECK(feed(std::string(1000, 'x') + "\nrestart\n") == std::vector<HostCommand>{HostCommand::Restart});              // (and the next one is good again)
}

static void test_ring() {
  static LogRing<16> ring;
  uint8_t out[32];
  uint64_t at = 0;
  CHECK(ring.read(&at, ByteView(out)) == 0);
  for (char c : std::string("hello")) ring.put(c);
  ring.put('\0');
  CHECK(ring.end() == 5);
  CHECK(ring.read(&at, ByteView(out)) == 5 && at == 0 && StringView(ConstByteView(out).first(5)) == "hello");
  CHECK(ring.read(&at, ByteView(out).first(2)) == 2 && at == 0);      // (a small buffer takes the beginning)
  at = 5;
  CHECK(ring.read(&at, ByteView(out)) == 0 && at == 5);
  for (int i = 0; i < 40; ++i) ring.put(char('A' + i % 26));
  at = 5;
  const uint64_t count = ring.read(&at, ByteView(out));
  CHECK(at == 45 - 16 + 1 && count == 15);                            // (moved forward to the oldest byte kept)
  for (uint64_t i = 0; i < count; ++i) CHECK(out[i] == uint8_t('A' + (at + i - 5) % 26));
}

// Each line gets the time of its first character in front, and nothing in the text can pass for such a mark.
static void test_time_marks() {
  static LogRing<128> ring;
  TimedWriter<LogRing<128>> writer(ring);
  uint64_t now = 1999;
  uint32_t asked = 0;
  const auto clock = [&] { ++asked; return now; };
  for (char c : std::string("ab")) writer.put(c, clock);
  now = 0x12345678ull * 1000;
  for (char c : std::string("c\n\nd\x01")) writer.put(c, clock);
  writer.put('\0', clock);
  uint8_t out[128];
  uint64_t at = 0;
  const uint64_t count = ring.read(&at, ByteView(out));
  CHECK(StringView(ConstByteView(out).first(count)) == "\x01" "00000001 abc\n" "\x01" "12345678 \n" "\x01" "12345678 d");
  CHECK(asked == 3);
}

// One writer going round a small ring as fast as it can, readers that fall behind: every byte a reader gets is the one of that position.
static void test_ring_threads() {
  static LogRing<256> ring;
  constexpr uint64_t kBytes = 2000000;
  const auto value = [](uint64_t position) { return char(1 + (position * 2654435761u >> 7) % 255); };
  std::atomic<uint64_t> wrong{0}, got{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t)
    readers.emplace_back([&, t] {
      uint8_t out[100];
      uint64_t at = 0;
      while (at < kBytes) {
        const uint64_t count = ring.read(&at, ByteView(out).first(uint64_t(20 + 40 * t)));
        for (uint64_t i = 0; i < count; ++i) wrong += char(out[i]) != value(at + i);
        at += count;
        got += count;
      }
    });
  for (uint64_t i = 0; i < kBytes; ++i) {
    ring.put(value(i));
    if (i % 512 == 0) std::this_thread::yield();
  }
  for (std::thread& r : readers) r.join();
  CHECK(wrong == 0);
  CHECK(got > 0);
}

int main() {
  test_request();
  test_commands();
  test_ring();
  test_time_marks();
  test_ring_threads();
  printf(failures ? "HardwareTestTest: %d failures\n" : "HardwareTestTest: passed\n", failures);
  return failures != 0;
}
