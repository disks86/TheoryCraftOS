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

// The PM4 packets of docs/Hardware/AMD/EvergreenNorthernIslands.md 10.2, 10.5 and 10.6 as exact words (CP_DMA copy, clear and GDS
// load with chunking, SET_APPEND_CNT, the IB call of both paths with both bookkeeping forms, the fences of both paths with and without
// the event slot, MEM_SEMAPHORE, the Cayman VM flush) and every refusal; the GFX ring's pointer registers with the posting read (6.2);
// and the ring test and the IB test through RadeonKmsCore's scheduler against the CP model of FakeAmdEvergreenEngines.hpp.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenSubmitBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSubmit.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using amd_radeon::RingIndex;
using drivertest::DmaArena;
using drivertest::FakeAmdEvergreenSubmitBoard;
using drivertest::WordSink;
using W = std::vector<uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}
constexpr uint16_t kCypress = 0x6898, kCayman = 0x6718;

void test_cp_dma() {
  WordSink s;
  CHECK(pm4::emit_cp_dma_copy(s, 0x12'0000'1000ull, 0x34'5678'9000ull, 0x100));
  CHECK(s.w == W({0xC0044100u, 0x56789000u, 0x80000034u, 0x00001000u, 0x12u, 0x100u, 0xC0004200u, 0}));
  CHECK(pm4::cp_dma_words(0x100) == s.w.size());

  // 5 MiB: three chunks of (1 << 21) - 8 bytes at most, CP_SYNC on the last only.
  WordSink big;
  const uint64_t bytes = 5u << 20;
  CHECK(pm4::emit_cp_dma_copy(big, 0x1000, 0xFF'0000'0000ull, bytes));
  CHECK(big.w.size() == pm4::cp_dma_words(bytes) && pm4::cp_dma_chunks(bytes) == 3);
  uint64_t moved = 0;
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t* p = big.w.data() + 6 * k;
    CHECK(p[0] == 0xC0044100u && p[1] == static_cast<uint32_t>(moved) && (p[2] & 0xFF) == 0xFF);
    CHECK((p[2] >> 31) == (k == 2 ? 1u : 0u) && p[3] == 0x1000u + moved);
    moved += p[5];
  }
  CHECK(moved == bytes && big.w[18] == 0xC0004200u);

  WordSink clear;
  CHECK(pm4::emit_cp_dma_clear(clear, 0xAB'0000'0010ull, 0xDEADBEEF, 64));
  CHECK(clear.w == W({0xC0044100u, 0xDEADBEEFu, 0x80000000u | (2u << 29), 0x10u, 0xABu, 64u, 0xC0004200u, 0}));

  WordSink gds;
  CHECK(pm4::emit_cp_dma_gds_load(gds, 0x2'0000'1000ull, 1, 3));
  CHECK(gds.w == W({0xC0044100u, 0x1000u, 0x80100002u, 4u, 0u, (1u << 27) | 12u}));

  WordSink none;
  CHECK(!pm4::emit_cp_dma_copy(none, 0, 0x1000, 0));
  CHECK(!pm4::emit_cp_dma_copy(none, (1ull << 40) - 4, 0x1000, 8));
  CHECK(!pm4::emit_cp_dma_copy(none, 0x1000, 1ull << 40, 4));
  CHECK(!pm4::emit_cp_dma_copy(none, 0, 0x1000, 1ull << 32));
  CHECK(!pm4::emit_cp_dma_clear(none, 0x1000, 0, 6));
  CHECK(!pm4::emit_cp_dma_clear(none, 0x1002, 0, 8));
  CHECK(!pm4::emit_cp_dma_gds_load(none, 0x1000, 0, 0));
  CHECK(!pm4::emit_cp_dma_gds_load(none, 0x1000, 10, 3));
  CHECK(!pm4::emit_cp_dma_gds_load(none, 0x1002, 0, 1));
  CHECK(none.w.empty());
}

void test_set_append_cnt() {
  WordSink s;
  CHECK(pm4::emit_set_append_cnt(s, 2, pm4::AppendSource::Memory, 0xAB'1234'5678ull));
  CHECK(s.w == W({0xC0027500u, 0x01CD0003u, 0x12345678u, 0xABu}));
  WordSink d;
  CHECK(pm4::emit_set_append_cnt(d, 11, pm4::AppendSource::Data, 77));
  CHECK(d.w == W({0xC0027500u, 0x01D60000u, 77u, 0u}));
  WordSink none;
  CHECK(!pm4::emit_set_append_cnt(none, 12, pm4::AppendSource::Data, 0));
  CHECK(!pm4::emit_set_append_cnt(none, 0, pm4::AppendSource::Memory, 0x1002));
  CHECK(!pm4::emit_set_append_cnt(none, 0, pm4::AppendSource::Gds, 1ull << 32));
  CHECK(none.w.empty());
}

void test_ib_call() {
  pm4::IbCallConfig eg;
  eg.big_endian = false;
  eg.next_rptr_address = 0x12'0000'0100ull;
  WordSink s;
  CHECK(pm4::emit_ib_call(s, eg, 40, 0x34'0000'2000ull, 16, 0));
  CHECK(s.w == W({0xC0001800u, 1, 0xC0033D00u, 0x100u, 0x12u | (1u << 18), 40 + 5 + 4, 0, 0xC0023200u, 0x2000u, 0x34u, 16}));
  CHECK(s.w.size() == pm4::ib_call_words(eg));

  eg.big_endian = true;   // 6.5: bit 1 of the low address word on the Evergreen path
  WordSink be;
  CHECK(pm4::emit_ib_call(be, eg, 0, 0x2000, 16, 0) && be.w[8] == 0x2002u);

  pm4::IbCallConfig scratch;
  scratch.big_endian = false;
  scratch.rptr_save_register = reg::eg::kScratchReg1;
  WordSink sc;
  CHECK(pm4::emit_ib_call(sc, scratch, 100, 0x2000, 8, 0));
  CHECK(sc.w == W({0xC0001800u, 1, 0xC0016800u, (0x8504u - 0x8000u) / 4, 100 + 3 + 4, 0xC0023200u, 0x2000u, 0, 8}));

  pm4::IbCallConfig cayman;
  cayman.cayman = true;
  cayman.big_endian = true;   // no swap bit on the Cayman path
  cayman.next_rptr_address = 0x100;
  WordSink c;
  CHECK(pm4::emit_ib_call(c, cayman, 10, 0x5000, 32, 3));
  CHECK(c.w == W({0xC0001800u, 1, 0xC0033D00u, 0x100u, 1u << 18, 10 + 5 + 4 + 8, 0, 0xC0023200u, 0x5000u, 0, 32u | (3u << 24),
                  0xC0034300u, 0x88900000u, 0xFFFFFFFFu, 0, (3u << 24) | 10}));
  CHECK(c.w.size() == pm4::ib_call_words(cayman));

  WordSink none;
  CHECK(!pm4::emit_ib_call(none, eg, 0, 0x2002, 8, 0));
  CHECK(!pm4::emit_ib_call(none, eg, 0, 0x2000, 0, 0));
  CHECK(!pm4::emit_ib_call(none, eg, 0, 0x2000, 0x100000, 0));
  CHECK(!pm4::emit_ib_call(none, eg, 0, 0x2000, 8, 1));        // no VMID before Cayman
  CHECK(!pm4::emit_ib_call(none, cayman, 0, 0x2000, 8, 16));
  CHECK(!pm4::emit_ib_call(none, cayman, 0, 1ull << 40, 8, 0));
  pm4::IbCallConfig bad = scratch;
  bad.rptr_save_register = 0x28000;
  CHECK(!pm4::emit_ib_call(none, bad, 0, 0x2000, 8, 0));
  CHECK(none.w.empty());
}

void test_fences() {
  pm4::FenceConfig eg;
  eg.fence_address = 0x12'0000'0C00ull;
  WordSink s;
  CHECK(pm4::emit_fence(s, eg, 0x1234));
  CHECK(s.w == W({0xC0034300u, 0x09900000u, 0xFFFFFFFFu, 0, 10, 0xC0044700u, 0x514u, 0xC00u, 0x12u | (1u << 29) | (2u << 24), 0x1234, 0}));
  CHECK(s.w.size() == pm4::fence_words(eg));

  pm4::FenceConfig cayman = eg;
  cayman.cayman = true;
  WordSink c;
  CHECK(pm4::emit_fence(c, cayman, 7));
  CHECK(c.w[1] == 0x88900000u && c.w.size() == 11 && c.w[9] == 7);

  pm4::FenceConfig scratch;
  scratch.fence_scratch_register = reg::eg::kScratchReg2;
  WordSink sc;
  CHECK(pm4::emit_fence(sc, scratch, 99));
  CHECK(sc.w == W({0xC0034300u, 0x09900000u, 0xFFFFFFFFu, 0, 10, 0xC0004600u, 0x16u, 0xC0016800u, 0x10u, (1u << 15) | (1u << 17),
                   0xC0016800u, (0x8508u - 0x8000u) / 4, 99, 0x0000304Au, 0x80000000u}));
  CHECK(sc.w.size() == pm4::fence_words(scratch));

  WordSink none;
  pm4::FenceConfig bad = eg;
  bad.fence_address = 0x1002;
  CHECK(!pm4::emit_fence(none, bad, 1));
  bad.fence_address = 1ull << 40;
  CHECK(!pm4::emit_fence(none, bad, 1));
  pm4::FenceConfig cayman_scratch = scratch;
  cayman_scratch.cayman = true;   // the Cayman path has only the event form
  CHECK(!pm4::emit_fence(none, cayman_scratch, 1));
  pm4::FenceConfig wrong_register;
  wrong_register.fence_scratch_register = 0x8520;
  CHECK(!pm4::emit_fence(none, wrong_register, 1));
  CHECK(none.w.empty());
}

void test_semaphore_and_vm_flush() {
  WordSink s;
  CHECK(pm4::emit_semaphore(s, 0x12'3456'7808ull, false));
  CHECK(pm4::emit_semaphore(s, 0x12'3456'7808ull, true));
  CHECK(s.w == W({0xC0013900u, 0x34567808u, 0x12u | 0xC0000000u, 0xC0013900u, 0x34567808u, 0x12u | 0xE0000000u | (1u << 12)}));
  WordSink v;
  CHECK(pm4::emit_vm_flush(v, 3, 0x12'3456'7000ull));
  CHECK(v.w == W({0x00000552u, 0x01234567u, 0x00001520u, 1, 0x0000051Eu, 8, 0xC0053C00u, 0, 0x51Eu, 0, 0, 0, 0x20, 0xC0004200u, 0}));
  CHECK(v.w.size() == pm4::kVmFlushWords);
  WordSink none;
  CHECK(!pm4::emit_semaphore(none, 0x1004, false));
  CHECK(!pm4::emit_vm_flush(none, 8, 0x1000));
  CHECK(!pm4::emit_vm_flush(none, 0, 0x1800));
  CHECK(none.w.empty());
}

void test_gfx_ring_pointers() {
  FakeAmdEvergreenSubmitBoard eg(chip(kCypress));
  AmdEvergreenGfxRing ring0(eg.gpu.hw, 0, eg.writeback());
  eg.words[1024 / 4] = 0x55;
  eg.gpu.mmio.poke(0x8700, 0x66);
  CHECK(ring0.read_rptr() == 0x55);
  AmdEvergreenGfxRing no_wb(eg.gpu.hw, 0, ArrayView<uint32_t>());
  CHECK(no_wb.read_rptr() == 0x66);
  eg.cp.stalled = true;
  ring0.write_wptr(0x40);
  CHECK(eg.gpu.mmio.writes_to(0xC114) == std::vector<uint64_t>{0x40} && eg.gpu.mmio.read_count(0xC114) == 1);
  ring0.hdp_flush_register();
  CHECK(eg.gpu.mmio.writes_to(0x5480) == std::vector<uint64_t>{1});

  FakeAmdEvergreenSubmitBoard cm(chip(kCayman));
  cm.cp.stalled = true;
  AmdEvergreenGfxRing ring1(cm.gpu.hw, 1, cm.writeback());
  AmdEvergreenGfxRing ring2(cm.gpu.hw, 2, cm.writeback());
  cm.gpu.mmio.poke(0x86FC, 9);
  cm.gpu.mmio.poke(0x86F8, 11);
  CHECK(ring1.read_rptr() == 9 && ring2.read_rptr() == 11);   // only ring 0 has the mirror
  ring1.write_wptr(3);
  ring2.write_wptr(4);
  CHECK(cm.gpu.mmio.peek(0xC190) == 3 && cm.gpu.mmio.read_count(0xC190) == 1);
  CHECK(cm.gpu.mmio.peek(0xC1A4) == 4 && cm.gpu.mmio.read_count(0xC1A4) == 1);
}

CpRings board_rings(FakeAmdEvergreenSubmitBoard& b) {
  CpRings r;
  r.ring_address[0] = b.gpu_address(FakeAmdEvergreenSubmitBoard::kGfxRing);
  r.ring_address[1] = r.ring_address[2] = r.ring_address[0];
  r.ring_bytes[0] = r.ring_bytes[1] = r.ring_bytes[2] = FakeAmdEvergreenSubmitBoard::kGfxRingBytes;
  r.writeback_address = b.gpu_address(FakeAmdEvergreenSubmitBoard::kWb);
  return r;
}

void ring_and_ib_tests(uint16_t device) {
  FakeAmdEvergreenSubmitBoard b(chip(device));
  CHECK(cp_resume(b.gpu.hw, board_rings(b)));
  AmdEvergreenGfxRing pointers(b.gpu.hw, 0, b.writeback());
  amd_radeon::AmdRadeonRing ring(pointers);
  CHECK(ring.init(b.view(FakeAmdEvergreenSubmitBoard::kGfxRing, FakeAmdEvergreenSubmitBoard::kGfxRingBytes),
                  AmdEvergreenGfxRing::kNopWord, AmdEvergreenGfxRing::kAlignWords));
  AmdEvergreenGfxScratch scratch(b.gpu.mmio, reg::eg::kScratchReg0);
  CHECK(amd_radeon::run_ring_test(ring, scratch, b.gpu.time) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.gpu.mmio.peek(0x8500) == amd_radeon::ring_test::kWritten);
  CHECK(b.gpu.mmio.peek(0xC114) == 16 && b.word(1024) == 16);   // padded to 16 with type-2 words, rptr mirrored
  CHECK(b.word(FakeAmdEvergreenSubmitBoard::kGfxRing + 12) == pm4::kType2Nop);

  DmaArena arena(1ull << 20);
  amd_radeon::AmdRadeonIbPool pool(arena);
  CHECK(pool.init(b.view(FakeAmdEvergreenSubmitBoard::kPool, amd_radeon::ib_pool::kBytes), b.gpu_address(FakeAmdEvergreenSubmitBoard::kPool)));
  RingPacketConfig config;
  config.writeback_address = b.gpu_address(FakeAmdEvergreenSubmitBoard::kWb);
  AmdEvergreenRingPackets packets(b.gpu.chip, config);
  CHECK(packets.ib_words(RingIndex::Gfx) + packets.fence_words(RingIndex::Gfx) <= amd_radeon::AmdRadeonScheduler::kIbRingWords);
  amd_radeon::AmdRadeonScheduler scheduler(b.gpu.chip.radeon(), packets, pool, nullptr);
  AmdEvergreenFenceSource source(ring, pointers, b.gpu.time, b.writeback(), RingIndex::Gfx);
  amd_radeon::AmdRadeonFenceRing fences(source);
  b.cp.on_interrupt = [&fences] { (void)fences.process(); };
  scheduler.attach(RingIndex::Gfx, ring, fences);
  const uint32_t start = ring.wptr();
  CHECK(amd_radeon::run_ib_test(scheduler, pool, RingIndex::Gfx, scratch) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.cp.ibs() == 1 && b.cp.interrupts() == 1 && b.cp.bad_addresses() == 0 && packets.refused() == 0);
  CHECK(fences.last_complete() == 1 && b.word(3072) == 1);
  // The bookkeeping slot holds the ring position after the call: MODE_CONTROL (2) + MEM_WRITE (5) + IB (4) [+ 8 on Cayman].
  const bool cayman = b.gpu.chip.cayman_path();
  CHECK(b.word(256) == start + 2 + 5 + 4 + (cayman ? 8u : 0u));
  CHECK(b.word(FakeAmdEvergreenSubmitBoard::kGfxRing + 4 * start) == 0xC0001800u);
  CHECK(b.cp.skipped(0x43) == (cayman ? 2u : 1u));   // SURFACE_SYNC after the IB (Cayman) and in the fence
  scheduler.detach(RingIndex::Gfx);

  // The lockup test: the read pointer does not move for the lockup timeout while a fence is waited for.
  b.cp.stalled = true;
  source.set_lockup_timeout(1'000'000);
  CHECK(ring.try_allocate(pm4::kSetConfigRegWords) == amd_radeon::RingStatus::Ok);
  scratch.emit_scratch_write(ring, 1);
  ring.commit(false);
  CHECK(!source.locked_up());
  b.gpu.time.advance(500'000);
  CHECK(!source.locked_up());
  b.gpu.time.advance(600'000);
  CHECK(source.locked_up());

  // Without a CP the ring test runs out after 100 ms.
  FakeAmdEvergreenSubmitBoard dead(chip(device));
  dead.cp.stalled = true;
  CHECK(cp_resume(dead.gpu.hw, board_rings(dead)));
  AmdEvergreenGfxRing dead_pointers(dead.gpu.hw, 0, dead.writeback());
  amd_radeon::AmdRadeonRing dead_ring(dead_pointers);
  CHECK(dead_ring.init(dead.view(FakeAmdEvergreenSubmitBoard::kGfxRing, FakeAmdEvergreenSubmitBoard::kGfxRingBytes),
                       AmdEvergreenGfxRing::kNopWord, AmdEvergreenGfxRing::kAlignWords));
  AmdEvergreenGfxScratch dead_scratch(dead.gpu.mmio, reg::eg::kScratchReg0);
  const uint64_t before = dead.gpu.time.total_delay_us();
  CHECK(amd_radeon::run_ring_test(dead_ring, dead_scratch, dead.gpu.time) == amd_radeon::RingTestStatus::TimedOut);
  CHECK(dead.gpu.time.total_delay_us() - before >= amd_radeon::ring_test::kRingTimeoutUs);
}

void test_scratch_fence_path() {
  // Evergreen without write-back: the fence is the scratch form and the fence source reads the register.
  FakeAmdEvergreenSubmitBoard b(chip(kCypress));
  CpRings r = board_rings(b);
  r.writeback = false;
  CHECK(cp_resume(b.gpu.hw, r));
  AmdEvergreenGfxRing pointers(b.gpu.hw, 0, ArrayView<uint32_t>());
  amd_radeon::AmdRadeonRing ring(pointers);
  CHECK(ring.init(b.view(FakeAmdEvergreenSubmitBoard::kGfxRing, FakeAmdEvergreenSubmitBoard::kGfxRingBytes), AmdEvergreenGfxRing::kNopWord,
                  AmdEvergreenGfxRing::kAlignWords));
  RingPacketConfig config;
  config.fence_scratch_register = reg::eg::kScratchReg3;
  AmdEvergreenRingPackets packets(b.gpu.chip, config);
  AmdEvergreenFenceSource source(ring, pointers, b.gpu.time, ArrayView<uint32_t>(), RingIndex::Gfx, &b.gpu.mmio, reg::eg::kScratchReg3);
  CHECK(ring.try_allocate(packets.fence_words(RingIndex::Gfx)) == amd_radeon::RingStatus::Ok);
  packets.emit_fence(ring, RingIndex::Gfx, 5);
  ring.commit(false);
  CHECK(packets.refused() == 0 && source.read_fence_slot() == 5 && b.gpu.mmio.peek(0xC128) == 0x80000000u);
  CHECK(b.word(1024) == 0);   // RB_NO_UPDATE: no read-pointer mirror

  // Refusals: no slot and no register, a constant-engine IB, a VM flush on the Evergreen path, a ring the chip has not.
  AmdEvergreenRingPackets bare(b.gpu.chip, RingPacketConfig{});
  CHECK(ring.try_allocate(32) == amd_radeon::RingStatus::Ok);
  const uint32_t at = ring.wptr();
  bare.emit_fence(ring, RingIndex::Gfx, 1);
  amd_radeon::IbCall constant;
  constant.address = 0x1000;
  constant.words = 4;
  constant.constant = true;
  bare.emit_ib(ring, RingIndex::Gfx, constant);
  bare.emit_vm_flush(ring, RingIndex::Gfx, 1, 0x1000);
  amd_radeon::IbCall plain;
  plain.address = 0x1000;
  plain.words = 4;
  bare.emit_ib(ring, RingIndex::Dma1, plain);   // no second DMA engine before Cayman
  bare.emit_ib(ring, RingIndex::Uvd, plain);
  CHECK(!bare.emit_semaphore(ring, RingIndex::Uvd, 0x1000, false));
  CHECK(bare.refused() == 5 && ring.wptr() == at);
  ring.undo();
}

}  // namespace

int main() {
  test_cp_dma();
  test_set_append_cnt();
  test_ib_call();
  test_fences();
  test_semaphore_and_vm_flush();
  test_gfx_ring_pointers();
  ring_and_ib_tests(kCypress);
  ring_and_ib_tests(kCayman);
  test_scratch_fence_path();
  if (g_failed) {
    printf("AmdEvergreenSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenSubmitTest: all passed\n");
  return 0;
}
