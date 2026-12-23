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

// Host test of the Adreno ring, memptrs and fence arithmetic (AdrenoCsRing) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.2, 6, 9.4,
// 10.1 and 10.5: the CP_RB_CNTL values Linux writes, the RPTR policy per generation, the free-space formula against a slow reference, wrapping
// packets, the 1000 ms wait (on a virtual clock), streams dropped whole on failure, and the memptrs layout.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct ScriptedRptr final : IRptrReader {
  uint32_t value = 0;
  uint32_t reads = 0;
  uint32_t read_rptr() override {
    ++reads;
    return value;
  }
};

void test_rb_cntl() {
  uint32_t value = 0;
  CHECK(rb_cntl_value(kRingBytes, kRptrBlockBytes, true, &value) && value == 0x0000020Cu);
  CHECK(rb_cntl_value(kRingBytes, kRptrBlockBytes, false, &value) && value == 0x0800020Cu);
  CHECK(rb_cntl_value(4096, 8, false, &value) && value == (9u | kRbCntlNoUpdate));
  CHECK(!rb_cntl_value(3000, 32, false, &value));
  CHECK(!rb_cntl_value(4096, 4, false, &value));
  CHECK(!rb_cntl_value(0, 32, false, &value));
  CHECK(kRbCntlRptrWrEn == 0x80000000u && kRbCntlPollEn == 0x100000u);
  // Policies (5.2, 6, 10.5).
  RptrPolicy p = rptr_policy(Generation::A3xx, false, false);
  CHECK(p.source == RptrSource::Mmio && p.no_update && !p.shadow_buffer);
  p = rptr_policy(Generation::A5xx, false, true);
  CHECK(p.source == RptrSource::WhereAmI && p.no_update && p.shadow_buffer && !p.privileged_buffers);
  p = rptr_policy(Generation::A5xx, false, false);
  CHECK(p.source == RptrSource::Mmio && !p.shadow_buffer);
  p = rptr_policy(Generation::A6xx, true, true);
  CHECK(p.source == RptrSource::HardwareShadow && !p.no_update && p.shadow_buffer && p.privileged_buffers);
  p = rptr_policy(Generation::A6xx, false, true);
  CHECK(p.source == RptrSource::WhereAmI && p.no_update);
  p = rptr_policy(Generation::A8xx, false, true);
  CHECK(p.source == RptrSource::Mmio && p.no_update);
  p = rptr_policy(Generation::A7xx, true, false);
  CHECK(p.source == RptrSource::HardwareShadow);
}

void test_fences() {
  CHECK(fence_before(1, 2) && !fence_before(2, 1) && !fence_before(5, 5));
  CHECK(fence_before(0xFFFFFFFFu, 0) && fence_before(0xFFFFFFF0u, 5) && !fence_before(5, 0xFFFFFFF0u));
  CHECK(fence_passed(10, 10) && fence_passed(11, 10) && !fence_passed(9, 10) && fence_passed(2, 0xFFFFFFFEu));
}

void test_memptrs(DmaArena& arena) {
  driver::DmaBuffer block;
  CHECK(block.allocate(arena, 4096));
  Memptrs memptrs;
  CHECK(!memptrs.attach(block.view(), 0x1000));
  CHECK(!memptrs.attach(block.view().first(kMemptrsBytes), 0x1004));
  CHECK(memptrs.attach(block.view().first(kMemptrsBytes), 0x1'0000'2000ull));
  memptrs.set_fence(0x11223344);
  memptrs.set_ttbr0(0x0123456789abcdefull);
  memptrs.set_context_id(7);
  memptrs.set_bv_fence(9);
  const uint8_t* bytes = block.view().data();
  CHECK(bytes[4] == 0x44 && bytes[7] == 0x11 && bytes[2064] == 0xef && bytes[2071] == 0x01 && bytes[2072] == 7 && bytes[12] == 9);
  CHECK(memptrs.fence() == 0x11223344 && memptrs.ttbr0() == 0x0123456789abcdefull && memptrs.context_id() == 7);
  CHECK(memptrs.address_of(kMemptrsFence) == 0x1'0000'2004ull);
  CHECK(memptrs_stat_offset(0, kStatCpCyclesStart) == 16 && memptrs_stat_offset(65, kStatAlwaysOnEnd) == 16 + 32 + 24 && memptrs_stat_offset(63, 24) == 2056);
}

void test_ring(DmaArena& arena) {
  driver::DmaBuffer memory;
  CHECK(memory.allocate(arena, 64));
  Ring ring;
  CHECK(!ring.attach(memory.view().first(48), 0x1000));
  CHECK(!ring.attach(memory.view(), 0x1002));
  CHECK(ring.attach(memory.view().first(64), 0x1'0000'0000ull) && ring.size_dwords() == 16);
  drivertest::FakeDriverTime time;
  ScriptedRptr rptr;
  // Free space against the slow reference for every RPTR and write position.
  for (uint32_t r = 0; r < 16; ++r) {
    for (uint32_t w = 0; w < 16; ++w) {
      ring.reset();
      for (uint32_t i = 0; i < w; ++i) {
        rptr.value = (w + 1) % 16;   // keep room: RPTR just past the write position
        const uint32_t one[1] = {i};
        CHECK(ring.write_packet(ArrayView<const uint32_t>(one, 1), rptr, time) == RingStatus::Ok);
      }
      const uint32_t expected = (r + 16 - 1 - w) % 16;
      CHECK(ring.free_dwords(r) == expected);
    }
  }
  // Empty ring: 15 free (one is always left empty).
  ring.reset();
  CHECK(ring.free_dwords(0) == 15);
  // A 15-dword packet fits an empty ring, a 16-dword one never does.
  std::vector<uint32_t> big(16, 1);
  rptr.value = 0;
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 16), rptr, time) == RingStatus::TooLarge);
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 15), rptr, time) == RingStatus::Ok && ring.write_position() == 15);
  CHECK(ring.commit() == 15 && ring.committed() == 15);
  // Wrap: RPTR at 10, write position 15: 9 free; a 6-dword packet wraps to 15, 0..4.
  rptr.value = 10;
  const uint32_t packet[6] = {pkt7(op::kCpNop, 5), 1, 2, 3, 4, 5};
  CHECK(ring.free_dwords(10) == 10 - 1 - 15 + 16);
  CHECK(ring.write_packet(ArrayView<const uint32_t>(packet, 6), rptr, time) == RingStatus::Ok);
  CHECK(ring.dword_at(15) == packet[0] && ring.dword_at(0) == 1 && ring.dword_at(4) == 5 && ring.write_position() == 5);
  CHECK(ring.commit() == 5);
  CHECK(ring.address_of(15) == 0x1'0000'003cull && ring.address_of(16) == 0x1'0000'0000ull);
  // A packet ending exactly at the ring end gives WPTR 0 (the modulo of 10.1).
  ring.reset();
  rptr.value = 0;
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 10), rptr, time) == RingStatus::Ok);
  rptr.value = 1;   // the CP has read up to 1 (wrapped): (1 + 15 - 10) mod 16 = 6 free
  CHECK(ring.commit() == 10);
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 6), rptr, time) == RingStatus::Ok && ring.commit() == 0);
  // Waiting: the CP frees space after 300 us.
  ring.reset();
  rptr.value = 0;
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 12), rptr, time) == RingStatus::Ok);
  const uint64_t before = time.now_us();
  time.at(300, [&] { rptr.value = 8; });
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 6), rptr, time) == RingStatus::Ok);
  CHECK(time.now_us() - before >= 300 && time.now_us() - before < 1000);
  // The CP never moves: NoSpace after 1000 ms, nothing written.
  const uint32_t at = ring.write_position();
  const uint64_t start = time.now_us();
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 12), rptr, time) == RingStatus::NoSpace);
  CHECK(time.now_us() - start >= kRingWaitTimeoutUs && ring.write_position() == at);
  // A dead GPU reads all-ones.
  rptr.value = 0xFFFFFFFFu;
  CHECK(ring.write_packet(ArrayView<const uint32_t>(big.data(), 15), rptr, time) == RingStatus::BadRptr);
  Ring empty;
  CHECK(empty.write_packet(ArrayView<const uint32_t>(big.data(), 1), rptr, time) == RingStatus::NotReady);
}

void test_streams(DmaArena& arena) {
  driver::DmaBuffer memory;
  CHECK(memory.allocate(arena, kRingBytes));
  Ring ring;
  CHECK(ring.attach(memory.view(), 0x1'0000'0000ull));
  drivertest::FakeDriverTime time;
  ScriptedRptr rptr;
  List<uint32_t> stream(arena);
  StreamWriter writer(Generation::A6xx, stream);
  writer.write_register(0x885, 5);
  writer.event_write(event::kCacheFlushTs, true, 0x1000, 5);
  writer.nop(3);
  CHECK(writer.ok());
  CHECK(ring.write_stream(Generation::A6xx, stream.view(), rptr, time) == RingStatus::Ok && ring.write_position() == stream.count());
  for (uint32_t i = 0; i < stream.count(); ++i) CHECK(ring.dword_at(i) == stream[i]);
  // A broken stream is dropped whole.
  const uint32_t at = ring.write_position();
  List<uint32_t> broken(arena);
  CHECK(broken.push_back(pkt7(op::kCpNop, 0)) && broken.push_back(0x50000000u));
  CHECK(ring.write_stream(Generation::A6xx, broken.view(), rptr, time) == RingStatus::BadStream && ring.write_position() == at);
  List<uint32_t> cut(arena);
  CHECK(cut.push_back(pkt7(op::kCpNop, 0)) && cut.push_back(pkt7(op::kCpNop, 4)) && cut.push_back(0));
  CHECK(ring.write_stream(Generation::A6xx, cut.view(), rptr, time) == RingStatus::BadStream && ring.write_position() == at);
  // A stream that needs space the CP never frees: nothing of it stays.
  ring.reset();
  std::vector<uint32_t> nops;
  for (uint32_t i = 0; i < 3000; ++i) {
    nops.push_back(pkt7(op::kCpNop, 2));
    nops.push_back(0);
    nops.push_back(0);
  }
  rptr.value = 0;
  CHECK(ring.write_stream(Generation::A6xx, ArrayView<const uint32_t>(nops.data(), nops.size()), rptr, time) == RingStatus::NoSpace);
  CHECK(ring.write_position() == 0);
  // The CP keeping up (it has consumed everything each time RPTR is read): a stream longer than the ring goes through, since space is waited for
  // per packet.
  struct Following final : IRptrReader {
    Ring* ring;
    uint32_t read_rptr() override { return ring->write_position(); }
  } following;
  following.ring = &ring;
  CHECK(ring.write_stream(Generation::A6xx, ArrayView<const uint32_t>(nops.data(), nops.size()), following, time) == RingStatus::Ok);
  CHECK(ring.write_position() == nops.size() % kRingDwords);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_rb_cntl();
  test_fences();
  test_memptrs(arena);
  test_ring(arena);
  test_streams(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoCsRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsRingTest: all passed\n");
  return 0;
}
