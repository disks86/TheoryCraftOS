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

// The DMA engines of docs/Hardware/AMD/EvergreenNorthernIslands.md 10.8: every packet as exact words and its refusals, the resume
// sequence of both paths and both engines register by register, stop, the pointer registers in bytes, the ring and IB tests through
// RadeonKmsCore's scheduler against the DMA model (next-rptr WRITE, NOPs to (wptr & 7) == 5, the IB packet, FENCE, TRAP, the HDP
// flush), semaphores and the VM flush through the packet router, and VM page-table update IBs run by the model and compared entry by
// entry, with every IB size too small.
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
using drivertest::FakeRegisterWrite;
using drivertest::WordSink;
using W = std::vector<uint32_t>;
using V = std::vector<uint64_t>;
using Board = FakeAmdEvergreenSubmitBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}
constexpr uint16_t kCypress = 0x6898, kSumo = 0x9640, kCayman = 0x6718;

void test_packets() {
  WordSink s;
  const uint32_t data[2] = {0x11, 0x22};
  CHECK(dma::emit_write(s, 0xAB'0000'1004ull, ArrayView<const uint32_t>(data)));
  CHECK(s.w == W({0x20000002u, 0x1004u, 0xABu, 0x11, 0x22}));

  WordSink c;
  CHECK(dma::emit_copy(c, 0x12'0000'0000ull, 0x34'0000'0100ull, 0x400));
  CHECK(c.w == W({0x30000100u, 0, 0x100u, 0x12u, 0x34u}));
  WordSink split;
  const uint64_t bytes = (uint64_t{dma::kMaxBufferCopyWords} + 10) * 4;
  CHECK(dma::emit_copy(split, 0x1000, 0x10'0000'0000ull, bytes) && split.w.size() == dma::copy_words(bytes));
  CHECK(split.w[0] == 0x300FFFFFu && split.w[5] == 0x3000000Au && split.w[6] == 0x1000u + dma::kMaxBufferCopyWords * 4);
  CHECK(split.w[7] == dma::kMaxBufferCopyWords * 4 && split.w[9] == 0x10u);
  WordSink vm;
  CHECK(dma::emit_copy(vm, 0, 0x1000, bytes, dma::kMaxVmCopyWords) && vm.w[0] == 0x300FFFFEu && vm.w[5] == 0x3000000Bu);

  WordSink f;
  CHECK(dma::emit_constant_fill(f, 0xCD'0000'0040ull, 0xA5A5A5A5u, 64));
  CHECK(f.w == W({0xD0000010u, 0x40u, 0xA5A5A5A5u, 0xCDu << 16}));

  WordSink ib;
  CHECK(dma::emit_ib_packet(ib, false, 0x12'0000'0020ull, 40, 0));
  CHECK(dma::emit_ib_packet(ib, true, 0x40, 8, 5));
  CHECK(ib.w == W({0x40000000u, 0x20u, (40u << 12) | 0x12u, 0x40500000u, 0x40u, 8u << 12}));

  WordSink sem;
  CHECK(dma::emit_semaphore(sem, 0x12'0000'0008ull, false) && dma::emit_semaphore(sem, 0x10, true));
  CHECK(sem.w == W({0x50400000u, 0x8u, 0x12u, 0x50000000u, 0x10u, 0}));

  WordSink fence;
  CHECK(dma::emit_fence(fence, 0x12'0000'0C0Cull, 77));
  CHECK(fence.w == W({0x60000000u, 0xC0Cu, 0x12u, 77, 0x70000000u, 0x90000000u, 0x000F1520u, 1}) && fence.w.size() == dma::kFenceWords);

  WordSink flush;
  CHECK(dma::emit_vm_flush(flush, 2, 0x5'0000'3000ull));
  CHECK(flush.w == W({0x90000000u, 0x000F0551u, 0x500003u, 0x90000000u, 0x000F1520u, 1, 0x90000000u, 0x000F051Eu, 4,
                      0x98000000u, 0x0FF0051Eu, 0, 0}));
  CHECK(flush.w.size() == dma::kVmFlushWords);

  WordSink pte;
  CHECK(dma::emit_pte_pde(pte, 0x12'0000'0100ull, 0x8000'1000ull, 4, 4096, 0x63));
  CHECK(pte.w == W({0x24200008u, 0x100u, 0x12u, 0x63u, 0, 0x80001000u, 0, 4096, 0}));

  WordSink none;
  const uint32_t one[1] = {1};
  CHECK(!dma::emit_write(none, 0x1002, ArrayView<const uint32_t>(one)));
  CHECK(!dma::emit_write(none, 0x1000, ArrayView<const uint32_t>()));
  CHECK(!dma::emit_write(none, (1ull << 40) - 2, ArrayView<const uint32_t>(one)));
  CHECK(!dma::emit_copy(none, 0, 0x1000, 6));
  CHECK(!dma::emit_copy(none, 0, 0x1000, 0));
  CHECK(!dma::emit_copy(none, 2, 0x1000, 4));
  CHECK(!dma::emit_copy(none, 0, (1ull << 40) - 4, 8));
  CHECK(!dma::emit_constant_fill(none, 0x1000, 0, 2));
  CHECK(!dma::emit_ib_packet(none, false, 0x1010, 4, 0));
  CHECK(!dma::emit_ib_packet(none, false, 0x1000, 4, 1));
  CHECK(!dma::emit_ib_packet(none, true, 0x1000, 0, 0));
  CHECK(!dma::emit_ib_packet(none, true, 0x1000, 0x100000, 0));
  CHECK(!dma::emit_semaphore(none, 0x1004, true));
  CHECK(!dma::emit_fence(none, 0x1002, 1));
  CHECK(!dma::emit_srbm_write(none, 0x40000, 1));
  CHECK(!dma::emit_srbm_read(none, 0x1002, 0, 0));
  CHECK(!dma::emit_vm_flush(none, 8, 0x1000));
  CHECK(!dma::emit_pte_pde(none, 0x1004, 0, 1, 0, 0));
  CHECK(!dma::emit_pte_pde(none, 0x1000, 0, 0, 0, 0));
  CHECK(none.w.empty());

  CHECK(dma::ib_call_words(0, true) == 4 + 1 + 3 && dma::ib_call_words(5, false) == 3 && dma::ib_call_words(6, false) == 10);
}

DmaRingSetup setup(Board& b, uint32_t engine) {
  DmaRingSetup s;
  s.engine = engine;
  s.ring_address = b.gpu_address(engine == 0 ? Board::kDma0Ring : Board::kDma1Ring);
  s.ring_bytes = Board::kDmaRingBytes;
  s.writeback_address = b.gpu_address(Board::kWb);
  return s;
}

void test_resume() {
  CHECK(dma_ring_control(64u << 10) == 0x1C && dma_ring_control(4096) == 0x14);
  Board eg(chip(kCypress));
  eg.gpu.mmio.poke(0xD02C, 0xFFFFFFFFu);
  const uint64_t from = eg.gpu.mmio.write_count();
  CHECK(dma_resume(eg.gpu.hw, setup(eg, 0)));
  const uint32_t wb_lo = static_cast<uint32_t>(Board::kBase + 1792), wb_hi = static_cast<uint32_t>((Board::kBase + 1792) >> 32);
  const uint32_t base = static_cast<uint32_t>((Board::kBase + Board::kDma0Ring) >> 8);
  CHECK(eg.gpu.mmio.wrote_exactly({{0xD044, 0}, {0xD048, 0}, {0xD000, 0x1C}, {0xD008, 0}, {0xD00C, 0}, {0xD01C, wb_hi},
                                          {0xD020, wb_lo}, {0xD004, base}, {0xD024, 1}, {0xD02C, 0xEFFFFFFFu}, {0xD0BC, 1}, {0xD00C, 0},
                                          {0xD000, 0x101D}}, from));
  CHECK(!dma_resume(eg.gpu.hw, setup(eg, 1)));   // one engine before Cayman
  DmaRingSetup bad = setup(eg, 0);
  bad.ring_bytes = 3000;
  CHECK(!dma_resume(eg.gpu.hw, bad));
  bad.ring_bytes = 512u << 10;
  CHECK(!dma_resume(eg.gpu.hw, bad));
  bad = setup(eg, 0);
  bad.ring_address += 0x80;
  CHECK(!dma_resume(eg.gpu.hw, bad));
  bad = setup(eg, 0);
  bad.writeback_address += 4;
  CHECK(!dma_resume(eg.gpu.hw, bad));

  // Fusion (Evergreen path) also writes DMA_MODE; without write-back the slot address is written all the same.
  Board fusion(chip(kSumo));
  DmaRingSetup nowb = setup(fusion, 0);
  nowb.writeback = false;
  CHECK(dma_resume(fusion.gpu.hw, nowb));
  CHECK(fusion.gpu.mmio.peek(0xD0BC) == 1 && fusion.gpu.mmio.peek(0xD000) == 0x1D && fusion.gpu.mmio.peek(0xD020) == wb_lo);

  Board cm(chip(kCayman));
  CHECK(dma_resume(cm.gpu.hw, setup(cm, 0)) && dma_resume(cm.gpu.hw, setup(cm, 1)));
  CHECK(cm.gpu.mmio.writes_to(0xD0BC).empty() && cm.gpu.mmio.writes_to(0xD8BC).empty());
  CHECK(cm.gpu.mmio.peek(0xD024) == 0x80000001u && cm.gpu.mmio.peek(0xD824) == 0x80000001u);
  CHECK(cm.gpu.mmio.peek(0xD820) == static_cast<uint32_t>(Board::kBase + 2304) && cm.gpu.mmio.peek(0xD800) == 0x101D);
  dma_stop(cm.gpu.hw);
  CHECK(cm.gpu.mmio.peek(0xD000) == 0x101C && cm.gpu.mmio.peek(0xD800) == 0x101C);
  dma_stop(eg.gpu.hw);
  CHECK(eg.gpu.mmio.peek(0xD000) == 0x101C && eg.gpu.mmio.writes_to(0xD800).empty());
  dma_stop_engine(eg.gpu.hw, 1);   // refused before Cayman
  CHECK(eg.gpu.mmio.writes_to(0xD800).empty());
}

void test_pointers() {
  Board b(chip(kCayman));
  b.dma1.stalled = true;
  AmdEvergreenDmaRing with_wb(b.gpu.mmio, 1, b.writeback());
  AmdEvergreenDmaRing without(b.gpu.mmio, 1, ArrayView<uint32_t>());
  b.words[2304 / 4] = 64;
  b.gpu.mmio.poke(0xD808, 0x40000 | 128);   // bits above the mask ignored
  CHECK(with_wb.read_rptr() == 16 && without.read_rptr() == 32);
  with_wb.write_wptr(0x10001);   // the word pointer becomes a masked byte offset
  CHECK(b.gpu.mmio.peek(0xD80C) == ((0x10001u << 2) & 0x3FFFC));
}

void ring_and_ib_tests(uint16_t device, uint32_t engine) {
  Board b(chip(device));
  drivertest::FakeAmdEvergreenDma& model = engine == 0 ? b.dma0 : b.dma1;
  CHECK(dma_resume(b.gpu.hw, setup(b, engine)));
  AmdEvergreenDmaRing pointers(b.gpu.mmio, engine, b.writeback());
  amd_radeon::AmdRadeonRing ring(pointers);
  CHECK(ring.init(b.view(engine == 0 ? Board::kDma0Ring : Board::kDma1Ring, Board::kDmaRingBytes), AmdEvergreenDmaRing::kNopWord,
                  AmdEvergreenDmaRing::kAlignWords));
  AmdEvergreenDmaScratch scratch(b.writeback(), b.gpu_address(Board::kWb), engine);
  const uint32_t slot = engine == 0 ? 3588 : 3592, rptr_slot = engine == 0 ? 1792 : 2304;
  CHECK(amd_radeon::run_ring_test(ring, scratch, b.gpu.time) == amd_radeon::RingTestStatus::Passed);
  CHECK(b.word(slot) == amd_radeon::ring_test::kWritten && b.word(rptr_slot) == 32);
  const uint32_t ring_base = engine == 0 ? Board::kDma0Ring : Board::kDma1Ring;
  CHECK(b.word(ring_base) == 0x20000001u && b.word(ring_base + 4) == static_cast<uint32_t>(Board::kBase + slot));
  for (uint32_t i = 4; i < 8; ++i) CHECK(b.word(ring_base + 4 * i) == dma::kNop);

  DmaArena arena(1ull << 20);
  amd_radeon::AmdRadeonIbPool pool(arena);
  CHECK(pool.init(b.view(Board::kPool, amd_radeon::ib_pool::kBytes), b.gpu_address(Board::kPool)));
  RingPacketConfig config;
  config.writeback_address = b.gpu_address(Board::kWb);
  AmdEvergreenRingPackets packets(b.gpu.chip, config);
  const RingIndex index = engine == 0 ? RingIndex::Dma0 : RingIndex::Dma1;
  CHECK(packets.ib_words(index) + packets.fence_words(index) <= amd_radeon::AmdRadeonScheduler::kIbRingWords);
  amd_radeon::AmdRadeonScheduler scheduler(b.gpu.chip.radeon(), packets, pool, nullptr);
  AmdEvergreenFenceSource source(ring, pointers, b.gpu.time, b.writeback(), index);
  amd_radeon::AmdRadeonFenceRing fences(source);
  model.on_trap = [&fences] { (void)fences.process(); };
  scheduler.attach(index, ring, fences);
  const uint32_t start = ring.wptr();
  CHECK(start == 8);
  CHECK(amd_radeon::run_ib_test(scheduler, pool, index, scratch) == amd_radeon::RingTestStatus::Passed);
  CHECK(model.ibs() == 1 && model.traps() == 1 && model.unknown() == 0 && model.bad_addresses() == 0 && packets.refused() == 0);
  const uint32_t fence_slot = 3072 + 4 * static_cast<uint32_t>(index), next_slot = 256 + 4 * static_cast<uint32_t>(index);
  CHECK(fences.last_complete() == 1 && b.word(fence_slot) == 1);
  // next-rptr WRITE at 8..11, NOP at 12, the IB packet at 13..15, FENCE, TRAP, HDP flush.
  const uint32_t* w = b.words.data() + (ring_base + 4 * start) / 4;
  CHECK(w[0] == 0x20000001u && w[1] == static_cast<uint32_t>(Board::kBase + next_slot) && w[3] == 16 && b.word(next_slot) == 16);
  CHECK(w[4] == dma::kNop);
  CHECK(w[5] == 0x40000000u && w[6] == static_cast<uint32_t>(Board::kBase + Board::kPool) && w[7] == ((8u << 12) | 0x12u));
  CHECK(w[8] == 0x60000000u && w[9] == static_cast<uint32_t>(Board::kBase + fence_slot) && w[11] == 1 && w[12] == 0x70000000u);
  CHECK(model.srbm_writes().back() == (FakeRegisterWrite{0x5480, 1}));
  scheduler.detach(index);

  // Semaphores and the VM flush through the router (the VM flush only exists on the Cayman path).
  CHECK(ring.try_allocate(dma::kSemaphoreWords * 2 + dma::kVmFlushWords) == amd_radeon::RingStatus::Ok);
  CHECK(packets.emit_semaphore(ring, index, b.gpu_address(Board::kData), false));
  CHECK(packets.emit_semaphore(ring, index, b.gpu_address(Board::kData), true));
  packets.emit_vm_flush(ring, index, 1, 0x40000);
  ring.commit(false);
  CHECK(model.semaphores() == V({(Board::kBase + Board::kData) | 1, Board::kBase + Board::kData}));
  const bool cayman = b.gpu.chip.cayman_path();
  CHECK(packets.refused() == (cayman ? 0u : 1u));
  if (cayman) {
    CHECK(model.srbm_reads().size() == 1 && model.srbm_reads()[0].reg == 0x1478);
    CHECK(model.srbm_writes()[model.srbm_writes().size() - 1] == (FakeRegisterWrite{0x1478, 2}));
    CHECK(model.srbm_writes()[model.srbm_writes().size() - 3] == (FakeRegisterWrite{0x1540, 0x40}));
  }

  // A stalled engine: the ring test runs out after 100 ms.
  model.stalled = true;
  const uint64_t before = b.gpu.time.total_delay_us();
  CHECK(amd_radeon::run_ring_test(ring, scratch, b.gpu.time) == amd_radeon::RingTestStatus::TimedOut);
  CHECK(b.gpu.time.total_delay_us() - before >= amd_radeon::ring_test::kRingTimeoutUs);
}

void test_vm_update() {
  Board b(chip(kCayman));
  CHECK(dma_resume(b.gpu.hw, setup(b, 0)));
  AmdEvergreenDmaRing pointers(b.gpu.mmio, 0, b.writeback());
  amd_radeon::AmdRadeonRing ring(pointers);
  CHECK(ring.init(b.view(Board::kDma0Ring, Board::kDmaRingBytes), AmdEvergreenDmaRing::kNopWord, AmdEvergreenDmaRing::kAlignWords));

  DmaArena arena(1ull << 20);
  amd_radeon::AmdRadeonVmUpdate update(arena);
  // GART entries to copy (at data + 0), a destination table at data + 0x1000, a second at data + 0x2000, a third at data + 0x3000.
  for (uint32_t i = 0; i < 4; ++i) {
    b.words[(Board::kData + 8 * i) / 4] = 0x1000u * (i + 1) | 0x7;
    b.words[(Board::kData + 8 * i + 4) / 4] = i;
  }
  constexpr uint64_t kValid = amd_radeon::pte::kValid, kSystem = amd_radeon::pte::kSystem;
  // A Set run of 8 VRAM pages (the generator), and explicit entries for two pages.
  CHECK(update.set_pages(b.gpu_address(Board::kData + 0x1000), 0x40'0000ull, 8, 4096, kValid | amd_radeon::pte::kReadable, nullptr));
  CHECK(update.set_pages(b.gpu_address(Board::kData + 0x2000), 0x80'0000ull, 2, 4096, kValid, nullptr));
  CHECK(!update.ops().empty());
  const uint64_t need = dma_vm_update_words(update);
  CHECK(need % 8 == 0);
  std::vector<uint32_t> ib_words(need, 0);
  // Every IB shorter than needed is refused.
  for (uint64_t n = 0; n < need; ++n) CHECK(dma_vm_update_ib(ArrayView<uint32_t>(ib_words.data(), n), update) == 0);
  const uint32_t used = dma_vm_update_ib(ArrayView<uint32_t>(ib_words.data(), ib_words.size()), update);
  CHECK(used == need && used % 8 == 0);
  // Run it through the model as an IB (copy into the data area at +0x8000, 32-byte aligned).
  for (uint32_t i = 0; i < used; ++i) b.words[(Board::kData + 0x8000) / 4 + i] = ib_words[i];
  CHECK(ring.try_allocate(dma::kIbPacketWords) == amd_radeon::RingStatus::Ok);
  CHECK(dma::emit_ib_packet(ring, true, b.gpu_address(Board::kData + 0x8000), used, 0));
  ring.commit(false);
  CHECK(b.dma0.ibs() == 1 && b.dma0.unknown() == 0 && b.dma0.bad_addresses() == 0);
  for (uint32_t i = 0; i < 8; ++i) {
    const uint64_t e = b.words[(Board::kData + 0x1000 + 8 * i) / 4] | (uint64_t{b.words[(Board::kData + 0x1000 + 8 * i + 4) / 4]} << 32);
    CHECK((e & ~0xFFFull) == 0x40'0000ull + 4096ull * i && (e & kValid) != 0);
  }
  for (uint32_t i = 0; i < 2; ++i) {
    const uint64_t e = b.words[(Board::kData + 0x2000 + 8 * i) / 4] | (uint64_t{b.words[(Board::kData + 0x2000 + 8 * i + 4) / 4]} << 32);
    CHECK((e & ~0xFFFull) == 0x80'0000ull + 4096ull * i && (e & kValid) != 0);
  }

  // GTT pages with every GART flag: the entries are copied from the GART table (here the four entries at data + 0).
  struct Gart final : amd_radeon::IAmdRadeonVmGart {
    uint64_t table = 0;
    uint64_t gart_table_address() override { return table; }
    uint64_t gart_entry(uint64_t) override { return 0; }
  } gart;
  gart.table = b.gpu_address(Board::kData);
  amd_radeon::AmdRadeonVmUpdate copy(arena);
  const uint64_t gart_flags = kValid | kSystem | amd_radeon::pte::kReadable | amd_radeon::pte::kWritable;
  CHECK(copy.set_pages(b.gpu_address(Board::kData + 0x3000), 0, 4, 4096, gart_flags, &gart));
  CHECK(copy.ops().size() == 1 && copy.ops()[0].kind == amd_radeon::VmUpdateKind::CopyFromGart);
  std::vector<uint32_t> copy_ib(dma_vm_update_words(copy), 0);
  const uint32_t copy_used = dma_vm_update_ib(ArrayView<uint32_t>(copy_ib.data(), copy_ib.size()), copy);
  CHECK(copy_used == 8 && copy_ib[0] == 0x30000008u && copy_ib[5] == dma::kNop);
  for (uint32_t i = 0; i < copy_used; ++i) b.words[(Board::kData + 0x9000) / 4 + i] = copy_ib[i];
  CHECK(ring.try_allocate(dma::kIbPacketWords) == amd_radeon::RingStatus::Ok);
  CHECK(dma::emit_ib_packet(ring, true, b.gpu_address(Board::kData + 0x9000), copy_used, 0));
  ring.commit(false);
  for (uint32_t i = 0; i < 8; ++i) CHECK(b.words[(Board::kData + 0x3000) / 4 + i] == b.words[Board::kData / 4 + i]);

  amd_radeon::AmdRadeonVmUpdate empty(arena);
  std::vector<uint32_t> small(8, 0);
  CHECK(dma_vm_update_ib(ArrayView<uint32_t>(small.data(), small.size()), empty) == 0);
}

}  // namespace

int main() {
  test_packets();
  test_resume();
  test_pointers();
  ring_and_ib_tests(kCypress, 0);
  ring_and_ib_tests(kCayman, 0);
  ring_and_ib_tests(kCayman, 1);
  test_vm_update();
  if (g_failed) {
    printf("AmdEvergreenDmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenDmaTest: all passed\n");
  return 0;
}
