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

// The HFI shared memory of the Adreno GMU unit (AdrenoGmu/AdrenoGmuHfi): the queue table of section 9.2, the message header of 10.1, and the
// circular queues of 10.2 (padding, wrap, full and dropped, empty and rx request, corrupt indices and sizes), with a producer and a consumer
// thread on one queue as the GMU and the host are.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfi.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using Q = AdrenoGmuHfiQueues;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGmuAddress = 0x60000000;

struct Shared {
  std::vector<uint32_t> words = std::vector<uint32_t>(Q::kBufferBytes / 4 + 4, 0x55555555);
  ByteView bytes() { return words_as_writable_bytes(ArrayView<uint32_t>(words.data(), words.size())); }
  uint32_t& header(Q::Queue q, Q::HeaderField f) { return words[Q::kTableHeaderDwords + q * Q::kQueueHeaderDwords + f]; }
  uint32_t& data(Q::Queue q, uint32_t index) { return words[0x400 * (q + 1) + index]; }
};

void test_header() {
  const uint32_t h = HfiHeader::make(0x82, 5, HfiHeader::kTypeAck, 0x123);
  CHECK(h == (0x82u | (5u << 8) | (1u << 16) | (0x123u << 20)));
  CHECK(HfiHeader::id(h) == 0x82 && HfiHeader::dwords(h) == 5 && HfiHeader::type(h) == 1 && HfiHeader::sequence(h) == 0x123);
  CHECK(HfiHeader::next_sequence(0) == 1 && HfiHeader::next_sequence(0xffd) == 0xffe && HfiHeader::next_sequence(0xffe) == 0);
  CHECK(HfiHeader::make(0x1ff, 0x1ff, 0x1f, 0x1fff) == 0xffffffffu);   // fields are masked, not spilled
}

void test_init() {
  Shared shared;
  Q queues;
  CHECK(!queues.ready());
  CHECK(queues.init(shared.bytes(), kGmuAddress, HfiVersion::V2) && queues.ready());
  // Table header (section 9.2).
  const uint32_t table[6] = {0, 168, 6, 12, 3, 3};
  for (uint32_t i = 0; i < 6; ++i) CHECK(shared.words[i] == table[i] && queues.table_word(i) == table[i]);
  CHECK(queues.table_word(6) == 0);
  for (uint32_t q = 0; q < 3; ++q) {
    const Q::Queue queue = static_cast<Q::Queue>(q);
    const uint32_t expected[12] = {1, kGmuAddress + 0x1000 * (q + 1), (10u << 8) | q, 1024, 0, 0, 1, 1, 1, 0, 0, 0};
    for (uint32_t f = 0; f < 12; ++f) CHECK(shared.header(queue, static_cast<Q::HeaderField>(f)) == expected[f]);
    CHECK(queues.field(queue, Q::kAddress) == expected[1]);
  }
  // The rest of the first page is cleared; queue data is left alone; nothing past 16 KiB is touched.
  CHECK(shared.words[6 + 36] == 0 && shared.words[0x3ff] == 0 && shared.data(Q::kCommand, 0) == 0x55555555);
  CHECK(shared.words[Q::kBufferBytes / 4] == 0x55555555);
  // Legacy ids.
  Shared legacy;
  Q v1;
  CHECK(v1.init(legacy.bytes(), kGmuAddress, HfiVersion::V1));
  CHECK(legacy.header(Q::kCommand, Q::kType) == ((10u << 8) | 0) && legacy.header(Q::kResponse, Q::kType) == ((10u << 8) | 4) &&
        legacy.header(Q::kDebug, Q::kType) == ((10u << 8) | 5));
  CHECK(v1.queue_id(Q::kDebug) == 5 && queues.queue_id(Q::kDebug) == 2);
  // Refused: too small, misaligned, GMU address that wraps or is not word aligned.
  Q bad;
  CHECK(!bad.init(shared.bytes().first(Q::kBufferBytes - 4), kGmuAddress, HfiVersion::V2) && !bad.ready());
  CHECK(!bad.init(shared.bytes().subview(2, Q::kBufferBytes), kGmuAddress, HfiVersion::V2));
  CHECK(!bad.init(shared.bytes(), 0xffffe000u, HfiVersion::V2));
  CHECK(!bad.init(shared.bytes(), kGmuAddress + 2, HfiVersion::V2));
  // Not ready: every operation refuses.
  const uint32_t msg[1] = {HfiHeader::make(1, 1, 0, 1)};
  uint32_t out[4], n = 7;
  CHECK(bad.write(Q::kCommand, ArrayView<const uint32_t>(msg)) == Q::Status::NotReady);
  CHECK(bad.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::NotReady && n == 0);
  CHECK(bad.field(Q::kCommand, Q::kSize) == 0);
  bad.reset_indices();
}

void test_write_and_padding() {
  Shared shared;
  Q queues;
  CHECK(queues.init(shared.bytes(), kGmuAddress, HfiVersion::V2));
  const uint32_t msg[3] = {HfiHeader::make(0x82, 3, 0, 1), 0xaaaa, 0xbbbb};
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(msg)) == Q::Status::Ok);
  CHECK(shared.data(Q::kCommand, 0) == msg[0] && shared.data(Q::kCommand, 2) == 0xbbbb && shared.data(Q::kCommand, 3) == Q::kPadding);
  CHECK(shared.header(Q::kCommand, Q::kWriteIndex) == 4 && shared.header(Q::kCommand, Q::kReadIndex) == 0);
  // A message of a whole multiple of 4 is not padded.
  const uint32_t four[4] = {HfiHeader::make(0x83, 4, 0, 2), 1, 2, 3};
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(four)) == Q::Status::Ok && shared.header(Q::kCommand, Q::kWriteIndex) == 8);
  // Legacy: no padding.
  Shared legacy;
  Q v1;
  CHECK(v1.init(legacy.bytes(), kGmuAddress, HfiVersion::V1));
  CHECK(v1.write(Q::kCommand, ArrayView<const uint32_t>(msg)) == Q::Status::Ok && legacy.header(Q::kCommand, Q::kWriteIndex) == 3);
  CHECK(legacy.data(Q::kCommand, 3) == 0x55555555);
  // Too long for the header's size field, or empty.
  std::vector<uint32_t> huge(256, 0);
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(huge.data(), huge.size())) == Q::Status::TooLarge);
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>()) == Q::Status::TooLarge);
}

void test_full_and_dropped() {
  Shared shared;
  Q queues;
  CHECK(queues.init(shared.bytes(), kGmuAddress, HfiVersion::V2));
  std::vector<uint32_t> msg(64, 0x77);
  msg[0] = HfiHeader::make(0x82, 64, 0, 1);
  // 1024 dwords hold 15 messages of 64 (one slot always stays empty: free = (read - write - 1) mod size).
  for (int i = 0; i < 15; ++i) CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(msg.data(), msg.size())) == Q::Status::Ok);
  CHECK(shared.header(Q::kCommand, Q::kWriteIndex) == 960);
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(msg.data(), msg.size())) == Q::Status::Full);
  CHECK(shared.header(Q::kCommand, Q::kDropped) == 1 && shared.header(Q::kCommand, Q::kWriteIndex) == 960);
  // 63 dwords are free: a 60-dword message (64 with padding) does not fit, a 57-dword one (60) does.
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(msg.data(), 61)) == Q::Status::Full && shared.header(Q::kCommand, Q::kDropped) == 2);
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(msg.data(), 57)) == Q::Status::Ok && shared.header(Q::kCommand, Q::kWriteIndex) == 1020);
  // The GMU consumes 128 dwords; the next message wraps around the end.
  shared.header(Q::kCommand, Q::kReadIndex) = 128;
  const uint32_t wrap[6] = {HfiHeader::make(0x84, 6, 0, 3), 1, 2, 3, 4, 5};
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(wrap)) == Q::Status::Ok);
  CHECK(shared.data(Q::kCommand, 1020) == wrap[0] && shared.data(Q::kCommand, 1023) == 3 && shared.data(Q::kCommand, 0) == 4 &&
        shared.data(Q::kCommand, 1) == 5 && shared.data(Q::kCommand, 2) == Q::kPadding && shared.data(Q::kCommand, 3) == Q::kPadding);
  CHECK(shared.header(Q::kCommand, Q::kWriteIndex) == 4);
}

void test_read() {
  Shared shared;
  Q queues;
  CHECK(queues.init(shared.bytes(), kGmuAddress, HfiVersion::V2));
  uint32_t out[16], n = 0;
  // Empty: the rx request goes back to 1.
  shared.header(Q::kResponse, Q::kRxRequest) = 0;
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Empty && n == 0);
  CHECK(shared.header(Q::kResponse, Q::kRxRequest) == 1);
  // The GMU writes a 5-dword ack at 1022 (wrapping), padded to 8.
  shared.header(Q::kResponse, Q::kReadIndex) = 1020;
  shared.header(Q::kResponse, Q::kWriteIndex) = 1020;
  const uint32_t ack[5] = {HfiHeader::make(0x82, 5, 1, 7), 0x10, 0x20, 0x30, 0x40};
  for (uint32_t i = 0; i < 5; ++i) shared.data(Q::kResponse, (1020 + i) & 1023) = ack[i];
  shared.header(Q::kResponse, Q::kWriteIndex) = 4;
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Ok && n == 5);
  for (uint32_t i = 0; i < 5; ++i) CHECK(out[i] == ack[i]);
  CHECK(shared.header(Q::kResponse, Q::kReadIndex) == 4);   // 1025 rounded up to 1028, mod 1024
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Empty);
  // Legacy: no rounding.
  Shared legacy;
  Q v1;
  CHECK(v1.init(legacy.bytes(), kGmuAddress, HfiVersion::V1));
  for (uint32_t i = 0; i < 5; ++i) legacy.data(Q::kResponse, i) = ack[i];
  legacy.header(Q::kResponse, Q::kWriteIndex) = 5;
  CHECK(v1.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Ok && n == 5 && legacy.header(Q::kResponse, Q::kReadIndex) == 5);
}

void test_corruption() {
  Shared shared;
  Q queues;
  CHECK(queues.init(shared.bytes(), kGmuAddress, HfiVersion::V2));
  uint32_t out[4], n = 0;
  // An index out of range.
  shared.header(Q::kResponse, Q::kWriteIndex) = 1024;
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Corrupt);
  shared.header(Q::kCommand, Q::kReadIndex) = 0xffffffffu;
  const uint32_t msg[1] = {HfiHeader::make(1, 1, 0, 1)};
  CHECK(queues.write(Q::kCommand, ArrayView<const uint32_t>(msg)) == Q::Status::Corrupt);
  // A message size of zero, or larger than what was written.
  shared.header(Q::kResponse, Q::kWriteIndex) = 4;
  shared.data(Q::kResponse, 0) = HfiHeader::make(1, 0, 1, 1);
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Corrupt);
  shared.data(Q::kResponse, 0) = HfiHeader::make(1, 5, 1, 1);
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Corrupt);
  // Larger than the reader's buffer: reported, the read index stays.
  shared.data(Q::kResponse, 0) = HfiHeader::make(1, 4, 1, 1);
  uint32_t small[3];
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(small), &n) == Q::Status::TooLarge && n == 0);
  CHECK(shared.header(Q::kResponse, Q::kReadIndex) == 0);
  CHECK(queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n) == Q::Status::Ok && n == 4);
  // Reset: every index back to 0.
  queues.reset_indices();
  for (uint32_t q = 0; q < 3; ++q) {
    CHECK(shared.header(static_cast<Q::Queue>(q), Q::kReadIndex) == 0 && shared.header(static_cast<Q::Queue>(q), Q::kWriteIndex) == 0);
  }
}

// One thread plays the GMU writing the response queue, the other the host reading it: every message arrives once, whole and in order.
void test_producer_consumer() {
  Shared shared;
  Q queues;
  CHECK(queues.init(shared.bytes(), kGmuAddress, HfiVersion::V2));
  constexpr uint32_t kMessages = 20000;
  std::atomic<bool> stop{false};
  std::thread producer([&] {
    for (uint32_t i = 0; i < kMessages && !stop.load();) {
      const uint32_t length = 1 + i % 13;
      uint32_t msg[13];
      msg[0] = HfiHeader::make(0x82, length, 1, i & 0xfff);
      for (uint32_t w = 1; w < length; ++w) msg[w] = i * 31 + w;
      const Q::Status status = queues.write(Q::kResponse, ArrayView<const uint32_t>(msg, length));
      if (status == Q::Status::Ok) {
        ++i;
      } else if (status != Q::Status::Full) {
        CHECK(false);
        return;
      } else {
        std::this_thread::yield();
      }
    }
  });
  uint32_t expected = 0;
  uint32_t out[16], n = 0;
  while (expected < kMessages) {
    const Q::Status status = queues.read(Q::kResponse, ArrayView<uint32_t>(out), &n);
    if (status == Q::Status::Empty) {
      std::this_thread::yield();
      continue;
    }
    if (status != Q::Status::Ok) {
      CHECK(false);
      stop = true;
      break;
    }
    const uint32_t length = 1 + expected % 13;
    bool whole = n == length && HfiHeader::sequence(out[0]) == (expected & 0xfff);
    for (uint32_t w = 1; w < n && whole; ++w) whole = out[w] == expected * 31 + w;
    CHECK(whole);
    if (!whole) {
      stop = true;
      break;
    }
    ++expected;
  }
  producer.join();
  CHECK(expected == kMessages);
  CHECK(queues.field(Q::kResponse, Q::kReadIndex) == queues.field(Q::kResponse, Q::kWriteIndex));
}

}  // namespace

int main() {
  test_header();
  test_init();
  test_write_and_padding();
  test_full_and_dropped();
  test_read();
  test_corruption();
  test_producer_consumer();
  if (g_failed) {
    printf("AdrenoGmuHfiTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoGmuHfiTest: all passed\n");
  return 0;
}
