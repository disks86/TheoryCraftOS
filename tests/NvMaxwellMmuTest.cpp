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

// The MMU pieces of the Maxwell/Pascal unit against sections 9.1-9.4 of docs/Hardware/Nvidia/MaxwellPascal.md and its KindTables
// companion: the generated kind tables (compared with MemoryAndFifo's tables and the companion's counts), the kind choice with its
// compression fall-backs, the address-space limits, the instance block root of every chip class, the TLB invalidate with its host flush
// and register order, the Pascal replay and cancel invalidates, and the BAR1/BAR2 binding and fault recovery; plus the failure paths
// (timeouts, a dead GPU, a PRI error during a wait, bad arguments).
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoKinds.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using hardware::nv_memfifo::NvMemFifoAperture;
using hardware::nv_memfifo::NvMemFifoPdb;
using nvmaxtest::chip;

namespace {

constexpr uint32_t kMmuCtrl = 0x100c80, kInvalidatePdb = 0x100cb8, kInvalidateTrigger = 0x100cbc, kInvalidatePdbHigh = 0x100cec;

// --- 9.3 kinds ---

void test_kind_tables() {
  uint32_t valid = 0, compressed = 0;
  for (uint32_t k = 0; k < 256; ++k) {
    CHECK_EQ(kNvMaxwellKindsGm107[k], hardware::nv_memfifo::kinds::kGf100[k]);
    CHECK_EQ(kNvMaxwellKindsGm200[k], hardware::nv_memfifo::kinds::kGm200[k]);
    valid += kNvMaxwellKindsGm107[k] != kNvMaxwellKindInvalid;
    compressed += kNvMaxwellKindsGm107[k] != kNvMaxwellKindInvalid && kNvMaxwellKindsGm107[k] != k;
  }
  CHECK_EQ(valid, kNvMaxwellKindsGm107Valid);
  CHECK_EQ(compressed, kNvMaxwellKindsGm107Compressed);
  CHECK_EQ(kNvMaxwellKindsGm107Valid, 88u);
  CHECK_EQ(kNvMaxwellKindsGm200Valid, 90u);
  CHECK_EQ(kNvMaxwellKindsGm200Compressed, 68u);
  CHECK(nvmaxwell_kind_table(chip(0x117)).data() == kNvMaxwellKindsGm107);
  CHECK(nvmaxwell_kind_table(chip(0x118)).data() == kNvMaxwellKindsGm107);
  for (uint16_t c : {0x120, 0x124, 0x126, 0x12b, 0x130, 0x132, 0x13b}) CHECK(nvmaxwell_kind_table(chip(c)).data() == kNvMaxwellKindsGm200);
}

void test_choose_kind() {
  NvMaxwellKindChoice k;
  // Pitch stays pitch everywhere.
  CHECK(nvmaxwell_choose_kind(chip(0x124), 0x00, NvMemFifoAperture::Vram, 12, false, &k) == NvMaxwellStatus::Ok);
  CHECK_EQ(k.kind, 0u);
  CHECK(!k.compressed);
  // A compressed GM200 kind keeps compression only on a VRAM big page with tags.
  const uint8_t ckind = 0xdb;   // a compressed depth kind of the GM200 table
  CHECK(kNvMaxwellKindsGm200[ckind] != kNvMaxwellKindInvalid && kNvMaxwellKindsGm200[ckind] != ckind);
  CHECK(nvmaxwell_choose_kind(chip(0x124), ckind, NvMemFifoAperture::Vram, 17, true, &k) == NvMaxwellStatus::Ok);
  CHECK_EQ(k.kind, ckind);
  CHECK(k.compressed);
  CHECK(nvmaxwell_choose_kind(chip(0x124), ckind, NvMemFifoAperture::Vram, 12, true, &k) == NvMaxwellStatus::Ok);
  CHECK_EQ(k.kind, kNvMaxwellKindsGm200[ckind]);
  CHECK(!k.compressed);
  CHECK(nvmaxwell_choose_kind(chip(0x124), ckind, NvMemFifoAperture::Vram, 16, false, &k) == NvMaxwellStatus::Ok);
  CHECK(!k.compressed);
  CHECK(nvmaxwell_choose_kind(chip(0x124), ckind, NvMemFifoAperture::SystemCoherent, 16, true, &k) == NvMaxwellStatus::Ok);
  CHECK(!k.compressed);
  // Pascal dGPUs: no compression from the host (open gap 19); GP10B: system memory carries it.
  CHECK(nvmaxwell_choose_kind(chip(0x134), ckind, NvMemFifoAperture::Vram, 16, true, &k) == NvMaxwellStatus::Ok);
  CHECK(!k.compressed);
  CHECK_EQ(k.kind, kNvMaxwellKindsGm200[ckind]);
  CHECK(nvmaxwell_choose_kind(chip(0x13b), ckind, NvMemFifoAperture::SystemNonCoherent, 16, true, &k) == NvMaxwellStatus::Ok);
  CHECK(k.compressed);
  CHECK(nvmaxwell_choose_kind(chip(0x13b), ckind, NvMemFifoAperture::Vram, 16, true, &k) == NvMaxwellStatus::Ok);
  CHECK(!k.compressed);
  // Invalid kinds and a null output.
  for (uint32_t kind = 0; kind < 256; ++kind) {
    const NvMaxwellStatus s = nvmaxwell_choose_kind(chip(0x117), static_cast<uint8_t>(kind), NvMemFifoAperture::Vram, 17, true, &k);
    CHECK((s == NvMaxwellStatus::Ok) == (kNvMaxwellKindsGm107[kind] != kNvMaxwellKindInvalid));
  }
  CHECK(nvmaxwell_choose_kind(chip(0x117), 0x00, NvMemFifoAperture::Vram, 17, true, nullptr) == NvMaxwellStatus::BadArgument);
}

// --- 9.1 spaces and instance roots ---

void test_space_config() {
  hardware::nv_memfifo::NvMemFifoSpaceConfig cfg;
  CHECK(nvmaxwell_space_config(chip(0x117), 0x1000, (1ull << 40) - 0x1000, 0x20000, &cfg) == NvMaxwellStatus::Ok);
  CHECK_EQ(cfg.big_page_bytes, 0x20000u);
  CHECK(nvmaxwell_space_config(chip(0x117), 0x1000, 1ull << 40, 0x20000, &cfg) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_space_config(chip(0x134), 0, 1ull << 49, 0x10000, &cfg) == NvMaxwellStatus::Ok);
  CHECK_EQ(cfg.bytes, 1ull << 49);
  CHECK(nvmaxwell_space_config(chip(0x134), 0, 1ull << 49, 0x20000, &cfg) == NvMaxwellStatus::BadArgument);   // Pascal: 64 KiB only
  CHECK(nvmaxwell_space_config(chip(0x124), 0, 0x100000, 0x8000, &cfg) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_space_config(chip(0x124), 0x800, 0x100000, 0x10000, &cfg) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_space_config(chip(0x124), 0, 0, 0x10000, &cfg) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_space_config(chip(0x124), ~0ull & ~0xfffull, 0x1000, 0x10000, &cfg) == NvMaxwellStatus::BadArgument);   // no wrap
  CHECK(nvmaxwell_space_config(chip(0x124), 0, 0x1000, 0x10000, nullptr) == NvMaxwellStatus::BadArgument);
}

NvMemFifoPdb root(NvMemFifoAperture aperture, uint64_t address, bool big64, uint64_t limit = (1ull << 40) - 1) {
  NvMemFifoPdb p;
  p.aperture = aperture;
  p.address = address;
  p.big_page_64k = big64;
  p.limit = limit;
  return p;
}

uint32_t le32_at(const std::vector<uint8_t>& block, uint32_t at) {
  return uint32_t{block.at(at)} | (uint32_t{block.at(at + 1)} << 8) | (uint32_t{block.at(at + 2)} << 16) | (uint32_t{block.at(at + 3)} << 24);
}

void test_instance_pdb() {
  uint32_t word = 0;
  // GM107: VRAM root, no bit 11.
  CHECK(nvmaxwell_pdb_word(chip(0x117), root(NvMemFifoAperture::Vram, 0x123000, false), false, &word) == NvMaxwellStatus::Ok);
  CHECK_EQ(word, 0x123000u);
  CHECK(nvmaxwell_pdb_word(chip(0x117), root(NvMemFifoAperture::Vram, 0x123000, true), false, &word) == NvMaxwellStatus::BadArgument);
  // GM200: bit 11 chooses; coherent system memory sets the volatile bit.
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::SystemCoherent, 0x456000, true), false, &word) == NvMaxwellStatus::Ok);
  CHECK_EQ(word, 0x456000u | (1u << 11) | (1u << 2) | 2u);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::SystemNonCoherent, 0x456000, false), false, &word) == NvMaxwellStatus::Ok);
  CHECK_EQ(word, 0x456000u | 3u);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Vram, 0x456000, false), true, &word) == NvMaxwellStatus::BadArgument);   // replay
  // Pascal: VER2, 64 KiB always, replay bits.
  CHECK(nvmaxwell_pdb_word(chip(0x134), root(NvMemFifoAperture::Vram, 0x789000, true, (1ull << 49) - 1), true, &word) == NvMaxwellStatus::Ok);
  CHECK_EQ(word, 0x789000u | (1u << 11) | (1u << 10) | (1u << 5) | (1u << 4));
  CHECK(nvmaxwell_pdb_word(chip(0x134), root(NvMemFifoAperture::Vram, 0x789000, false), false, &word) == NvMaxwellStatus::BadArgument);
  // Tegra: no VRAM root; peer never.
  CHECK(nvmaxwell_pdb_word(chip(0x12b), root(NvMemFifoAperture::Vram, 0x1000, true), false, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_pdb_word(chip(0x13b), root(NvMemFifoAperture::SystemNonCoherent, 0x1000, true), true, &word) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Peer, 0x1000, true), false, &word) == NvMaxwellStatus::BadArgument);
  // Misplaced roots and limits.
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Vram, 0x1800, true), false, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Vram, 1ull << 40, true), false, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Vram, 0x1000, true, 0), false, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Vram, 0x1000, true, 1ull << 40), false, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_pdb_word(chip(0x124), root(NvMemFifoAperture::Vram, 0x1000, true), false, nullptr) == NvMaxwellStatus::BadArgument);

  // Into a block: 0x200 word, 0x204 high address, 0x208/0x20c limit.
  std::vector<uint8_t> block(0x1000, 0xee);
  const NvMemFifoPdb pascal_root = root(NvMemFifoAperture::Vram, 0x12345678000ull, true, (1ull << 49) - 1);
  CHECK(nvmaxwell_bind_instance(chip(0x132), ByteView(block.data(), block.size()), pascal_root, false) == NvMaxwellStatus::Ok);
  CHECK_EQ(le32_at(block, 0x200), 0x45678000u | (1u << 11) | (1u << 10));
  CHECK_EQ(le32_at(block, 0x204), 0x123u);
  CHECK_EQ(le32_at(block, 0x208), 0xffffffffu);
  CHECK_EQ(le32_at(block, 0x20c), 0x1ffffu);
  CHECK_EQ(block[0x210], 0xeeu);   // nothing past the limit (no subcontexts before Volta)
  std::vector<uint8_t> small(0x800, 0);
  CHECK(nvmaxwell_bind_instance(chip(0x132), ByteView(small.data(), small.size()), pascal_root, false) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_bind_instance(chip(0x132), ByteView(block.data(), block.size()), root(NvMemFifoAperture::Peer, 0x1000, true), false) ==
        NvMaxwellStatus::BadArgument);
}

// --- 9.4 TLB invalidate ---

struct Rig {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  Rig() {
    bar0.poke(kMmuCtrl, 0x00ff8000);   // queue space, queue empty
  }
};

void test_tlb_invalidate() {
  {
    Rig r;
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 0x123000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::Ok);
    // The host flush first, then the PDB, then the trigger (PAGE_ALL = 1).
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidatePdb, (0x123000u >> 12) << 4}, {kInvalidateTrigger, 0x80000001u}}));
  }
  {
    Rig r;
    CHECK(nvmaxwell_tlb_invalidate(chip(0x134), r.bar0, r.time, NvMemFifoAperture::SystemCoherent, 0x12345678000ull,
                                   NvMaxwellInvalidateScope::BarSpace) == NvMaxwellStatus::Ok);
    const uint64_t value = ((0x12345678000ull >> 12) << 4) | 2;
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidatePdb, static_cast<uint32_t>(value)}, {kInvalidatePdbHigh, static_cast<uint32_t>(value >> 32)},
                                {kInvalidateTrigger, 0x80000005u}}));
  }
  {
    Rig r;
    CHECK(nvmaxwell_tlb_invalidate(chip(0x117), r.bar0, r.time, NvMemFifoAperture::Vram, 0, NvMaxwellInvalidateScope::All) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidateTrigger, 0x80000003u}}));
  }
  {
    // Bad roots: nothing written.
    Rig r;
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 0x123800, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Peer, 0x123000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x12b), r.bar0, r.time, NvMemFifoAperture::Vram, 0x123000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 1ull << 40, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::BadArgument);
    CHECK(r.bar0.writes().empty());
  }
  {
    // The host flush never finishes.
    Rig r;
    r.bar0.poke(reg::kFlush, 0x2);
    r.bar0.define(reg::kFlush).read_only(0x2);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 0x1000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::Timeout);
    CHECK(r.bar0.writes_to(kInvalidateTrigger).empty());
  }
  {
    // No room in the queue, then a queue that never drains.
    Rig r;
    r.bar0.poke(kMmuCtrl, 0x00008000);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 0x1000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::Timeout);
    CHECK(r.bar0.writes_to(kInvalidateTrigger).empty());
    r.bar0.poke(kMmuCtrl, 0x00ff0000);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 0x1000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::Timeout);
    CHECK_EQ(r.bar0.writes_to(kInvalidateTrigger).size(), 1u);
  }
  {
    // A PRI error while waiting for queue space is a PRI error, not a timeout; a GPU that is gone is lost.
    Rig r;
    r.bar0.poke(kMmuCtrl, 0xbadf5040);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), r.bar0, r.time, NvMemFifoAperture::Vram, 0x1000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::PrivError);
    Rig dead;
    dead.bar0.set_dead(true);
    CHECK(nvmaxwell_tlb_invalidate(chip(0x124), dead.bar0, dead.time, NvMemFifoAperture::Vram, 0x1000, NvMaxwellInvalidateScope::Space) ==
          NvMaxwellStatus::DeviceLost);
  }
}

void test_replay_and_cancel() {
  {
    Rig r;
    CHECK(nvmaxwell_fault_replay(chip(0x130), r.bar0, r.time, NvMaxwellReplay::Start) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidateTrigger, 0x80000000u | 3u | (1u << 3)}}));
    r.bar0.clear_log();
    CHECK(nvmaxwell_fault_replay(chip(0x13b), r.bar0, r.time, NvMaxwellReplay::CancelGlobal) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidateTrigger, 0x80000000u | 3u | (4u << 3)}}));
    r.bar0.clear_log();
    // Cancel targeted: 0x1b | hub << 20 | GPC << 15 | client << 9.
    CHECK(nvmaxwell_fault_cancel(chip(0x134), r.bar0, r.time, 0x22, 3, false) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidateTrigger, 0x80000000u | 0x1bu | (3u << 15) | (0x22u << 9)}}));
    r.bar0.clear_log();
    CHECK(nvmaxwell_fault_cancel(chip(0x134), r.bar0, r.time, 0x05, 0, true) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {kInvalidateTrigger, 0x80000000u | 0x1bu | (1u << 20) | (0x05u << 9)}}));
  }
  {
    Rig r;
    CHECK(nvmaxwell_fault_replay(chip(0x124), r.bar0, r.time, NvMaxwellReplay::Start) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_fault_cancel(chip(0x12b), r.bar0, r.time, 0, 0, false) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_fault_cancel(chip(0x134), r.bar0, r.time, 0x40, 0, false) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_fault_cancel(chip(0x134), r.bar0, r.time, 0, 0x20, false) == NvMaxwellStatus::BadArgument);
    CHECK(r.bar0.writes().empty());
  }
}

// --- BAR1 / BAR2 ---

void test_bar_bind() {
  uint32_t word = 0;
  CHECK(nvmaxwell_bar_block_word(0x12345000, &word) == NvMaxwellStatus::Ok);
  CHECK_EQ(word, 0x80012345u);
  CHECK(nvmaxwell_bar_block_word(0x12345800, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_bar_block_word(1ull << 40, &word) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_bar_block_word(0x1000, nullptr) == NvMaxwellStatus::BadArgument);
  {
    Rig r;
    r.bar0.define(reg::kBarBindStatus).script({0x3, 0x1});
    CHECK(nvmaxwell_bar_bind(chip(0x124), r.bar0, r.time, 1, 0x200000) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kBar1Block, 0x80000200u}}));
    CHECK_EQ(r.bar0.read_count(reg::kBarBindStatus), 3u);
    r.bar0.clear_log();
    r.bar0.define(reg::kBarBindStatus).script({0xc});
    CHECK(nvmaxwell_bar_bind(chip(0x134), r.bar0, r.time, 2, 0x300000) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kBar2Block, 0x80000300u}}));
    r.bar0.clear_log();
    // BAR1 pending bits do not hold up a BAR2 bind.
    r.bar0.poke(reg::kBarBindStatus, 0x3);
    CHECK(nvmaxwell_bar_bind(chip(0x134), r.bar0, r.time, 2, 0x300000) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_bar_bind(chip(0x134), r.bar0, r.time, 1, 0x300000) == NvMaxwellStatus::Timeout);
    r.bar0.poke(reg::kBarBindStatus, 0);
    r.bar0.clear_log();
    CHECK(nvmaxwell_bar_unbind(chip(0x134), r.bar0, r.time, 2) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kBar2Block, 0}}));
  }
  {
    // Tegra: BAR1 bound by the unit itself (system-memory instance block), BAR2 refused.
    Rig r;
    CHECK(nvmaxwell_bar_bind(chip(0x12b), r.bar0, r.time, 1, 0x80001000) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_bar_bind(chip(0x12b), r.bar0, r.time, 2, 0x80001000) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_bar_bind(chip(0x13b), r.bar0, r.time, 2, 0x80001000) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_bar_unbind(chip(0x13b), r.bar0, r.time, 2) == NvMaxwellStatus::Unsupported);
    CHECK(nvmaxwell_bar_bind(chip(0x124), r.bar0, r.time, 3, 0x1000) == NvMaxwellStatus::BadArgument);
    CHECK_EQ(r.bar0.write_count(), 1u);
  }
  {
    Rig r;
    r.bar0.set_dead(true);
    CHECK(nvmaxwell_bar_bind(chip(0x124), r.bar0, r.time, 1, 0x1000) == NvMaxwellStatus::DeviceLost);
  }
  {
    // The whole set-up: root into the block, host flush, then the bind.
    Rig r;
    std::vector<uint8_t> block(0x1000, 0);
    CHECK(nvmaxwell_bar_setup(chip(0x124), r.bar0, r.time, 2, ByteView(block.data(), block.size()), 0x400000,
                              root(NvMemFifoAperture::Vram, 0x401000, true)) == NvMaxwellStatus::Ok);
    CHECK_EQ(le32_at(block, 0x200), 0x401000u | (1u << 11));
    CHECK(r.bar0.wrote_exactly({{reg::kFlush, 1}, {reg::kBar2Block, 0x80000400u}}));
    r.bar0.clear_log();
    CHECK(nvmaxwell_bar_setup(chip(0x124), r.bar0, r.time, 2, ByteView(block.data(), block.size()), 0x400800,
                              root(NvMemFifoAperture::Vram, 0x401000, true)) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_bar_setup(chip(0x117), r.bar0, r.time, 1, ByteView(block.data(), block.size()), 0x400000,
                              root(NvMemFifoAperture::Vram, 0x401000, true)) == NvMaxwellStatus::BadArgument);   // 64K bit on GM107
    CHECK(r.bar0.writes().empty());
  }
  {
    Rig r;
    r.bar0.poke(reg::kBarFaultFlush, 0x00000030);
    CHECK(nvmaxwell_bar_fault_recover(r.bar0) == NvMaxwellStatus::Ok);
    CHECK(r.bar0.wrote_exactly({{reg::kBarFaultFlush, 0x30}}));
    r.bar0.clear_log();
    r.bar0.poke(reg::kBarFaultFlush, 0xbadf0100);
    CHECK(nvmaxwell_bar_fault_recover(r.bar0) == NvMaxwellStatus::PrivError);
    CHECK(r.bar0.writes().empty());
  }
}

}  // namespace

int main() {
  test_kind_tables();
  test_choose_kind();
  test_space_config();
  test_instance_pdb();
  test_tlb_invalidate();
  test_replay_and_cancel();
  test_bar_bind();
  return nvmaxtest::report("NvMaxwellMmuTest");
}
