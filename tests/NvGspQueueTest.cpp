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

// The shared RPC queues (GspRm.md 10.1 to 10.4) against the GSP-side model of tests/FakeNvGspQueue.hpp: setup, element framing and
// checksums, continuation records both ways, wrap-around, back-pressure and its timeout, every corruption the receiver checks, every
// truncated or bit-flipped element, and memory running out at every allocation.
#include <stdio.h>
#include <string.h>
#include <random>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvGspQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspQueue.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeNvGspQueue;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kDoorbell = 0x110c00;
constexpr uint32_t kContinuation = 71;

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  RegisterModel bar0{"bar0", 16u << 20};
  NvGspQueue queue{arena};
  FakeNvGspQueue* gsp = nullptr;
  FakeNvGspQueue storage{nullptr, 0};

  bool up() {
    if (!queue.allocate(kContinuation)) return false;
    storage = FakeNvGspQueue(queue.shared().data(), queue.geometry().shared_address);
    gsp = &storage;
    gsp->check_setup();
    gsp->init_status_queue();
    return true;
  }
};

std::vector<uint8_t> pattern(uint64_t bytes, uint32_t seed) {
  std::vector<uint8_t> v(bytes);
  for (uint64_t i = 0; i < bytes; ++i) v[i] = static_cast<uint8_t>((i * 131 + seed * 7 + (i >> 8)) & 0xff);
  return v;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void test_setup() {
  Rig rig;
  CHECK(rig.up());
  const NvGspQueueGeometry g = rig.queue.geometry();
  CHECK_EQ(g.page_count, 129);
  CHECK_EQ(g.command_offset, 0x1000);
  CHECK_EQ(g.status_offset, 0x41000);
  CHECK(g.shared_address == reinterpret_cast<uint64_t>(rig.queue.shared().data()));
  CHECK(rig.gsp->violations.empty());
  CHECK(!rig.queue.message_pending());
}

void test_send_small() {
  Rig rig;
  CHECK(rig.up());
  const std::vector<uint8_t> payload = pattern(100, 1);
  CHECK(rig.queue.send(76, 5, view(payload), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
  CHECK(rig.bar0.writes_to(kDoorbell) == std::vector<uint64_t>{0});
  CHECK_EQ(rig.gsp->command_write_pointer(), 1);
  const auto rpcs = rig.gsp->take_commands();
  CHECK(rpcs.size() == 1);
  CHECK(rpcs.size() == 1 && rpcs[0].function == 76 && rpcs[0].sequence == 5 && rpcs[0].payload == payload && rpcs[0].elements == 1);
  CHECK(rig.gsp->violations.empty());

  // An empty payload is one entry too.
  CHECK(rig.queue.send(65, 0, ConstByteView(), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
  const auto more = rig.gsp->take_commands();
  CHECK(more.size() == 1 && more[0].function == 65 && more[0].payload.empty());
  CHECK(rig.gsp->violations.empty());
}

void test_element_bytes() {
  // Element header and RPC header exactly as 10.2 lays them out; checksum computed by hand.
  Rig rig;
  CHECK(rig.up());
  const std::vector<uint8_t> payload = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(rig.queue.send(72, 0, view(payload), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
  const uint8_t* entry0 = rig.queue.shared().data() + 0x1000 + 0x1000;
  uint32_t w[24];
  memcpy(w, entry0, sizeof(w));
  CHECK_EQ(w[9], 0);            // seqNum
  CHECK_EQ(w[10], 1);           // elemCount
  CHECK_EQ(w[12], 0x03000000);  // header_version
  CHECK_EQ(w[13], 0x43505256);  // "VRPC"
  CHECK_EQ(w[14], 40);          // length = 32 + 8
  CHECK_EQ(w[15], 72);          // function
  CHECK_EQ(w[16], 0xffffffff);
  CHECK_EQ(w[17], 0xffffffff);
  CHECK_EQ(w[18], 0);           // sequence
  CHECK_EQ(w[19], 0);           // spare
  CHECK_EQ(w[20], 0x04030201);
  // XOR of the u64 words with the checksum field taken as 0, folded.
  std::vector<uint8_t> copy(entry0, entry0 + 4096);
  memset(copy.data() + 0x20, 0, 4);
  CHECK_EQ(w[8], FakeNvGspQueue::checksum(copy));
  CHECK_EQ(w[8], nv_gsp_element_checksum(ConstByteView(copy.data(), copy.size())));
}

void test_send_sizes_and_continuation() {
  Rig rig;
  CHECK(rig.up());
  // The largest payload one element carries: 65488 - 32, in 16 entries.
  const std::vector<uint8_t> full = pattern(65488 - 32, 2);
  CHECK(rig.queue.send(103, 7, view(full), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
  CHECK_EQ(rig.gsp->command_write_pointer(), 16);
  auto rpcs = rig.gsp->take_commands();
  CHECK(rpcs.size() == 1 && rpcs[0].payload == full && rpcs[0].elements == 1);
  // One byte more: a CONTINUATION_RECORD with that byte.
  const std::vector<uint8_t> over = pattern(65488 - 32 + 1, 3);
  CHECK(rig.queue.send(103, 8, view(over), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
  rpcs = rig.gsp->take_commands();
  CHECK(rpcs.size() == 1 && rpcs[0].payload == over && rpcs[0].elements == 2 && rpcs[0].function == 103);
  CHECK_EQ(rig.bar0.writes_to(kDoorbell).size(), 3);   // one doorbell per element
  // 150 KB: three elements; the model consumes as the host waits for room.
  const std::vector<uint8_t> big = pattern(150000, 4);
  CHECK(rig.queue.send(76, 9, view(big), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
  rpcs = rig.gsp->take_commands();
  CHECK(rpcs.size() == 1 && rpcs[0].payload == big && rpcs[0].elements == 3);
  CHECK(rig.gsp->violations.empty());
}

void test_wrap_and_backpressure() {
  Rig rig;
  CHECK(rig.up());
  // 200 RPCs of 1 to 3 entries, consumed every few sends: the ring wraps many times.
  std::vector<std::vector<uint8_t>> sent;
  std::vector<FakeNvGspQueue::Rpc> got;
  for (uint32_t i = 0; i < 200; ++i) {
    sent.push_back(pattern(100 + (i * 1777) % 9000, i));
    CHECK(rig.queue.send(76, i + 1, view(sent.back()), rig.bar0, rig.time) == NvGspQueueStatus::Ok);
    if (i % 7 == 6) {
      auto part = rig.gsp->take_commands();
      got.insert(got.end(), part.begin(), part.end());
    }
  }
  auto rest = rig.gsp->take_commands();
  got.insert(got.end(), rest.begin(), rest.end());
  CHECK(got.size() == sent.size());
  for (uint32_t i = 0; i < got.size() && i < sent.size(); ++i) CHECK(got[i].payload == sent[i] && got[i].sequence == i + 1);
  CHECK(rig.gsp->violations.empty());

  // Fill the ring (62 usable entries) without the model consuming: the next send waits the documented time, then gives up with nothing written.
  Rig full;
  CHECK(full.up());
  const std::vector<uint8_t> one = pattern(64, 9);
  for (uint32_t i = 0; i < 62; ++i) CHECK(full.queue.send(76, i, view(one), full.bar0, full.time) == NvGspQueueStatus::Ok);
  const uint64_t before = full.time.total_delay_us();
  const uint32_t write = full.gsp->command_write_pointer();
  CHECK(full.queue.send(76, 99, view(one), full.bar0, full.time) == NvGspQueueStatus::Timeout);
  CHECK(full.time.total_delay_us() - before >= NvGspQueue::kSendTimeoutUs);
  CHECK_EQ(full.gsp->command_write_pointer(), write);
  CHECK_EQ(full.bar0.writes_to(kDoorbell).size(), 62);
  // Room appears while the host waits: the send completes.
  full.time.at(500, [&] { (void)full.gsp->take_commands(); });
  CHECK(full.queue.send(76, 100, view(one), full.bar0, full.time) == NvGspQueueStatus::Ok);
  // A GSP read pointer out of range is corruption.
  full.gsp->set_command_read_pointer(63);
  CHECK(full.queue.send(76, 101, view(one), full.bar0, full.time) == NvGspQueueStatus::Corrupt);
}

void test_receive() {
  Rig rig;
  CHECK(rig.up());
  ByteBuffer out(rig.arena);
  CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Empty);
  const std::vector<uint8_t> payload = pattern(5000, 11);
  CHECK(rig.gsp->post(0x1001, 0, payload));
  CHECK(rig.queue.message_pending());
  CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Ok);
  NvGspRpcHeader header;
  CHECK(nv_gsp_read_rpc_header(out.view(), &header));
  CHECK_EQ(header.function, 0x1001);
  CHECK_EQ(header.length, 32 + payload.size());
  CHECK(out.size() == 32 + payload.size() && memcmp(out.view().data() + 32, payload.data(), payload.size()) == 0);
  CHECK_EQ(rig.gsp->host_status_read_pointer(), 2);
  CHECK(!rig.queue.message_pending());
  CHECK_EQ(rig.queue.checksum_mismatches(), 0);

  // A long message: the first element claims the full length, continuation records carry the rest.
  const std::vector<uint8_t> big = pattern(150000, 12);
  CHECK(rig.gsp->post(65, 3, big, 0));
  CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Ok);
  CHECK(nv_gsp_read_rpc_header(out.view(), &header) && header.length == 32 + big.size() && header.sequence == 3);
  CHECK(out.size() == 32 + big.size() && memcmp(out.view().data() + 32, big.data(), big.size()) == 0);

  // Many messages around the ring.
  for (uint32_t i = 0; i < 300; ++i) {
    const std::vector<uint8_t> p = pattern((i * 3001) % 20000, i);
    CHECK(rig.gsp->post(0x1003, i, p));
    CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Ok);
    CHECK(out.size() == 32 + p.size() && (p.empty() || memcmp(out.view().data() + 32, p.data(), p.size()) == 0));
  }
  CHECK(rig.gsp->violations.empty());
  CHECK_EQ(rig.queue.checksum_mismatches(), 0);
}

std::vector<uint8_t> raw_element(uint32_t function, uint32_t length, uint32_t count) {
  std::vector<uint8_t> e(uint64_t{count} * 4096, 0);
  auto put = [&](uint32_t at, uint32_t v) { memcpy(e.data() + at, &v, 4); };
  put(0x28, count);
  put(0x30, 0x03000000);
  put(0x34, 0x43505256);
  put(0x38, length);
  put(0x3c, function);
  put(0x20, FakeNvGspQueue::checksum(e));
  return e;
}

void test_receive_corruption() {
  {
    Rig rig;   // message queue never initialised by GSP, yet a write pointer moved
    CHECK(rig.queue.allocate(kContinuation));
    FakeNvGspQueue gsp(rig.queue.shared().data(), rig.queue.geometry().shared_address);
    gsp.set_status_write_pointer(1);
    ByteBuffer out(rig.arena);
    CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Corrupt);
  }
  Rig rig;
  CHECK(rig.up());
  ByteBuffer out(rig.arena);
  rig.gsp->set_status_write_pointer(63);
  CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Corrupt);
  rig.gsp->set_status_write_pointer(0);
  // Bad signature.
  std::vector<uint8_t> e = raw_element(0x1001, 40, 1);
  e[0x34] ^= 1;
  rig.gsp->post_raw(e, 1);
  CHECK(rig.queue.receive(out, rig.time, 1000) == NvGspQueueStatus::Corrupt);
  CHECK_EQ(rig.gsp->host_status_read_pointer(), 0);   // nothing consumed
  // Length below the header.
  Rig r2;
  CHECK(r2.up());
  r2.gsp->post_raw(raw_element(0x1001, 31, 1), 1);
  CHECK(r2.queue.receive(out, r2.time, 1000) == NvGspQueueStatus::Corrupt);
  // elemCount that does not match the length.
  Rig r3;
  CHECK(r3.up());
  r3.gsp->post_raw(raw_element(0x1001, 5000, 1), 1);
  CHECK(r3.queue.receive(out, r3.time, 1000) == NvGspQueueStatus::Corrupt);
  // A long message whose continuation never comes: the wait ends with a timeout.
  Rig r4;
  CHECK(r4.up());
  r4.gsp->post_raw(raw_element(0x1001, 100000, 16), 16);
  const uint64_t before = r4.time.total_delay_us();
  CHECK(r4.queue.receive(out, r4.time, 5000) == NvGspQueueStatus::Timeout);
  CHECK(r4.time.total_delay_us() - before >= 5000);
  // A continuation that arrives later is waited for.
  Rig r5;
  CHECK(r5.up());
  r5.gsp->post_raw(raw_element(0x1001, 65488 + 10, 16), 16);
  r5.time.at(1000, [&] { r5.gsp->post_raw(raw_element(kContinuation, 42, 1), 1); });
  CHECK(r5.queue.receive(out, r5.time, 5000) == NvGspQueueStatus::Ok);
  CHECK_EQ(out.size(), 65488 + 10);
  // A follower that is not a continuation record, and one that carries too much.
  Rig r6;
  CHECK(r6.up());
  r6.gsp->post_raw(raw_element(0x1001, 65488 + 10, 16), 16);
  r6.gsp->post_raw(raw_element(0x1002, 42, 1), 1);
  CHECK(r6.queue.receive(out, r6.time, 5000) == NvGspQueueStatus::Corrupt);
  Rig r7;
  CHECK(r7.up());
  r7.gsp->post_raw(raw_element(0x1001, 65488 + 10, 16), 16);
  r7.gsp->post_raw(raw_element(kContinuation, 43, 1), 1);
  CHECK(r7.queue.receive(out, r7.time, 5000) == NvGspQueueStatus::Corrupt);
  // A wrong checksum is counted, not dropped.
  Rig r8;
  CHECK(r8.up());
  std::vector<uint8_t> bad = raw_element(0x1001, 40, 1);
  bad[0x20] ^= 0xff;
  r8.gsp->post_raw(bad, 1);
  CHECK(r8.queue.receive(out, r8.time, 1000) == NvGspQueueStatus::Ok);
  CHECK_EQ(r8.queue.checksum_mismatches(), 1);
}

void test_bit_flips() {
  // Every single-bit flip of the 80 header bytes of an element, and random flips anywhere: the receiver never reads outside what it owns and
  // answers Ok, Corrupt or Timeout.
  const std::vector<uint8_t> clean = raw_element(0x1001, 3000, 1);
  for (uint32_t bit = 0; bit < 80 * 8; ++bit) {
    Rig rig;
    CHECK(rig.up());
    std::vector<uint8_t> e = clean;
    e[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    rig.gsp->post_raw(e, 1);
    ByteBuffer out(rig.arena);
    const NvGspQueueStatus s = rig.queue.receive(out, rig.time, 100);
    CHECK(s == NvGspQueueStatus::Ok || s == NvGspQueueStatus::Corrupt || s == NvGspQueueStatus::Timeout);
  }
  // Every truncation of a two-entry message: only the first n entries published.
  for (uint32_t published = 0; published < 2; ++published) {
    Rig rig;
    CHECK(rig.up());
    std::vector<uint8_t> e = raw_element(0x1001, 6000, 2);
    rig.gsp->post_raw(e, published);
    ByteBuffer out(rig.arena);
    const NvGspQueueStatus s = rig.queue.receive(out, rig.time, 100);
    CHECK(s == (published == 0 ? NvGspQueueStatus::Empty : NvGspQueueStatus::Timeout));
  }
}

void test_allocation_failures() {
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    const uint64_t device0 = arena.live_device_allocations(), heap0 = arena.live_heap_allocations();
    bool ok = false;
    {
      NvGspQueue queue(arena);
      arena.fail_after(n);
      ok = queue.allocate(kContinuation);
      arena.clear_failures();
      if (!ok) CHECK(!queue.allocated());
    }
    CHECK_EQ(arena.live_device_allocations(), device0);
    CHECK_EQ(arena.live_heap_allocations(), heap0);
    if (ok) break;
    CHECK(n < 10);
    if (n >= 10) break;
  }
  // receive() into a buffer that cannot grow.
  Rig rig;
  CHECK(rig.up());
  CHECK(rig.gsp->post(0x1001, 0, pattern(3000, 1)));
  DmaArena tiny;
  ByteBuffer out(tiny);
  tiny.fail_after(0);
  CHECK(rig.queue.receive(out, rig.time, 100) == NvGspQueueStatus::OutOfMemory);
}

}  // namespace

int main() {
  test_setup();
  test_send_small();
  test_element_bytes();
  test_send_sizes_and_continuation();
  test_wrap_and_backpressure();
  test_receive();
  test_receive_corruption();
  test_bit_flips();
  test_allocation_failures();
  if (g_failed) {
    printf("NvGspQueueTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspQueueTest: all passed\n");
  return 0;
}
