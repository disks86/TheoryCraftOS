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

// The R600/R700 GFX ring (R600R700/AmdR600Cp) against a register model and a made-up CP (FakeAmdR600Cp): PM4 headers and register
// spaces, ring sizes, the start sequence of 10.4 register by register with and without write-back for both generations, the
// ME_INITIALIZE words and padding, the ring test and IB test through the RadeonKmsCore scheduler (next-rptr MEM_WRITE or scratch
// form, INDIRECT_BUFFER, SURFACE_SYNC and the EOP or scratch fence), semaphores, the misrouted counter, halt, the engine-busy bits and
// the lockup test, and a hung CP.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR600Cp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using amd_radeon::RingIndex;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar2 = 0x10000;
constexpr uint32_t kRingWords = 16384;          // 64 KiB
constexpr uint64_t kRingGpu = 0x20000000ull;
constexpr uint64_t kWbGpu = 0x20100000ull;
constexpr uint64_t kPoolGpu = 0x20200000ull;
using V = std::vector<uint64_t>;

struct alignas(4096) Page {
  uint8_t bytes[4096] = {};
};

// A board: register model, ring memory, write-back page, IB pool, and the fake CP over them.
struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", kBar2};
  std::vector<uint32_t> ring_memory = std::vector<uint32_t>(kRingWords, 0);
  Page page;
  std::vector<uint32_t> pool_memory = std::vector<uint32_t>(amd_radeon::ib_pool::kBytes / 4, 0);
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  AmdR600Writeback writeback;
  FakeAmdR600Cp cp;
  explicit Board(const AmdR600Chip& c, bool with_writeback)
      : chip(c), mmio(bar, chip, time), cp(bar, ring_memory.data(), kRingWords) {
    if (with_writeback) {
      writeback.cpu = ByteView(page.bytes, sizeof(page.bytes));
      writeback.gpu = kWbGpu;
      cp.set_writeback(page.bytes);
      cp.map(kWbGpu, page.bytes, sizeof(page.bytes));
    }
    cp.map(kPoolGpu, reinterpret_cast<uint8_t*>(pool_memory.data()), pool_memory.size() * 4);
  }
  uint32_t wb_word(uint32_t offset) const {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{page.bytes[offset + i]} << (8 * i);
    return v;
  }
};

void test_pm4() {
  CHECK(pm4::type0(0xC128, 1) == 0x0000304A);
  CHECK(pm4::type0(0x8000, 3) == ((2u << 16) | 0x2000));
  CHECK(pm4::type3(0x44, 6) == 0xC0054400u);
  CHECK(pm4::type3(0x2D, 2, true) == 0xC0012D01u);
  CHECK(pm4::header_type(0xC0054400u) == 3 && pm4::header_count(0xC0054400u) == 6 && pm4::header_opcode(0xC0054400u) == 0x44);
  CHECK(pm4::type0_register(pm4::type0(0x28C5C, 1)) == 0x28C5C);
  CHECK(pm4::inside(pm4::kConfigSpace, 0x8000, 1) && pm4::inside(pm4::kConfigSpace, 0xABFC, 1));
  CHECK(!pm4::inside(pm4::kConfigSpace, 0xABFC, 2) && !pm4::inside(pm4::kConfigSpace, 0x7FFC, 1) && !pm4::inside(pm4::kConfigSpace, 0x8002, 1));
  CHECK(!pm4::inside(pm4::kContextSpace, 0x28000, 0xFFFFFFFFu));
  CHECK(pm4::inside(pm4::kContextSpace, 0x28FFC, 1) && !pm4::inside(pm4::kContextSpace, 0x29000, 1));
  uint32_t words[3] = {};
  pm4::IbWriter writer(ArrayView<uint32_t>(words, 2));
  pm4::set_config_reg(writer, 0x8504, 7);
  CHECK(!writer.ok() && writer.used() == 2 && words[0] == 0xC0016800u && words[1] == 0x141);
}

void test_init() {
  Board b(AmdR600Chip::for_tests(Family::RV670, 0x9501), true);
  AmdR600GfxRing gfx(b.mmio, b.writeback);
  CHECK(gfx.start() == AmdR600CpStatus::NotReady);
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), 512), kRingGpu) == AmdR600CpStatus::BadRing);        // 2 KiB
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), 3000), kRingGpu) == AmdR600CpStatus::BadRing);       // not a power of two
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu + 0x80) == AmdR600CpStatus::BadRing);
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), 1ull << 40) == AmdR600CpStatus::BadRing);
  CHECK(b.bar.accesses().empty());
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  CHECK(gfx.rb_cntl() == ((9u << 8) | 13u));   // 64 KiB: log2(65536 / 8) = 13
  CHECK(cp_status_name(AmdR600CpStatus::BadRing)[0] != '\0');
}

void test_start(Family family, bool with_writeback) {
  Board b(AmdR600Chip::for_tests(family, 0x1234), with_writeback);
  AmdR600GfxRing gfx(b.mmio, b.writeback);
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  const uint64_t delays = b.time.total_delay_us();
  CHECK(gfx.start() == AmdR600CpStatus::Ok && gfx.started());
  CHECK(b.time.total_delay_us() - delays == kCpSoftResetDelayUs + kCpStartDelayUs);
  CHECK(b.bar.writes_to(r6::kGrbmSoftReset) == V({1, 0}) && b.bar.read_count(r6::kGrbmSoftReset) == 1);
  const uint32_t v = (9u << 8) | 13u;
  const uint32_t final_v = with_writeback ? v : (v | (1u << 27));
  CHECK(b.bar.writes_to(r6::kCpRbCntl) == V({v, v | (1u << 31), final_v}));
  CHECK(b.bar.writes_to(r6::kCpSemWaitTimer) == V({0}) && b.bar.writes_to(r6::kCpRbWptrDelay) == V({0}));
  CHECK(b.bar.writes_to(r6::kCpRbRptrWr) == V({0}));
  if (with_writeback) {
    CHECK(b.bar.writes_to(r6::kCpRbRptrAddr) == V({(kWbGpu + 1024) & 0xFFFFFFFCull}) && b.bar.writes_to(r6::kCpRbRptrAddrHi) == V({0}));
    CHECK(b.bar.writes_to(r6::kScratchAddr) == V({kWbGpu >> 8}) && b.bar.writes_to(r6::kScratchUmsk) == V({0xFF}));
  } else {
    CHECK(b.bar.writes_to(r6::kScratchUmsk) == V({0}));
  }
  CHECK(b.bar.writes_to(r6::kCpRbBase) == V({kRingGpu >> 8}) && b.bar.writes_to(r6::kCpDebug) == V({(1u << 27) | (1u << 28)}));
  // ME_INITIALIZE: header, 1, 3 (R6xx) or 0 (R7xx), contexts - 1, device id 1 << 16, 0, 0; then type-2 to 16 words.
  const AmdR600Chip& chip = b.chip;
  const uint32_t want[7] = {0xC0054400u, 1, chip.r7xx() ? 0u : 3u, chip.capacity().hw_contexts - 1u, 1u << 16, 0, 0};
  for (uint32_t i = 0; i < 7; ++i) CHECK(b.ring_memory[i] == want[i]);
  for (uint32_t i = 7; i < 16; ++i) CHECK(b.ring_memory[i] == 0x80000000u);
  CHECK(b.cp.me_initialize().size() == 6 && b.cp.me_initialize()[1] == (chip.r7xx() ? 0u : 3u));
  // WPTR 16 with its read-back, then CP_ME_CNTL = 0xFF; the CP has read everything.
  CHECK(b.bar.writes_to(r6::kCpRbWptr) == V({0, 16}) && b.bar.read_count(r6::kCpRbWptr) == 1);
  CHECK(b.bar.wrote_in_order({{r6::kCpRbBase, kRingGpu >> 8}, {r6::kCpRbWptr, 16}, {r6::kCpMeCntl, 0xFF}}));
  CHECK(b.cp.rptr() == 16 && gfx.read_rptr() == 16 && b.cp.unknown_packets() == 0);
  if (with_writeback) CHECK(b.wb_word(1024) == 16 && b.bar.read_count(r6::kCpRbRptr) == 0);

  // Ring test (10.4 step 10) through RadeonKmsCore.
  AmdR600ScratchTest scratch(b.mmio);
  CHECK(amd_radeon::run_ring_test(gfx.ring(), scratch, b.time) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.bar.peek(scratch::reg(scratch::kRingTest)) == 0xDEADBEEFu);
  CHECK(b.bar.writes_to(scratch::reg(scratch::kRingTest)) == V({0xCAFEDEADu}));   // only the MMIO preset is a driver write

  // IB test through the scheduler and the IB pool.
  DmaArena arena(1ull << 20);
  amd_radeon::AmdRadeonIbPool pool(arena);
  CHECK(pool.init(ArrayView<uint32_t>(b.pool_memory.data(), b.pool_memory.size()), kPoolGpu));
  AmdR600CpPackets packets(chip, b.writeback);
  amd_radeon::AmdRadeonScheduler scheduler(chip.radeon(), packets, pool, nullptr);
  AmdR600GfxFenceSource source(b.mmio, gfx, b.writeback);
  amd_radeon::AmdRadeonFenceRing fences(source);
  b.cp.on_eop = [&fences] { (void)fences.process(); };
  scheduler.attach(RingIndex::Gfx, gfx.ring(), fences);
  const uint32_t ib_start = gfx.ring().wptr();
  CHECK(amd_radeon::run_ib_test(scheduler, pool, RingIndex::Gfx, scratch) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.cp.ibs() == 1 && b.cp.unknown_packets() == 0 && b.cp.bad_addresses() == 0 && packets.misrouted() == 0);
  CHECK(fences.last_complete() == 1 && source.read_fence_slot() == 1);
  // The words of the submission: next-rptr bookkeeping, the IB call, the SURFACE_SYNC and the fence.
  const uint32_t* w = b.ring_memory.data() + ib_start;
  uint32_t at = 0;
  if (with_writeback) {
    CHECK(w[0] == 0xC0033D00u && w[1] == static_cast<uint32_t>(kWbGpu + 256) && w[2] == (1u << 18) && w[3] == ib_start + 9 && w[4] == 0);
    CHECK(b.wb_word(256) == ib_start + 9);
    at = 5;
  } else {
    CHECK(w[0] == 0xC0016800u && w[1] == (scratch::reg(scratch::kNextRptr) - 0x8000) / 4 && w[2] == ib_start + 7);
    at = 3;
  }
  CHECK(w[at] == 0xC0023200u && w[at + 1] == static_cast<uint32_t>(kPoolGpu) && w[at + 2] == 0 && w[at + 3] == 3);
  at += 4;
  const uint32_t coher = (1u << 23) | (1u << 24) | (1u << 27) | (chip.r7xx() ? (1u << 20) : 0u);
  CHECK(w[at] == 0xC0034300u && w[at + 1] == coher && w[at + 2] == 0xFFFFFFFFu && w[at + 3] == 0 && w[at + 4] == 10);
  at += 5;
  if (with_writeback) {
    CHECK(w[at] == 0xC0044700u && w[at + 1] == (0x14u | (5u << 8)) && w[at + 2] == static_cast<uint32_t>(kWbGpu + 3072));
    CHECK(w[at + 3] == ((1u << 29) | (2u << 24)) && w[at + 4] == 1 && w[at + 5] == 0);
    CHECK(b.wb_word(3072) == 1);
  } else {
    CHECK(w[at] == 0xC0004600u && w[at + 1] == 0x16u);
    CHECK(w[at + 2] == 0xC0016800u && w[at + 3] == (0x8040u - 0x8000) / 4 && w[at + 4] == ((1u << 15) | (1u << 17)));
    CHECK(w[at + 5] == 0xC0016800u && w[at + 6] == 0x140 && w[at + 7] == 1);
    CHECK(w[at + 8] == 0x0000304Au && w[at + 9] == 0x80000000u);
    CHECK(b.bar.peek(scratch::reg(scratch::kGfxFence)) == 1 && b.cp.interrupts() == 1);
  }
  scheduler.detach(RingIndex::Gfx);

  // Halt (7.7).
  b.bar.clear_log();
  gfx.halt();
  CHECK(b.bar.writes_to(r6::kCpMeCntl) == V({chip.r7xx() ? ((1u << 28) | (1u << 26)) : (1u << 28)}));
  CHECK(b.bar.writes_to(r6::kScratchUmsk) == V({0}) && !gfx.started());
}

void test_packets() {
  Board b(AmdR600Chip::for_tests(Family::RV770, 0x9440), true);
  AmdR600GfxRing gfx(b.mmio, b.writeback);
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  CHECK(gfx.start() == AmdR600CpStatus::Ok);
  AmdR600CpPackets packets(b.chip, b.writeback);
  CHECK(packets.semaphores() && packets.event_writeback());
  amd_radeon::AmdRadeonRing& ring = gfx.ring();
  CHECK(ring.try_allocate(16) == amd_radeon::RingStatus::Ok);
  const uint32_t start = ring.wptr();
  CHECK(packets.emit_semaphore(ring, RingIndex::Gfx, 0x123456788ull, false));
  CHECK(packets.emit_semaphore(ring, RingIndex::Gfx, 0x123456790ull, true));
  CHECK(!packets.emit_semaphore(ring, RingIndex::Gfx, 0x123456794ull, true));   // not 8-byte aligned: nothing written
  CHECK(!packets.emit_semaphore(ring, RingIndex::Cp1, 0x123456788ull, true));
  CHECK(ring.wptr() == start + 6);
  CHECK(b.ring_memory[start] == 0xC0013900u && b.ring_memory[start + 1] == 0x23456788u && b.ring_memory[start + 2] == (0x01u | 0xC0000000u));
  CHECK(b.ring_memory[start + 5] == (0x01u | 0xE0000000u | 0x1000u));
  ring.commit(false);
  CHECK(b.cp.semaphores() == std::vector<uint64_t>({0x123456788ull, 0x123456790ull | 1}));
  // Requests for another ring write nothing and are counted.
  CHECK(ring.try_allocate(16) == amd_radeon::RingStatus::Ok);
  const uint32_t before = ring.wptr();
  amd_radeon::IbCall call;
  call.address = kPoolGpu;
  call.words = 4;
  packets.emit_ib(ring, RingIndex::Cp1, call);
  packets.emit_fence(ring, RingIndex::Cp1, 5);
  packets.emit_vm_flush(ring, RingIndex::Gfx, 1, 0);
  CHECK(ring.wptr() == before && packets.misrouted() == 3);
  ring.undo();
  // An IB too small for the scratch write.
  AmdR600ScratchTest scratch(b.mmio);
  uint32_t ib[3] = {};
  CHECK(scratch.ib_scratch_write(ArrayView<uint32_t>(ib, 2), 1) == 0);
  CHECK(scratch.ib_scratch_write(ArrayView<uint32_t>(ib, 3), 1) == 3 && ib[2] == 1);
  // A hung CP: the ring test times out.
  b.cp.set_hung(true);
  CHECK(amd_radeon::run_ring_test(gfx.ring(), scratch, b.time) == amd_radeon::RingTestStatus::TimedOut);
}

void test_busy_and_lockup() {
  Board b(AmdR600Chip::for_tests(Family::RV670, 0x9501), true);
  b.bar.poke(r6::kDmaStatusReg, 1);   // DMA idle
  AmdR600EngineBusy busy = read_engine_busy(b.mmio);
  CHECK(!busy.gfx && !busy.cp && !busy.grbm && !busy.dma);
  b.bar.poke(r6::kGrbmStatus, 1u << 25);   // PA busy
  busy = read_engine_busy(b.mmio);
  CHECK(busy.gfx && !busy.cp);
  b.bar.poke(r6::kGrbmStatus, 1u << 29);   // CP busy
  busy = read_engine_busy(b.mmio);
  CHECK(!busy.gfx && busy.cp);
  b.bar.poke(r6::kGrbmStatus, 1u << 10);   // GRBM_EE_BUSY: all three
  busy = read_engine_busy(b.mmio);
  CHECK(busy.gfx && busy.cp && busy.grbm);
  b.bar.poke(r6::kGrbmStatus, (1u << 31) | (1u << 11) | 0x1F);   // GUI_ACTIVE, VC busy, FIFO count: none of the hang bits
  busy = read_engine_busy(b.mmio);
  CHECK(!busy.gfx && !busy.cp);
  b.bar.poke(r6::kDmaStatusReg, 0);
  CHECK(read_engine_busy(b.mmio).dma);

  AmdR600GfxRing gfx(b.mmio, b.writeback);
  CHECK(gfx.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  CHECK(gfx.start() == AmdR600CpStatus::Ok);
  b.cp.set_hung(true);
  // Work submitted, CP busy, read pointer frozen: locked up only after the timeout.
  AmdR600ScratchTest scratch(b.mmio);
  CHECK(gfx.ring().try_allocate(3) == amd_radeon::RingStatus::Ok);
  scratch.emit_scratch_write(gfx.ring(), 5);
  gfx.ring().commit(false);
  b.bar.poke(r6::kGrbmStatus, 1u << 29);
  CHECK(!gfx.locked_up(1000));
  b.time.advance(500);
  CHECK(!gfx.locked_up(1000));
  b.time.advance(600);
  CHECK(gfx.locked_up(1000));
  // Idle engines never count as a lockup.
  b.bar.poke(r6::kGrbmStatus, 0);
  b.time.advance(5000);
  CHECK(!gfx.locked_up(1000));
}

void test_writeback_reads() {
  Page page;
  AmdR600Writeback off;
  CHECK(!off.enabled() && off.read(1024) == 0);
  AmdR600Writeback on;
  on.cpu = ByteView(page.bytes, sizeof(page.bytes));
  page.bytes[4092] = 0x78;
  page.bytes[4095] = 0x12;
  CHECK(on.enabled() && on.read(4092) == 0x12000078u);
  CHECK(on.read(4093) == 0 && on.read(4096) == 0 && on.read(0xFFFFFFFCu) == 0);
  AmdR600Writeback small;
  small.cpu = ByteView(page.bytes, 2048);
  CHECK(!small.enabled());
}

}  // namespace

int main() {
  test_pm4();
  test_init();
  for (Family family : {Family::R600, Family::RV610, Family::RV770, Family::RV710}) {
    test_start(family, true);
    test_start(family, false);
  }
  test_packets();
  test_busy_and_lockup();
  test_writeback_reads();
  if (g_failed) {
    printf("AmdR600CpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600CpTest: all passed\n");
  return 0;
}
