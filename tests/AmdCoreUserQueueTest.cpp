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

// Host test of the user-queue kernel side (AmdgpuCore.md 10.11, Uapi.md): the 72-byte request decoded field by field at the offsets of
// the Uapi table (and refused when short), every rule of the CREATE and FREE checks with its errno, the per-IP MQD input sizes and
// ranges against a model VM, the doorbell bound, the doorbell table (collisions, tombstones, full, lock-free lookups while another thread
// inserts and erases) and the fences and hang watchdog.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserQueue.hpp"

using namespace hardware::amd_core;
using namespace hardware::amd_core::userq;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put(std::vector<uint8_t>& b, size_t at, uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

UserqIn good_create(uint32_t ip) {
  UserqIn in;
  in.op = kOpCreate;
  in.ip_type = ip;
  in.doorbell_handle = 5;
  in.doorbell_offset = 0x8D;
  in.queue_va = 0x10'0000;
  in.queue_size = 0x10000;
  in.rptr_va = 0x20'0000;
  in.wptr_va = 0x20'0008;
  in.mqd = 0x7000;
  in.mqd_size = userq_mqd_bytes(ip);
  return in;
}

void test_decode() {
  // Offsets typed from the Uapi table.
  std::vector<uint8_t> b(72, 0);
  put(b, 0x00, 1, 4);
  put(b, 0x04, 0x11, 4);
  put(b, 0x08, 2, 4);
  put(b, 0x0C, 0x33, 4);
  put(b, 0x10, 0x44, 4);
  put(b, 0x14, 0x6, 4);
  put(b, 0x18, 0x1122334455667788ull, 8);
  put(b, 0x20, 0x8000, 8);
  put(b, 0x28, 0xA0, 8);
  put(b, 0x30, 0xB0, 8);
  put(b, 0x38, 0xC0, 8);
  put(b, 0x40, 8, 8);
  UserqIn in;
  CHECK(decode_userq_in(ConstByteView(b.data(), b.size()), in));
  CHECK(in.op == 1 && in.queue_id == 0x11 && in.ip_type == 2 && in.doorbell_handle == 0x33 && in.doorbell_offset == 0x44 && in.flags == 6);
  CHECK(in.queue_va == 0x1122334455667788ull && in.queue_size == 0x8000 && in.rptr_va == 0xA0 && in.wptr_va == 0xB0 && in.mqd == 0xC0 &&
        in.mqd_size == 8);
  // Truncated: every shorter length is refused and leaves the output alone.
  for (size_t n = 0; n < 72; ++n) {
    UserqIn untouched;
    untouched.op = 99;
    CHECK(!decode_userq_in(ConstByteView(b.data(), n), untouched) && untouched.op == 99);
  }
  uint8_t out[8];
  memset(out, 0xEE, sizeof(out));
  CHECK(encode_userq_out(0x01020304, ByteView(out, 8)) && out[0] == 4 && out[3] == 1 && out[4] == 0 && out[7] == 0);
  CHECK(!encode_userq_out(1, ByteView(out, 7)));
}

void test_request() {
  for (uint32_t ip : {kIpGfx, kIpCompute, kIpDma}) CHECK(userq_check_request(good_create(ip), false, false) == 0);
  UserqIn in = good_create(kIpGfx);
  in.flags = 1u << 3;
  CHECK(userq_check_request(in, true, true) == kEinval);
  in = good_create(4);   // VCE
  CHECK(userq_check_request(in, true, true) == kEinval);
  // SECURE: GFX and compute always; SDMA only with TMZ.
  in = good_create(kIpCompute);
  in.flags = kFlagSecure;
  CHECK(userq_check_request(in, false, false) == 0);
  in = good_create(kIpDma);
  in.flags = kFlagSecure;
  CHECK(userq_check_request(in, false, false) == kEinval && userq_check_request(in, true, false) == 0);
  // Queue address and size.
  in = good_create(kIpGfx);
  in.queue_va = 0;
  CHECK(userq_check_request(in, false, false) == kEinval);
  in.queue_va = kInvalidOffset;
  CHECK(userq_check_request(in, false, false) == kEinval);
  in = good_create(kIpGfx);
  for (uint64_t size : {0ull, 0x3000ull, 0x2000ull - 1, 2048ull}) {
    in.queue_size = size;
    CHECK(userq_check_request(in, false, false) == kEinval);
  }
  in.queue_size = 4096;
  CHECK(userq_check_request(in, false, false) == 0);
  in.queue_size = 1ull << 63;
  CHECK(userq_check_request(in, false, false) == 0);
  // Pointers: non-zero and 8-byte aligned.
  in = good_create(kIpGfx);
  in.rptr_va = 0;
  CHECK(userq_check_request(in, false, false) == kEinval);
  in = good_create(kIpGfx);
  in.wptr_va = 0x20'0004;
  CHECK(userq_check_request(in, false, false) == kEinval);
  // High priority: only with permission, and after the argument checks.
  in = good_create(kIpGfx);
  in.flags = kPriorityHigh;
  CHECK(userq_check_request(in, false, false) == kEacces && userq_check_request(in, false, true) == 0);
  in.flags = kPriorityNormalHigh;
  CHECK(userq_check_request(in, false, false) == 0);
  in.flags = kPriorityHigh;
  in.queue_size = 3;
  CHECK(userq_check_request(in, false, false) == kEinval);
  // FREE: every other input zero.
  UserqIn free_in;
  free_in.op = kOpFree;
  free_in.queue_id = 7;
  CHECK(userq_check_request(free_in, false, false) == 0);
  free_in.mqd_size = 1;
  CHECK(userq_check_request(free_in, false, false) == kEinval);
  free_in.mqd_size = 0;
  free_in.doorbell_handle = 1;
  CHECK(userq_check_request(free_in, false, false) == kEinval);
  free_in.doorbell_handle = 0;
  free_in.flags = kPriorityHigh;
  CHECK(userq_check_request(free_in, false, false) == kEinval);
  UserqIn bad_op;
  bad_op.op = 3;
  CHECK(userq_check_request(bad_op, true, true) == kEinval);
  bad_op.op = 0;
  CHECK(userq_check_request(bad_op, true, true) == kEinval);
}

void test_doorbell_and_mqd() {
  CHECK(userq_check_doorbell(0, 8) == 0 && userq_check_doorbell(1, 8) == kEinval);
  CHECK(userq_check_doorbell(511, 4096) == 0 && userq_check_doorbell(512, 4096) == kEinval);
  CHECK(userq_check_doorbell(0xFFFF'FFFFu, ~0ull) == 0 && userq_check_doorbell(0, 0) == kEinval);

  uint8_t bytes[16];
  for (int i = 0; i < 16; ++i) bytes[i] = static_cast<uint8_t>(0x10 + i);
  UserqMqdInput m;
  CHECK(userq_read_mqd(kIpGfx, 0x7000, 16, ConstByteView(bytes, 16), m) == 0);
  CHECK(m.shadow_va == 0x1716151413121110ull && m.csa_va == 0x1F1E1D1C1B1A1918ull);
  CHECK(userq_read_mqd(kIpDma, 0x7000, 8, ConstByteView(bytes, 8), m) == 0 && m.csa_va == 0x1716151413121110ull);
  CHECK(userq_read_mqd(kIpCompute, 0x7000, 8, ConstByteView(bytes, 8), m) == 0 && m.eop_va == 0x1716151413121110ull);
  CHECK(userq_read_mqd(kIpGfx, 0x7000, 8, ConstByteView(bytes, 8), m) == kEinval);     // wrong size
  CHECK(userq_read_mqd(kIpCompute, 0x7000, 16, ConstByteView(bytes, 16), m) == kEinval);
  CHECK(userq_read_mqd(kIpGfx, 0, 16, ConstByteView(bytes, 16), m) == kEinval);        // null pointer
  CHECK(userq_read_mqd(kIpDma, 0, 8, ConstByteView(bytes, 8), m) == kEinval);
  CHECK(userq_read_mqd(kIpCompute, 0, 8, ConstByteView(), m) == kEfault);              // the copy failed
  CHECK(userq_read_mqd(kIpGfx, 0x7000, 16, ConstByteView(bytes, 15), m) == kEfault);
  CHECK(userq_read_mqd(9, 0x7000, 0, ConstByteView(), m) == kEinval);
}

// A VM with a few mappings [first, last] and a 48-bit hole fold.
struct ModelVm final : IUserqAddressSpace {
  std::vector<std::pair<uint64_t, uint64_t>> maps;
  bool covered(uint64_t first, uint64_t last) override {
    for (auto& [a, b] : maps)
      if (first >= a && last <= b) return true;
    return false;
  }
  uint64_t fold(uint64_t va) const override { return va & 0x0000'FFFF'FFFF'FFFFull; }
};

void test_ranges() {
  ModelVm vm;
  vm.maps = {{0x10'0000, 0x10'FFFF}, {0x20'0000, 0x20'0FFF}, {0x30'0000, 0x30'FFFF}};
  UserqGfxShadowInfo gfx{0x4000, 0x2000};
  UserqIn in = good_create(kIpCompute);
  UserqMqdInput m;
  m.eop_va = 0x30'0000;
  CHECK(userq_check_ranges(vm, in, m, gfx) == 0);
  m.eop_va = 0x30'FFFF - 2047 + 1;   // the EOP runs one byte past the mapping
  CHECK(userq_check_ranges(vm, in, m, gfx) == kEinval);
  m.eop_va = 0xFFFF'0000'0030'0000ull;   // the sign-extended upper bits fold away
  CHECK(userq_check_ranges(vm, in, m, gfx) == 0);
  in.queue_size = 0x20000;   // ring larger than its mapping
  m.eop_va = 0x30'0000;
  CHECK(userq_check_ranges(vm, in, m, gfx) == kEinval);
  in = good_create(kIpCompute);
  in.wptr_va = 0x20'0FFC;   // the 8-byte pointer straddles the end
  CHECK(userq_check_ranges(vm, in, m, gfx) == kEinval);
  in = good_create(kIpGfx);
  m.shadow_va = 0x30'0000;
  m.csa_va = 0x30'4000;
  CHECK(userq_check_ranges(vm, in, m, gfx) == 0);
  gfx.csa_bytes = 0xC001;
  CHECK(userq_check_ranges(vm, in, m, gfx) == kEinval);
  gfx.csa_bytes = 0;   // a shadow-info query that reported nothing
  CHECK(userq_check_ranges(vm, in, m, gfx) == kEinval);
  in = good_create(kIpDma);
  m.csa_va = 0x30'FFE0;
  CHECK(userq_check_ranges(vm, in, m, gfx) == 0);
  m.csa_va = 0x30'FFE1;
  CHECK(userq_check_ranges(vm, in, m, gfx) == kEinval);
  // Wrapping ranges.
  vm.maps.push_back({0xFFFF'FFFF'FFFF'0000ull, ~0ull});
  struct NoFold final : IUserqAddressSpace {
    ModelVm* inner;
    bool covered(uint64_t a, uint64_t b) override { return inner->covered(a, b); }
    uint64_t fold(uint64_t va) const override { return va; }
  } nofold;
  nofold.inner = &vm;
  CHECK(userq_check_range(nofold, 0xFFFF'FFFF'FFFF'FF00ull, 0x100) == 0);
  CHECK(userq_check_range(nofold, 0xFFFF'FFFF'FFFF'FF00ull, 0x101) == kEinval);
  CHECK(userq_check_range(nofold, 0x10'0000, 0) == kEinval);
}

void test_table() {
  AmdCoreUserqTable t;
  CHECK(!t.find(5).has_value());
  CHECK(t.insert(5, 1) == 0 && t.insert(5, 2) == kEexist && t.find(5).value() == 1);
  CHECK(t.insert(6, 0x7FFF'FFFFu) == kEinval);
  // Many doorbells, then erase every other one and look the rest up through the tombstones.
  for (uint32_t d = 100; d < 600; ++d) CHECK(t.insert(d * 2, d) == 0);
  CHECK(t.size() == 501);
  for (uint32_t d = 100; d < 600; d += 2) CHECK(t.erase(d * 2, d));
  CHECK(!t.erase(200, 100) && !t.erase(202, 7));   // gone; wrong ID
  for (uint32_t d = 101; d < 600; d += 2) CHECK(t.find(d * 2).value_or(0) == d);
  for (uint32_t d = 100; d < 600; d += 2) CHECK(!t.find(d * 2).has_value());
  CHECK(t.size() == 251);
  // Fill to capacity (one empty slot kept), reusing tombstones.
  uint32_t added = 0;
  for (uint32_t d = 10000; d < 12000 && t.insert(d, d) == 0; ++d) ++added;
  CHECK(t.size() == 251 + added && t.size() <= AmdCoreUserqTable::kCapacity - 1 && t.size() >= AmdCoreUserqTable::kCapacity - 260);
  CHECK(t.insert(50000, 1) == kEnospc);
  CHECK(t.find(10000).value_or(0) == 10000 && !t.find(49999).has_value());
}

void test_table_threads() {
  AmdCoreUserqTable t;
  for (uint32_t d = 0; d < 64; ++d) CHECK(t.insert(d, d + 1000) == 0);
  std::atomic<bool> stop{false};
  std::atomic<int> bad{0};
  std::vector<std::thread> readers;
  for (int r = 0; r < 3; ++r) {
    readers.emplace_back([&]() {
      while (!stop.load()) {
        for (uint32_t d = 0; d < 64; ++d) {
          const Optional<uint32_t> id = t.find(d);
          if (!id || id.value() != d + 1000) ++bad;   // the stable entries are always found, with their IDs
        }
        for (uint32_t d = 5000; d < 5100; ++d) {
          const Optional<uint32_t> id = t.find(d);
          if (id && id.value() != d) ++bad;           // a churning entry is there or not, never with another ID
        }
      }
    });
  }
  std::thread writer([&]() {
    for (int round = 0; round < 300; ++round) {
      for (uint32_t d = 5000; d < 5100; ++d)
        if (t.insert(d, d) != 0) ++bad;
      for (uint32_t d = 5000; d < 5100; ++d)
        if (!t.erase(d, d)) ++bad;
    }
  });
  writer.join();
  stop = true;
  for (std::thread& th : readers) th.join();
  CHECK(bad == 0 && t.size() == 64);
}

void test_fences() {
  CHECK(userq_fence_signaled(10, 10) && userq_fence_signaled(11, 10) && !userq_fence_signaled(9, 10));
  AmdCoreUserqFences f(2'000'000);
  CHECK(!f.armed() && !f.expired(~0ull));
  CHECK(f.request(100, 1000) == 100 && f.armed() && f.highest_target() == 100);
  CHECK(!f.expired(2'000'999) && f.expired(2'001'000));
  CHECK(f.request(50, 5000) == 50 && f.highest_target() == 100);   // an older write pointer does not lower the target
  // The interrupt with the fence short of the target: still pending, the watchdog restarts.
  CHECK(f.on_fence_interrupt(60, 1'500'000) == 1 && !f.expired(3'000'000) && f.expired(3'500'000));
  CHECK(f.on_fence_interrupt(100, 1'600'000) == 0 && !f.armed() && !f.expired(~0ull));
  // A request while the watchdog runs keeps the earlier deadline.
  CHECK(f.request(200, 10'000'000) == 200);
  CHECK(f.request(300, 11'000'000) == 300 && f.expired(12'000'000));
  f.on_reset_interrupt(20'000'000);
  CHECK(!f.expired(21'999'999) && f.expired(22'000'000));
  // Several threads requesting: the highest wins.
  AmdCoreUserqFences g(1000);
  std::vector<std::thread> threads;
  for (uint64_t t = 0; t < 4; ++t)
    threads.emplace_back([&g, t]() {
      for (uint64_t i = 0; i < 1000; ++i) (void)g.request(i * 4 + t, 0);
    });
  for (std::thread& th : threads) th.join();
  CHECK(g.highest_target() == 3999);
}

}  // namespace

int main() {
  test_decode();
  test_request();
  test_doorbell_and_mqd();
  test_ranges();
  test_table();
  test_table_threads();
  test_fences();
  if (g_failed != 0) {
    printf("AmdCoreUserQueueTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreUserQueueTest: all passed\n");
  return 0;
}
