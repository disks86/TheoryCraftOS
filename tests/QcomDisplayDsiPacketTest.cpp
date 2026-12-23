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

// DSI command DMA packets and read answers (DisplayMdpDpu.md 13.1): the buffer layout of short and long packets, the flags byte, the
// batch rules, the read-back window, and the long-read chunking against a simulated panel, including fewer bytes than asked, an
// acknowledge-and-error answer, an appended report, every truncated count and every single-bit flip of a window.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPacket.hpp"

using namespace hardware::qcom_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static bool bytes_are(const uint8_t* got, std::initializer_list<uint8_t> want) {
  size_t i = 0;
  for (const uint8_t b : want)
    if (got[i++] != b) return false;
  return true;
}

static void test_packets() {
  uint8_t buffer[64];
  uint32_t length = 0;
  {  // A DCS short write with one parameter on channel 1: [hdr1, hdr2, hdr0, flags], last packet.
    const uint8_t params[2] = {0x53, 0x24};
    const DsiPacket p{1, dsi_type::kDcsShortWrite1, ConstByteView(params)};
    CHECK(dsi_packet_bytes(p) == 4);
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&p, 1), false, ByteView(buffer), &length) == DsiPacketError::None && length == 4);
    CHECK(bytes_are(buffer, {0x53, 0x24, 0x55, 0x80}));
  }
  {  // A DCS long write of 5 bytes: word count in hdr1/hdr2, long flag, payload padded with 0xff.
    const uint8_t payload[5] = {0x2a, 0x00, 0x00, 0x04, 0x37};
    const DsiPacket p{0, dsi_type::kDcsLongWrite, ConstByteView(payload)};
    CHECK(dsi_packet_bytes(p) == 12);
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&p, 1), false, ByteView(buffer), &length) == DsiPacketError::None && length == 12);
    CHECK(bytes_are(buffer, {5, 0, 0x39, 0xc0, 0x2a, 0x00, 0x00, 0x04, 0x37, 0xff, 0xff, 0xff}));
  }
  {  // A read: response flag; a long packet of exactly 4 bytes needs no padding.
    const uint8_t param[1] = {0x0a};
    const uint8_t four[4] = {1, 2, 3, 4};
    const DsiPacket batch[3] = {{0, dsi_type::kSetMaxReturnPacketSize, ConstByteView(four).first(2)},
                                {2, dsi_type::kGenericLongWrite, ConstByteView(four)},
                                {0, dsi_type::kDcsRead, ConstByteView(param)}};
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(batch), false, ByteView(buffer), &length) == DsiPacketError::None && length == 4 + 8 + 4);
    CHECK(bytes_are(buffer, {1, 2, 0x37, 0x00, 4, 0, 0xa9, 0x40, 1, 2, 3, 4, 0x0a, 0x00, 0x06, 0xa0}));   // bit 7 on the last only
  }
  {  // Types.
    CHECK(dsi_type_is_long(0x39) && dsi_type_is_long(0x29) && dsi_type_is_long(0x0a) && dsi_type_is_long(0x3e) && dsi_type_is_long(0x09));
    CHECK(!dsi_type_is_long(0x05) && !dsi_type_is_long(0x37) && !dsi_type_is_long(0x06));
    CHECK(dsi_type_is_read(0x06) && dsi_type_is_read(0x04) && dsi_type_is_read(0x14) && dsi_type_is_read(0x24) && !dsi_type_is_read(0x05));
  }
  {  // Errors: nothing written.
    const uint8_t three[3] = {1, 2, 3};
    const DsiPacket bad_channel{4, dsi_type::kDcsShortWrite0, ConstByteView()};
    const DsiPacket bad_type{0, 0x40, ConstByteView()};
    const DsiPacket bad_short{0, dsi_type::kDcsShortWrite1, ConstByteView(three)};
    for (const DsiPacket& p : {bad_channel, bad_type, bad_short}) {
      CHECK(dsi_packet_bytes(p) == 0);
      CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&p, 1), false, ByteView(buffer), &length) == DsiPacketError::BadArgument && length == 0);
    }
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(), false, ByteView(buffer), &length) == DsiPacketError::BadArgument);
    std::vector<uint8_t> huge(0x10000, 0);
    const DsiPacket too_long{0, dsi_type::kDcsLongWrite, ConstByteView(huge.data(), huge.size())};
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&too_long, 1), false, ByteView(buffer), &length) == DsiPacketError::BadArgument);
    const DsiPacket big{0, dsi_type::kDcsLongWrite, ConstByteView(huge.data(), 61)};
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&big, 1), false, ByteView(buffer), &length) == DsiPacketError::NoSpace);
    // Broadcast batches are limited to 240 bytes.
    std::vector<uint8_t> out(1024);
    const DsiPacket b236{0, dsi_type::kDcsLongWrite, ConstByteView(huge.data(), 236)};
    const DsiPacket b237{0, dsi_type::kDcsLongWrite, ConstByteView(huge.data(), 237)};
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&b236, 1), true, ByteView(out.data(), out.size()), &length) == DsiPacketError::None && length == 240);
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&b237, 1), true, ByteView(out.data(), out.size()), &length) == DsiPacketError::TooLong);
    CHECK(build_dsi_batch(ArrayView<const DsiPacket>(&b237, 1), false, ByteView(out.data(), out.size()), &length) == DsiPacketError::None);
  }
}

static void test_window() {
  const uint32_t rdbk[4] = {0x0c0d0e0f, 0x08090a0b, 0x04050607, 0x00010203};
  uint8_t window[16];
  dsi_read_window(rdbk, window);
  for (uint32_t i = 0; i < 16; ++i) CHECK(window[i] == i);
}

// A panel answering a read whose maximum return size is `max_return` with bytes of `memory`, as the window and count would show it.
struct Answer {
  uint8_t window[16];
  uint32_t count;
};
static Answer answer(const std::vector<uint8_t>& memory, uint32_t max_return, bool append_report = false, bool error = false) {
  std::vector<uint8_t> stream;
  if (error) {
    stream = {0x02, 0x34, 0x12, 0};
  } else if (max_return <= 2) {
    const uint8_t n = max_return >= 2 && memory.size() >= 2 ? 2 : 1;
    stream = {static_cast<uint8_t>(n == 2 ? 0x22 : 0x21), memory[0], n == 2 ? memory[1] : uint8_t{0}, 0};
  } else {
    const uint32_t n = max_return < memory.size() ? max_return : static_cast<uint32_t>(memory.size());
    stream = {0x1c, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), 0};
    stream.insert(stream.end(), memory.begin(), memory.begin() + n);
    stream.push_back(0xc1);
    stream.push_back(0xc2);
  }
  if (append_report) stream.insert(stream.end(), {0x02, 0x00, 0x01, 0});
  Answer a{};
  for (uint8_t& b : a.window) b = 0xee;
  const size_t keep = stream.size() < 16 ? stream.size() : 16;
  for (size_t i = 0; i < keep; ++i) a.window[16 - keep + i] = stream[stream.size() - keep + i];
  a.count = static_cast<uint32_t>(stream.size());
  return a;
}

// Runs a whole read; false when it failed or took too many passes.
static bool run_read(const std::vector<uint8_t>& memory, uint32_t wanted, bool with_count, bool append, std::vector<uint8_t>* got, uint32_t* passes = nullptr) {
  got->assign(wanted, 0);
  DsiReadAssembler a(ByteView(got->data(), got->size()));
  uint32_t n = 0;
  while (!a.done()) {
    if (++n > wanted + 4) return false;
    const uint32_t max_return = a.next_max_return();
    const Answer ans = answer(memory, max_return, append);
    if (a.take(ans.window, with_count ? ans.count : 0) != DsiReadError::None) return false;
  }
  got->resize(a.received());
  if (passes) *passes = n;
  return true;
}

static void test_reads() {
  std::vector<uint8_t> memory(300);
  for (uint32_t i = 0; i < memory.size(); ++i) memory[i] = static_cast<uint8_t>(i * 7 + 3);
  std::vector<uint8_t> got;
  for (const bool with_count : {true, false}) {
    for (const uint32_t wanted : {1u, 2u, 3u, 9u, 10u, 11u, 24u, 25u, 38u, 100u, 255u}) {
      uint32_t passes = 0;
      CHECK(run_read(memory, wanted, with_count, false, &got, &passes));
      CHECK(got.size() == wanted && std::vector<uint8_t>(memory.begin(), memory.begin() + wanted) == got);
      // 10 bytes first, then 14 per pass.
      const uint32_t expect = wanted <= 10 ? 1 : 1 + (wanted - 10 + 13) / 14;
      CHECK(passes == expect);
    }
  }
  {  // The max return sizes of the passes.
    std::vector<uint8_t> rx(30);
    DsiReadAssembler a(ByteView(rx.data(), rx.size()));
    CHECK(a.next_max_return() == 10);
    Answer ans = answer(memory, 10);
    CHECK(a.take(ans.window, ans.count) == DsiReadError::None && a.received() == 10);
    CHECK(a.next_max_return() == 24);
    ans = answer(memory, 24);
    CHECK(a.take(ans.window, ans.count) == DsiReadError::None && a.received() == 24);
    CHECK(a.next_max_return() == 30);
    ans = answer(memory, 30);
    CHECK(a.take(ans.window, ans.count) == DsiReadError::None && a.done() && a.received() == 30);
    CHECK(a.take(ans.window, ans.count) == DsiReadError::BadResponse);   // nothing more to take
  }
  {  // The panel has fewer bytes than asked: the long answer's word count says so.
    const std::vector<uint8_t> small(memory.begin(), memory.begin() + 5);
    CHECK(run_read(small, 20, true, false, &got) && got.size() == 5 && std::vector<uint8_t>(small.begin(), small.end()) == got);
    // A short answer to a long read: one or two bytes.
    std::vector<uint8_t> rx(8);
    DsiReadAssembler a(ByteView(rx.data(), rx.size()));
    (void)a.next_max_return();
    const Answer two = answer(memory, 2);
    CHECK(a.take(two.window, two.count) == DsiReadError::None && a.done() && a.received() == 2 && rx[0] == memory[0] && rx[1] == memory[1]);
  }
  {  // An acknowledge-and-error answer.
    std::vector<uint8_t> rx(4);
    DsiReadAssembler a(ByteView(rx.data(), rx.size()));
    (void)a.next_max_return();
    const Answer e = answer(memory, 4, false, true);
    CHECK(a.take(e.window, e.count) == DsiReadError::AckError && a.error_report() == 0x1234 && a.done());
  }
  {  // A report appended to good answers (downstream): kept, and the passes shrink so no byte is lost.
    for (const uint32_t wanted : {2u, 8u, 10u, 11u, 30u, 64u}) {
      got.clear();
      std::vector<uint8_t> rx(wanted);
      DsiReadAssembler a(ByteView(rx.data(), rx.size()));
      bool ok = true;
      for (uint32_t pass = 0; !a.done() && ok; ++pass) {
        ok = pass < wanted + 4;
        const Answer ans = answer(memory, a.next_max_return(), true);
        ok = ok && a.take(ans.window, ans.count) == DsiReadError::None;
      }
      CHECK(ok && a.received() == wanted && a.error_report() == 0x0100);
      CHECK(std::vector<uint8_t>(memory.begin(), memory.begin() + wanted) == rx);
    }
  }
}

static void test_damaged_answers() {
  std::vector<uint8_t> memory(64);
  for (uint32_t i = 0; i < memory.size(); ++i) memory[i] = static_cast<uint8_t>(0xa0 + i);
  // Every count (truncated or too long) and every single-bit flip of the window, for the first and a later pass of a long read and
  // for a short read: never out of bounds, never more bytes than asked.
  for (const uint32_t wanted : {2u, 10u, 30u}) {
    for (const uint32_t prefix_passes : {0u, 1u}) {
      if (wanted <= 10 && prefix_passes == 1) continue;
      for (uint32_t variant = 0; variant < 256 + 128; ++variant) {
        std::vector<uint8_t> rx(wanted, 0);
        DsiReadAssembler a(ByteView(rx.data(), rx.size()));
        for (uint32_t p = 0; p < prefix_passes; ++p) {
          const Answer ok = answer(memory, a.next_max_return());
          CHECK(a.take(ok.window, ok.count) == DsiReadError::None);
        }
        Answer ans = answer(memory, a.next_max_return());
        if (variant < 256) ans.count = variant;                              // every count 0 .. 255
        else ans.window[(variant - 256) / 8] ^= 1u << ((variant - 256) % 8);   // every bit of the window
        const DsiReadError e = a.take(ans.window, ans.count);
        CHECK(a.received() <= wanted);
        CHECK(e == DsiReadError::None || e == DsiReadError::BadResponse || e == DsiReadError::AckError);
      }
    }
  }
}

int main() {
  test_packets();
  test_window();
  test_reads();
  test_damaged_answers();
  if (g_failed != 0) {
    printf("QcomDisplayDsiPacketTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPacketTest: all passed\n");
  return 0;
}
