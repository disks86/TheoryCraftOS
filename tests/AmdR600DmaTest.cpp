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

// R600/R700 buffer moves (R600R700/AmdR600Dma) against a register model and a made-up DMA engine (FakeAmdR600Dma): the CP_DMA packet
// and the kernel's split copy (10.7); the DMA ring's sizes, its start sequence register by register on both generations, pointers in
// bytes, halt and the lockup test; the ring test and the IB test through the RadeonKmsCore scheduler with the next-rptr WRITE, the
// NOP padding to (wptr & 7) == 5, the IB packet, FENCE and TRAP; semaphores; copies and fills run by the fake and compared byte by
// byte; and the user DMA stream checker with every accepted packet form, its patching, and every refusal, plus truncation and bit-flip
// runs.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR600Dma.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using amd_radeon::RingIndex;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kRingWords = 16384;          // 64 KiB
constexpr uint64_t kRingGpu = 0x30000000ull;
constexpr uint64_t kWbGpu = 0x30100000ull;
constexpr uint64_t kPoolGpu = 0x30200000ull;
constexpr uint64_t kDataGpu = 0x130000000ull;   // above 4 GiB: the bits 39:32 words matter
using V = std::vector<uint64_t>;

struct alignas(4096) Page {
  uint8_t bytes[4096] = {};
};

// A sink for emit_cp_dma.
struct Words {
  std::vector<uint32_t> w;
  void write(uint32_t v) { w.push_back(v); }
};

// A plain ring for packet tests (pointers kept in memory).
struct PlainRing final : amd_radeon::IAmdRadeonRingHardware {
  uint32_t rptr = 0;
  uint32_t read_rptr() override { return rptr; }
  void write_wptr(uint32_t) override {}
};

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  std::vector<uint32_t> ring_memory = std::vector<uint32_t>(kRingWords, 0);
  Page page;
  std::vector<uint32_t> pool_memory = std::vector<uint32_t>(amd_radeon::ib_pool::kBytes / 4, 0);
  std::vector<uint8_t> data = std::vector<uint8_t>(1u << 20, 0);
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  AmdR600Writeback writeback;
  FakeAmdR600Dma dma;
  Board(const AmdR600Chip& c, bool with_writeback)
      : chip(c), mmio(bar, chip, time), dma(bar, ring_memory.data(), kRingWords, c.r7xx()) {
    if (with_writeback) {
      writeback.cpu = ByteView(page.bytes, sizeof(page.bytes));
      writeback.gpu = kWbGpu;
      dma.map(kWbGpu, page.bytes, sizeof(page.bytes));
    }
    dma.map(kPoolGpu, reinterpret_cast<uint8_t*>(pool_memory.data()), pool_memory.size() * 4);
    dma.map(kDataGpu, data.data(), data.size());
    bar.define(r6::kDmaStatusReg).reset_value(1);   // idle
  }
  uint32_t wb_word(uint32_t offset) const {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{page.bytes[offset + i]} << (8 * i);
    return v;
  }
};

void test_cp_dma() {
  Words s;
  AmdR600CpDma p;
  p.source = 0x12'3456'7890ull;
  p.destination = 0xAB'CDEF'0124ull;
  p.bytes = 0x1000;
  p.sync = true;
  p.destination_register = true;
  p.source_fixed = true;
  CHECK(emit_cp_dma(s, p));
  CHECK(s.w == std::vector<uint32_t>({0xC0044100u, 0x34567890u, 0x12u | (1u << 31), 0xCDEF0124u, 0xABu, 0x1000u | (1u << 27) | (1u << 28)}));
  Words t;
  p.bytes = 0;
  CHECK(!emit_cp_dma(t, p));
  p.bytes = kCpDmaMaxBytes + 1;
  CHECK(!emit_cp_dma(t, p));
  p.bytes = 4;
  p.source = 1ull << 40;
  CHECK(!emit_cp_dma(t, p) && t.w.empty());

  CHECK(cp_dma_copy_words(0) == 0 && cp_dma_copy_words(1) == 12 && cp_dma_copy_words(kCpDmaMaxBytes) == 12);
  CHECK(cp_dma_copy_words(kCpDmaMaxBytes + 1) == 18);
  PlainRing hw;
  amd_radeon::AmdRadeonRing ring(hw);
  std::vector<uint32_t> mem(1024, 0);
  CHECK(ring.init(ArrayView<uint32_t>(mem.data(), mem.size()), pm4::kType2, 16));
  const uint64_t bytes = 2ull * kCpDmaMaxBytes + 3;
  CHECK(ring.try_allocate(cp_dma_copy_words(bytes)) == amd_radeon::RingStatus::Ok);
  CHECK(emit_cp_dma_copy(ring, 0x1000, 0x2'0000'0000ull, bytes));
  CHECK(ring.wptr() == cp_dma_copy_words(bytes) && ring.overruns() == 0);
  CHECK(mem[0] == 0xC0016800u && mem[1] == (0x8040u - 0x8000u) / 4 && mem[2] == (1u << 15));
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t* w = mem.data() + 3 + 6 * k;
    const uint32_t want_bytes = k < 2 ? kCpDmaMaxBytes : 3u;
    CHECK(w[0] == 0xC0044100u && w[1] == 0x1000u + k * kCpDmaMaxBytes && w[2] == (k == 2 ? (1u << 31) : 0u));
    CHECK(w[3] == k * kCpDmaMaxBytes && w[4] == 2 && w[5] == want_bytes);
  }
  CHECK(mem[21] == 0xC0016800u && mem[22] == (0x8040u - 0x8000u) / 4 && mem[23] == (1u << 8));
  ring.undo();
  CHECK(!emit_cp_dma_copy(ring, 0, 0x1000, 0));
  CHECK(!emit_cp_dma_copy(ring, (1ull << 40) - 4, 0x1000, 8));
  CHECK(ring.overruns() == 0);
}

void test_ring_init_and_start(Family family) {
  Board b(AmdR600Chip::for_tests(family, 0x1234), true);
  AmdR600DmaRing dma(b.mmio, b.writeback);
  CHECK(dma.start() == AmdR600CpStatus::NotReady);
  CHECK(dma.init(ArrayView<uint32_t>(b.ring_memory.data(), 512), kRingGpu) == AmdR600CpStatus::BadRing);
  CHECK(dma.init(ArrayView<uint32_t>(b.ring_memory.data(), 3000), kRingGpu) == AmdR600CpStatus::BadRing);
  CHECK(dma.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu + 4) == AmdR600CpStatus::BadRing);
  std::vector<uint32_t> big(131072);
  CHECK(dma.init(ArrayView<uint32_t>(big.data(), big.size()), kRingGpu) == AmdR600CpStatus::BadRing);   // 512 KiB: past 0x3FFFC
  CHECK(b.bar.accesses().empty());
  CHECK(dma.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  const uint32_t v = 14u << 1;   // log2(65536 / 4)
  CHECK(dma.rb_cntl() == (v | (1u << 12)));
  CHECK(dma.start() == AmdR600CpStatus::Ok && dma.started());
  CHECK(b.bar.writes_to(r6::kDmaSemIncompleteTimerCntl) == V({0}) && b.bar.writes_to(r6::kDmaSemWaitFailTimerCntl) == V({0}));
  CHECK(b.bar.writes_to(r6::kDmaRbCntl) == V({v, v | (1u << 12) | 1u}));
  CHECK(b.bar.writes_to(r6::kDmaRbRptr) == V({0}) && b.bar.writes_to(r6::kDmaRbWptr) == V({0, 0}));
  CHECK(b.bar.writes_to(r6::kDmaRbRptrAddrHi) == V({0}) && b.bar.writes_to(r6::kDmaRbRptrAddrLo) == V({kWbGpu + 1792}));
  CHECK(b.bar.writes_to(r6::kDmaRbBase) == V({kRingGpu >> 8}) && b.bar.writes_to(r6::kDmaIbCntl) == V({1}));
  CHECK(b.bar.writes_to(r6::kDmaMode) == (b.chip.r7xx() ? V({1}) : V({})));
  CHECK(b.bar.wrote_in_order({{r6::kDmaRbBase, kRingGpu >> 8}, {r6::kDmaIbCntl, 1}, {r6::kDmaRbWptr, 0}, {r6::kDmaRbCntl, v | (1u << 12) | 1u}}));
  // DMA_CNTL: CTXEMPTY_INT_ENABLE cleared, the rest kept.
  b.bar.poke(r6::kDmaCntl, (1u << 28) | 1u);
  CHECK(dma.start() == AmdR600CpStatus::Ok && b.bar.peek(r6::kDmaCntl) == 1u);
  // Pointers: bytes in the registers, words in the ring.
  b.bar.poke(r6::kDmaRbRptr, 0x40);
  CHECK(dma.read_rptr() == 0);   // the write-back word is used, not the register
  b.page.bytes[1792] = 0x20;
  CHECK(dma.read_rptr() == 8);
  dma.write_wptr(0x3FFFF);
  CHECK(b.bar.peek(r6::kDmaRbWptr) == 0x3FFFCu && b.bar.read_count(r6::kDmaRbWptr) == 1);
  // Halt (7.7) clears only the enable.
  b.bar.clear_log();
  dma.halt();
  CHECK(!dma.started() && b.bar.peek(r6::kDmaRbCntl) == (v | (1u << 12)));
  // No write-back page: the ring cannot start.
  Board nowb(AmdR600Chip::for_tests(family, 0x1234), false);
  AmdR600DmaRing dma2(nowb.mmio, nowb.writeback);
  CHECK(dma2.init(ArrayView<uint32_t>(nowb.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  CHECK(dma2.start() == AmdR600CpStatus::NotReady && nowb.bar.writes().empty());
  nowb.bar.poke(r6::kDmaRbRptr, 0x44);
  CHECK(dma2.read_rptr() == 0x11);
}

void test_ring_and_ib_tests(Family family) {
  Board b(AmdR600Chip::for_tests(family, 0x1234), true);
  AmdR600DmaRing dma(b.mmio, b.writeback);
  CHECK(dma.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  CHECK(dma.start() == AmdR600CpStatus::Ok);
  AmdR600DmaScratchTest scratch(b.writeback);
  CHECK(amd_radeon::run_ring_test(dma.ring(), scratch, b.time) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.wb_word(3588) == 0xDEADBEEFu);
  CHECK(b.ring_memory[0] == 0x20000001u && b.ring_memory[1] == static_cast<uint32_t>(kWbGpu + 3588) && b.ring_memory[2] == 0);
  CHECK(b.ring_memory[3] == 0xDEADBEEFu);
  for (uint32_t i = 4; i < 8; ++i) CHECK(b.ring_memory[i] == dma::kNop);
  CHECK(b.bar.peek(r6::kDmaRbWptr) == 32 && b.dma.rptr_words() == 8 && b.wb_word(1792) == 32);

  DmaArena arena(1ull << 20);
  amd_radeon::AmdRadeonIbPool pool(arena);
  CHECK(pool.init(ArrayView<uint32_t>(b.pool_memory.data(), b.pool_memory.size()), kPoolGpu));
  AmdR600CpPackets packets(b.chip, b.writeback);
  amd_radeon::AmdRadeonScheduler scheduler(b.chip.radeon(), packets, pool, nullptr);
  AmdR600DmaFenceSource source(dma, b.writeback);
  amd_radeon::AmdRadeonFenceRing fences(source);
  b.dma.on_trap = [&fences] { (void)fences.process(); };
  scheduler.attach(RingIndex::Dma0, dma.ring(), fences);
  const uint32_t start = dma.ring().wptr();
  CHECK(amd_radeon::run_ib_test(scheduler, pool, RingIndex::Dma0, scratch) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.dma.ibs() == 1 && b.dma.traps() == 1 && b.dma.unknown() == 0 && b.dma.bad_addresses() == 0 && packets.misrouted() == 0);
  CHECK(fences.last_complete() == 1 && source.read_fence_slot() == 1 && b.wb_word(3072 + 12) == 1);
  // next-rptr WRITE (4 words at 8..11), NOPs at 12, then the IB at 13..15 ((13 & 7) == 5), the FENCE and TRAP.
  const uint32_t* w = b.ring_memory.data() + start;
  CHECK(start == 8);
  CHECK(w[0] == 0x20000001u && w[1] == static_cast<uint32_t>(kWbGpu + 256 + 12) && w[2] == 0 && w[3] == 16);
  CHECK(b.wb_word(256 + 12) == 16);
  CHECK(w[4] == dma::kNop);
  CHECK(w[5] == 0x40000000u && w[6] == static_cast<uint32_t>(kPoolGpu) && w[7] == (8u << 16));
  CHECK(w[8] == 0x60000000u && w[9] == static_cast<uint32_t>(kWbGpu + 3072 + 12) && w[10] == 0 && w[11] == 1 && w[12] == 0x70000000u);
  scheduler.detach(RingIndex::Dma0);

  // Semaphores through the packet router.
  amd_radeon::AmdRadeonRing& ring = dma.ring();
  CHECK(ring.try_allocate(8) == amd_radeon::RingStatus::Ok);
  CHECK(packets.emit_semaphore(ring, RingIndex::Dma0, kDataGpu + 8, false));
  CHECK(packets.emit_semaphore(ring, RingIndex::Dma0, kDataGpu + 16, true));
  CHECK(!packets.emit_semaphore(ring, RingIndex::Dma0, kDataGpu + 4, true));
  ring.commit(false);
  CHECK(b.dma.semaphores() == std::vector<uint64_t>({(kDataGpu + 8) | 1, kDataGpu + 16}));
  // The lockup test: an idle engine is never locked up; a busy one whose pointer stays put is, after the timeout.
  CHECK(!dma.locked_up(1000));
  b.bar.poke(r6::kDmaStatusReg, 0);
  CHECK(!dma.locked_up(1000));
  b.time.advance(2000);
  CHECK(dma.locked_up(1000));
  b.bar.poke(r6::kDmaStatusReg, 1);
  CHECK(!dma.locked_up(1000));
  // A hung engine: the ring test times out.
  b.dma.set_hung(true);
  CHECK(amd_radeon::run_ring_test(dma.ring(), scratch, b.time) == amd_radeon::RingTestStatus::TimedOut);
  // An IB too small for the padded WRITE.
  uint32_t small[8] = {};
  CHECK(scratch.ib_scratch_write(ArrayView<uint32_t>(small, 7), 1) == 0);
  CHECK(scratch.ib_scratch_write(ArrayView<uint32_t>(small, 8), 5) == 8 && small[3] == 5 && small[7] == dma::kNop);
}

void test_copies_and_fills(Family family) {
  Board b(AmdR600Chip::for_tests(family, 0x1234), true);
  AmdR600DmaRing dma(b.mmio, b.writeback);
  CHECK(dma.init(ArrayView<uint32_t>(b.ring_memory.data(), kRingWords), kRingGpu) == AmdR600CpStatus::Ok);
  CHECK(dma.start() == AmdR600CpStatus::Ok);
  for (uint32_t i = 0; i < 0x40004; ++i) b.data[i] = static_cast<uint8_t>(i * 7 + 3);
  const uint64_t bytes = 0x40004;   // 65537 words: two packets on both generations
  const uint32_t words = dma_copy_words(b.chip, bytes);
  CHECK(words == (b.chip.r7xx() ? 10u : 8u));
  CHECK(dma_copy_words(b.chip, 0) == 0 && dma_copy_words(b.chip, 6) == 0);
  CHECK(dma.ring().try_allocate(words) == amd_radeon::RingStatus::Ok);
  const uint32_t first = dma.ring().wptr();
  CHECK(dma_emit_copy(dma.ring(), b.chip, kDataGpu, kDataGpu + 0x80000, bytes));
  dma.ring().commit(false);
  CHECK(memcmp(b.data.data(), b.data.data() + 0x80000, bytes) == 0 && b.dma.unknown() == 0 && b.dma.bad_addresses() == 0);
  const uint32_t* w = b.ring_memory.data() + first;
  const uint32_t per = b.chip.r7xx() ? 0xFFFF : 0xFFFE;
  CHECK(w[0] == (0x30000000u | per) && w[1] == static_cast<uint32_t>(kDataGpu + 0x80000) && w[2] == static_cast<uint32_t>(kDataGpu));
  if (b.chip.r7xx()) {
    CHECK(w[3] == 1 && w[4] == 1 && w[5] == 0x30000002u && w[6] == static_cast<uint32_t>(kDataGpu + 0x80000 + 4ull * per));
  } else {
    CHECK(w[3] == ((1u << 16) | 1u) && w[4] == 0x30000003u && w[5] == static_cast<uint32_t>(kDataGpu + 0x80000 + 4ull * per));
  }
  // Fills: R7xx only.
  const uint32_t fill = dma_fill_words(0x40000 + 8);
  CHECK(fill == 8);
  CHECK(dma.ring().try_allocate(fill) == amd_radeon::RingStatus::Ok);
  if (b.chip.r7xx()) {
    CHECK(dma_emit_fill(dma.ring(), b.chip, kDataGpu + 4, 0xA5A5F00Du, 0x40000 + 8));
    dma.ring().commit(false);
    uint32_t v = 0;
    CHECK(b.dma.read32(kDataGpu + 4, &v) && v == 0xA5A5F00Du && b.dma.read32(kDataGpu + 0x40008, &v) && v == 0xA5A5F00Du);
    CHECK(b.dma.read32(kDataGpu + 0x4000C, &v) && v != 0xA5A5F00Du);
  } else {
    CHECK(!dma_emit_fill(dma.ring(), b.chip, kDataGpu, 1, 64));
    dma.ring().undo();
  }
  // Refusals write nothing.
  CHECK(dma.ring().try_allocate(16) == amd_radeon::RingStatus::Ok);
  const uint32_t before = dma.ring().wptr();
  CHECK(!dma_emit_copy(dma.ring(), b.chip, kDataGpu, kDataGpu, 0));
  CHECK(!dma_emit_copy(dma.ring(), b.chip, kDataGpu, kDataGpu, 6));
  CHECK(!dma_emit_copy(dma.ring(), b.chip, (1ull << 40) - 4, kDataGpu, 8));
  CHECK(!dma_emit_fill(dma.ring(), b.chip, kDataGpu, 0, 0));
  CHECK(dma.ring().wptr() == before);
  dma.ring().undo();
}

// --- the checker

struct Stream {
  std::vector<uint32_t> w;
  Stream& add(std::initializer_list<uint32_t> words) {
    w.insert(w.end(), words);
    return *this;
  }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(w.data(), w.size()); }
};
ArrayView<const AmdR600CsBuffer> relocs(const std::vector<AmdR600CsBuffer>& r) { return ArrayView<const AmdR600CsBuffer>(r.data(), r.size()); }

void test_checker_accepts_and_patches() {
  const AmdR600Chip r7 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  const AmdR600Chip r6 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
  const std::vector<AmdR600CsBuffer> bufs = {{0x1'2000'0000ull, 0x10000}, {0x80000000ull, 0x1000}, {0x2'0000'0000ull, 0x8000}};

  // Linear WRITE of 2 words at offset 0x100 of buffer 0; then a NOP.
  Stream s;
  s.add({dma::header(2, false, false, 2), 0x100, 0, 7, 8, dma::kNop});
  AmdR600DmaCheckResult r = check_dma_stream(r7, s.view(), relocs(bufs));
  CHECK(r.status == AmdR600DmaCheckStatus::Ok && r.relocations == 1);
  CHECK(s.w[1] == 0x20000100u && s.w[2] == 1 && s.w[3] == 7);
  // The last word of the buffer is reachable, one more is not.
  Stream edge;
  edge.add({dma::header(2, false, false, 1), 0xFFFC, 0, 1});
  CHECK(check_dma_stream(r7, edge.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Ok);
  Stream past;
  past.add({dma::header(2, false, false, 2), 0xFFFC, 0, 1, 2});
  r = check_dma_stream(r7, past.view(), relocs(bufs));
  CHECK(r.status == AmdR600DmaCheckStatus::OutOfBounds && r.word == past.w[0]);
  // An offset in the bits 39:32 word.
  Stream far;
  far.add({dma::header(2, false, false, 1), 0, 1, 1});
  CHECK(check_dma_stream(r7, far.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::OutOfBounds);

  // Tiled WRITE: base word >> 8.
  Stream tw;
  tw.add({dma::header(2, true, false, 1), 0x10, 0xAAAA, 0xBBBB, 0xCCCC, 0x55});
  CHECK(check_dma_stream(r7, tw.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Ok);
  CHECK(tw.w[1] == ((0x1'2000'0000ull >> 8) + 0x10) && tw.w[2] == 0xAAAA && tw.w[5] == 0x55);

  // Linear COPY, R7xx: source buffer 0 at 0x40, destination buffer 1 at 0x80, 16 words.
  Stream c7;
  c7.add({dma::header(3, false, false, 16), 0x80, 0x40, 0, 0});
  r = check_dma_stream(r7, c7.view(), relocs(bufs));
  CHECK(r.status == AmdR600DmaCheckStatus::Ok && r.relocations == 2);
  CHECK(c7.w[1] == 0x80000080u && c7.w[2] == 0x20000040u && c7.w[3] == 0 && c7.w[4] == 1);
  // The same on R6xx (4 words, both high bytes in word 3).
  Stream c6;
  c6.add({dma::header(3, false, false, 16), 0x80, 0x40, 0});
  CHECK(check_dma_stream(r6, c6.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Ok);
  CHECK(c6.w[1] == 0x80000080u && c6.w[2] == 0x20000040u && c6.w[3] == 1);
  // Destination too small: 0x1000 bytes of buffer 1, 0x401 words.
  Stream c7big;
  c7big.add({dma::header(3, false, false, 0x401), 0, 0, 0, 0});
  CHECK(check_dma_stream(r7, c7big.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::OutOfBounds);

  // Tiled COPY, detile (tiled source = relocation 0, linear destination = relocation 1).
  Stream tc;
  tc.add({dma::header(3, true, false, 64), 0x2, 1u << 31, 0, 0, 0x100, 0});
  CHECK(check_dma_stream(r7, tc.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Ok);
  CHECK(tc.w[1] == (0x1'2000'0000ull >> 8) + 2 && tc.w[2] == (1u << 31) && tc.w[5] == 0x80000100u && tc.w[6] == 0);
  // Tile (linear source = relocation 0, tiled destination = relocation 1).
  Stream tl;
  tl.add({dma::header(3, true, false, 64), 0x2, 0, 0, 0, 0x100, 0});
  CHECK(check_dma_stream(r6, tl.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Ok);
  CHECK(tl.w[1] == (0x80000000ull >> 8) + 2 && tl.w[5] == 0x20000100u && tl.w[6] == 1);

  // CONSTANT_FILL (R7xx): destination high byte in bits 23:16 of word 3; other bits there kept.
  Stream f;
  f.add({dma::header(0xD, false, false, 4), 0x10, 0x12345678u, 0xFF000000u});
  CHECK(check_dma_stream(r7, f.view(), relocs({{0x3'0000'0000ull, 0x100}})).status == AmdR600DmaCheckStatus::Ok);
  CHECK(f.w[1] == 0x10 && f.w[2] == 0x12345678u && f.w[3] == (0xFF000000u | (3u << 16)));
  // An empty stream and a NOP-only stream.
  Stream empty;
  CHECK(check_dma_stream(r7, empty.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Ok);
  Stream nops;
  nops.add({dma::kNop, 0xF0001234u});
  CHECK(check_dma_stream(r6, nops.view(), relocs({})).status == AmdR600DmaCheckStatus::Ok);
}

void test_checker_refusals() {
  const AmdR600Chip r7 = AmdR600Chip::for_tests(Family::RV730, 0x9490);
  const AmdR600Chip r6 = AmdR600Chip::for_tests(Family::RV610, 0x94C1);
  const std::vector<AmdR600CsBuffer> bufs = {{0x1000000, 0x1000}, {0x2000000, 0x1000}};
  for (uint32_t command : {0x4u, 0x5u, 0x6u, 0x7u, 0x0u, 0x1u, 0x8u, 0xEu}) {
    Stream s;
    s.add({dma::header(command, false, false, 1), 0, 0, 0, 0, 0, 0, 0});
    const AmdR600DmaCheckResult r = check_dma_stream(r7, s.view(), relocs(bufs));
    CHECK(r.status == AmdR600DmaCheckStatus::BadCommand && r.word == s.w[0]);
  }
  Stream fill;
  fill.add({dma::header(0xD, false, false, 1), 0, 0, 0});
  CHECK(check_dma_stream(r6, fill.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::NotOnR6xx);
  Stream trunc;
  trunc.add({dma::header(2, false, false, 4), 0, 0, 1, 2});
  CHECK(check_dma_stream(r7, trunc.view(), relocs(bufs)).status == AmdR600DmaCheckStatus::Truncated);
  Stream norel;
  norel.add({dma::header(2, false, false, 1), 0, 0, 1, dma::header(3, false, false, 1), 0, 0, 0, 0});
  AmdR600DmaCheckResult r = check_dma_stream(r7, norel.view(), relocs({{0x1000000, 0x1000}}));
  CHECK(r.status == AmdR600DmaCheckStatus::NoRelocation && r.relocations == 1);
  // Patching past 40 bits.
  Stream top;
  top.add({dma::header(2, false, false, 1), 0x0, 0, 1});
  CHECK(check_dma_stream(r7, top.view(), relocs({{(1ull << 40) - 2, 0x1000}})).status == AmdR600DmaCheckStatus::OutOfBounds);
  CHECK(dma_check_status_name(AmdR600DmaCheckStatus::OutOfBounds)[0] != 0);
}

// Every prefix of a valid stream is either accepted (it ends between packets) or refused as truncated, and random bit flips never
// read or write outside the IB (ASan) and never patch outside the relocated buffers.
void test_checker_truncation_and_bit_flips() {
  const AmdR600Chip r7 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  const std::vector<AmdR600CsBuffer> bufs = {{0x1000000, 0x10000}, {0x2000000, 0x10000}, {0x3000000, 0x10000}, {0x4000000, 0x10000}};
  Stream base;
  base.add({dma::header(2, false, false, 2), 0x100, 0, 7, 8});
  base.add({dma::header(3, false, false, 16), 0x80, 0x40, 0, 0});
  base.add({dma::header(0xD, false, false, 4), 0x10, 0x1, 0});
  base.add({dma::kNop});
  const std::vector<uint32_t> boundaries = {0, 5, 10, 14, 15};
  for (uint32_t n = 0; n <= base.w.size(); ++n) {
    std::vector<uint32_t> prefix(base.w.begin(), base.w.begin() + n);
    const AmdR600DmaCheckResult r = check_dma_stream(r7, ArrayView<uint32_t>(prefix.data(), prefix.size()), relocs(bufs));
    bool boundary = false;
    for (uint32_t b : boundaries) boundary |= b == n;
    CHECK(r.status == (boundary ? AmdR600DmaCheckStatus::Ok : AmdR600DmaCheckStatus::Truncated));
  }
  uint32_t seed = 12345;
  uint32_t ok = 0;
  for (uint32_t round = 0; round < 20000; ++round) {
    std::vector<uint32_t> s = base.w;
    for (uint32_t k = 0; k < 3; ++k) {
      seed = seed * 1103515245u + 12345u;
      const uint32_t word = (seed >> 8) % s.size();
      seed = seed * 1103515245u + 12345u;
      s[word] ^= 1u << ((seed >> 16) & 31);
    }
    const AmdR600DmaCheckResult r = check_dma_stream(r7, ArrayView<uint32_t>(s.data(), s.size()), relocs(bufs));
    ok += r.status == AmdR600DmaCheckStatus::Ok;
    CHECK(r.relocations <= bufs.size());
  }
  CHECK(ok > 0);
}

}  // namespace

int main() {
  test_cp_dma();
  for (Family family : {Family::RV610, Family::RV670, Family::RV770, Family::RV740}) {
    test_ring_init_and_start(family);
    test_ring_and_ib_tests(family);
    test_copies_and_fills(family);
  }
  test_checker_accepts_and_patches();
  test_checker_refusals();
  test_checker_truncation_and_bit_flips();
  if (g_failed) {
    printf("AmdR600DmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600DmaTest: all passed\n");
  return 0;
}
