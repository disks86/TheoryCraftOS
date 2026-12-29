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

// NvTuringMemory against MemoryAndFifo's walker with host-memory page tables and a BAR0 register model built from
// docs/Hardware/Nvidia/TuringAndLater.md 9.1 to 9.6 and 16: the format per family, the kind of a page (every refusal, the fallback without
// GSP-RM, system memory and small pages, the global PLC switch, the GA102 page rule at the period boundaries for 4 KiB, 64 KiB and 2 MiB
// pages), mappings read back entry by entry (kind and Turing COMPTAGLINE per page, a mapping split by the PLC rule, failures leaving
// nothing mapped, memory running out at every table), the TLB invalidate words with and without acknowledgement, its timeout, the BAR
// TLB flush of 16, and the BAR1/BAR2 binding with its instance block, bind wait, flush and refusals.
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"

using namespace hardware::nv_turing;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::RegisterModel;
using S = NvTuringMemStatus;
using A = mf::NvMemFifoAperture;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

// Page tables in host memory at made-up VRAM addresses; `limit` tables at most (memory running out).
class HostTables final : public mf::INvMemFifoTableMemory {
 public:
  explicit HostTables(uint32_t limit = 1u << 20) : limit_(limit) {}
  bool allocate_table(uint64_t bytes, uint32_t align, mf::NvMemFifoTable* out) override {
    if (live_ >= limit_) return false;
    // Garbage with bit 0 clear: MemoryAndFifo's walker reads a fresh dual PDE before filling it and takes bit 0 for a 2 MiB page
    // (status file, integration request R2), so garbage with bit 0 set would hide its tables.
    buffers_.push_back(std::make_unique<std::vector<uint8_t>>(bytes + align, 0x5a));
    std::vector<uint8_t>& b = *buffers_.back();
    next_ = (next_ + align - 1) & ~uint64_t{align - 1};
    out->address = next_;
    out->aperture = A::Vram;
    out->view = ByteView(b.data(), bytes);
    out->handle = buffers_.size();
    next_ += bytes;
    ++live_;
    ++allocated_;
    return true;
  }
  void free_table(const mf::NvMemFifoTable&) override { --live_; }
  uint32_t live() const { return live_; }
  uint32_t allocated() const { return allocated_; }

 private:
  std::vector<std::unique_ptr<std::vector<uint8_t>>> buffers_;
  uint64_t next_ = 0x10000000;
  uint32_t limit_, live_ = 0, allocated_ = 0;
};

void format() {
  struct F {
    uint16_t chipset;
    uint8_t version, va_bits, levels;
    bool comptagline;
  };
  for (const F f : {F{0x162, 2, 49, 5, true}, F{0x168, 2, 49, 5, true}, F{0x170, 2, 49, 5, false}, F{0x174, 2, 49, 5, false},
                    F{0x194, 2, 49, 5, false}, F{0x180, 3, 57, 6, false}, F{0x1a0, 3, 57, 6, false}, F{0x1b7, 3, 57, 6, false}}) {
    const NvTuringMmuFormat m = nv_turing_mmu_format(chip(f.chipset));
    CHECK(m.version == f.version && m.va_bits == f.va_bits && m.levels == f.levels && m.comptagline == f.comptagline);
    CHECK(m.big_page_bytes == 0x10000);
  }
  DmaArena arena;
  HostTables tables;
  {
    mf::NvMemFifoAddressSpace space(arena, tables);
    CHECK(nv_turing_space_init(chip(0x164), space, 0, 0) == S::BadArgument);
    CHECK(nv_turing_space_init(chip(0x164), space, 0x800, 0x1000) == S::BadArgument);
    CHECK(nv_turing_space_init(chip(0x164), space, 0, (uint64_t{1} << 49) + 0x1000) == S::BadArgument);
    CHECK(nv_turing_space_init(chip(0x164), space, uint64_t{1} << 49, 0x1000) == S::BadArgument);
    CHECK(!space.ready());
    CHECK(nv_turing_space_init(chip(0x164), space, 0, uint64_t{1} << 49) == S::Ok);
    CHECK(space.ready() && space.big_page_bytes() == 0x10000 && space.levels().va_bits == 49 && space.levels().count == 5);
    const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
    CHECK(pdb.has_value() && pdb.value().big_page_64k && pdb.value().limit == (uint64_t{1} << 49) - 1);
    space.shutdown();
  }
  {
    mf::NvMemFifoAddressSpace space(arena, tables);
    CHECK(nv_turing_space_init(chip(0x180), space, 0, uint64_t{1} << 56) == S::Ok);   // version 3: 57 bits
    CHECK(space.levels().va_bits == 57 && space.levels().count == 6);
    space.shutdown();
  }
  {
    HostTables none(0);
    mf::NvMemFifoAddressSpace space(arena, none);
    CHECK(nv_turing_space_init(chip(0x164), space, 0, 0x100000) == S::Failed);
  }
}

void page_kinds() {
  NvTuringMemoryConfig no_gsp, gsp;
  gsp.gsp_rm = true;
  const NvTuringChip& tu = chip(0x164);
  // 9.4, 16: compression only with GSP-RM, in VRAM, on 64 KiB pages or larger.
  CHECK(nv_turing_page_kind(tu, no_gsp, 0x08, A::Vram, 0, 16).value() == 0x06);
  CHECK(nv_turing_page_kind(tu, no_gsp, 0x0c, A::Vram, 0, 16).value() == 0x03);
  CHECK(nv_turing_page_kind(tu, gsp, 0x08, A::Vram, 0, 16).value() == 0x08);
  CHECK(nv_turing_page_kind(tu, gsp, 0x0c, A::Vram, 0, 21).value() == 0x0c);
  CHECK(nv_turing_page_kind(tu, gsp, 0x08, A::SystemCoherent, 0, 16).value() == 0x06);
  CHECK(nv_turing_page_kind(tu, gsp, 0x0e, A::Vram, 0, 12).value() == 0x05);
  CHECK(nv_turing_page_kind(tu, gsp, 0x00, A::Vram, 0, 12).value() == 0x00);
  // Refused kinds.
  for (uint8_t bad : {0x07, 0x0f, 0x10, 0x20, 0xff}) CHECK(!nv_turing_page_kind(tu, gsp, bad, A::Vram, 0, 16).has_value());
  // PLC off for the GPU.
  NvTuringMemoryConfig off = gsp;
  off.disable_plc_globally = true;
  CHECK(nv_turing_page_kind(tu, off, 0x08, A::Vram, 0, 16).value() == 0x09);
  CHECK(nv_turing_page_kind(tu, off, 0x0a, A::Vram, 0, 16).value() == 0x0a);
  CHECK(nv_turing_page_kind(tu, off, 0x06, A::Vram, 0, 16).value() == 0x06);
  // GA102 rule, 32 slices: period 256 x 64 KiB, the first 4 pages excluded.
  NvTuringMemoryConfig ga = gsp;
  ga.l2_slices = 32;
  const NvTuringChip& ga102 = chip(0x172);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 0, 16).value() == 0x09);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 3 * 0x10000, 16).value() == 0x09);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 4 * 0x10000, 16).value() == 0x08);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 256 * 0x10000, 16).value() == 0x09);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 255 * 0x10000, 16).value() == 0x08);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 0x1000000, 21).value() == 0x09);   // 2 MiB at a period start
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 0x200000, 21).value() == 0x08);
  CHECK(nv_turing_page_kind(ga102, ga, 0x08, A::Vram, 0, 12).value() == 0x06);           // small pages: no compression at all
  CHECK(nv_turing_page_kind(chip(0x194), ga, 0x08, A::Vram, 0, 16).value() == 0x09);   // Ada keeps the memory system
  CHECK(nv_turing_page_kind(tu, ga, 0x08, A::Vram, 0, 16).value() == 0x08);             // Turing: no page rule
  NvTuringMemoryConfig odd = gsp;
  odd.l2_slices = 36;   // no exclusion for other counts
  CHECK(nv_turing_page_kind(ga102, odd, 0x08, A::Vram, 0, 16).value() == 0x08);
}

void mappings() {
  DmaArena arena;
  NvTuringMemoryConfig gsp;
  gsp.gsp_rm = true;
  {
    // Turing under GSP-RM: compressed 64 KiB pages carry 1 + (pa >> 16), advancing one line per page.
    HostTables tables;
    mf::NvMemFifoAddressSpace space(arena, tables);
    CHECK(nv_turing_space_init(chip(0x164), space, 0, uint64_t{1} << 40) == S::Ok);
    NvTuringMapping m;
    m.va = 0x100000000ull;
    m.bytes = 4 * 0x10000;
    m.physical = 0x1230000;
    m.page_shift = 16;
    m.kind = 0x08;
    NvTuringMapResult r;
    CHECK(nv_turing_map(chip(0x164), gsp, space, m, &r) == S::Ok);
    CHECK(r.kind == 0x08 && r.compressed && r.first_comptagline == 0x124 && r.plc_disabled_pages == 0);
    for (uint32_t i = 0; i < 4; ++i) {
      const Optional<mf::NvMemFifoTranslation> t = space.translate(m.va + i * 0x10000 + 0x40);
      CHECK(t.has_value() && t.value().page_shift == 16 && t.value().pte.kind == 0x08 && t.value().pte.comptag == 0x124 + i);
      CHECK(t.value().physical == 0x1230040 + i * 0x10000);
    }
    // The same without GSP-RM: the uncompressed kind, no tag line.
    NvTuringMapping plain = m;
    plain.va = 0x200000000ull;
    CHECK(nv_turing_map(chip(0x164), NvTuringMemoryConfig{}, space, plain, &r) == S::Ok);
    CHECK(r.kind == 0x06 && !r.compressed && r.first_comptagline == 0);
    const Optional<mf::NvMemFifoTranslation> t = space.translate(plain.va);
    CHECK(t.has_value() && t.value().pte.kind == 0x06 && t.value().pte.comptag == 0);
    // Read-only, privileged, volatile reach the entry.
    NvTuringMapping attrs = plain;
    attrs.va = 0x300000000ull;
    attrs.read_only = attrs.privileged = attrs.volatile_ = true;
    attrs.page_shift = 12;
    attrs.bytes = 0x1000;
    CHECK(nv_turing_map(chip(0x164), gsp, space, attrs, &r) == S::Ok);
    const Optional<mf::NvMemFifoTranslation> a = space.translate(attrs.va);
    CHECK(a.has_value() && a.value().pte.read_only && a.value().pte.privileged && a.value().pte.volatile_ && a.value().page_shift == 12);
    // Refusals leave nothing behind.
    NvTuringMapping bad = plain;
    bad.va = 0x400000000ull;
    bad.kind = 0x0f;
    CHECK(nv_turing_map(chip(0x164), gsp, space, bad, &r) == S::BadArgument);
    bad.kind = 0x06;
    bad.page_shift = 13;
    CHECK(nv_turing_map(chip(0x164), gsp, space, bad, &r) == S::BadArgument);
    bad.page_shift = 16;
    bad.physical = 0x1000;
    CHECK(nv_turing_map(chip(0x164), gsp, space, bad, &r) == S::BadArgument);
    bad.physical = 0;
    bad.bytes = 0;
    CHECK(nv_turing_map(chip(0x164), gsp, space, bad, &r) == S::BadArgument);
    CHECK(!space.translate(0x400000000ull).has_value());
    CHECK(nv_turing_map(chip(0x164), gsp, space, m, &r) == S::AlreadyMapped);
    space.shutdown();
  }
  {
    // GA102, 32 slices: eight pages from VRAM 0: four with _DISABLE_PLC, then four with PLC; no tag lines from GA100 on.
    HostTables tables;
    mf::NvMemFifoAddressSpace space(arena, tables);
    CHECK(nv_turing_space_init(chip(0x172), space, 0, uint64_t{1} << 40) == S::Ok);
    NvTuringMemoryConfig ga = gsp;
    ga.l2_slices = 32;
    NvTuringMapping m;
    m.va = 0x10000000;
    m.bytes = 8 * 0x10000;
    m.physical = 0;
    m.page_shift = 16;
    m.kind = 0x08;
    NvTuringMapResult r;
    CHECK(nv_turing_map(chip(0x172), ga, space, m, &r) == S::Ok);
    CHECK(r.kind == 0x09 && r.compressed && r.plc_disabled_pages == 4 && r.first_comptagline == 0);
    for (uint32_t i = 0; i < 8; ++i) {
      const Optional<mf::NvMemFifoTranslation> t = space.translate(m.va + i * 0x10000);
      CHECK(t.has_value() && t.value().pte.kind == (i < 4 ? 0x09 : 0x08) && t.value().pte.comptag == 0 && t.value().physical == i * 0x10000u);
    }
    // A mapping that runs into a mapped page is taken out again whole.
    NvTuringMapping over = m;
    over.va = m.va - 4 * 0x10000;
    over.physical = 0x2000000;   // period start again: runs 4 + 4
    CHECK(nv_turing_map(chip(0x172), ga, space, over, &r) == S::AlreadyMapped);
    for (uint32_t i = 0; i < 4; ++i) CHECK(!space.translate(over.va + i * 0x10000).has_value());
    CHECK(space.translate(m.va).has_value());
    space.shutdown();
  }
  {
    // Memory running out at every table: nothing stays mapped.
    for (uint32_t limit = 1; limit < 6; ++limit) {
      HostTables tables(limit);
      mf::NvMemFifoAddressSpace space(arena, tables);
      CHECK(nv_turing_space_init(chip(0x164), space, 0, uint64_t{1} << 40) == S::Ok);
      NvTuringMapping m;
      m.va = 0x7fff0000ull;
      m.bytes = 0x20000;   // crosses a 2 MiB and a 1 GiB boundary? (no: 0x7fff0000 + 0x20000 crosses 2 GiB)
      m.physical = 0x40000;
      m.page_shift = 12;
      const S s = nv_turing_map(chip(0x164), gsp, space, m);
      if (s == S::Ok) {
        CHECK(space.translate(m.va).has_value() && space.translate(m.va + 0x1f000).has_value());
      } else {
        CHECK(s == S::OutOfMemory);
        CHECK(!space.translate(m.va).has_value() && !space.translate(m.va + 0x1f000).has_value());
      }
      space.shutdown();
    }
  }
}

void tlb() {
  RegisterModel bar0("bar0", 0x1000000);
  drivertest::FakeDriverTime time;
  bar0.define(0xb830b0).self_clearing(0x80000000u, 2);
  const uint64_t pdb = 0x12345678000ull;   // above 2^40: the high word is written
  CHECK(nv_turing_tlb_invalidate(chip(0x164), bar0, time, A::Vram, pdb, NvTuringTlbReason::Map) == S::Ok);
  CHECK(bar0.writes_to(0xb830a0) == std::vector<uint64_t>{static_cast<uint32_t>(pdb >> 8)});
  CHECK(bar0.writes_to(0xb830a4) == std::vector<uint64_t>{pdb >> 40});
  CHECK(bar0.writes_to(0xb830b0) == std::vector<uint64_t>{0x80000001u});
  CHECK(bar0.wrote_in_order({{0xb830a0, static_cast<uint32_t>(pdb >> 8)}, {0xb830a4, pdb >> 40}, {0xb830b0, 0x80000001u}}));
  CHECK(bar0.read_count(0xb830b0) >= 3);
  bar0.clear_log();
  // Unmapping and reducing rights acknowledge globally (bits 8:7 = 1); system memory sets bit 1 of the PDB word.
  CHECK(nv_turing_tlb_invalidate(chip(0x172), bar0, time, A::SystemCoherent, 0x5000, NvTuringTlbReason::Unmap) == S::Ok);
  CHECK(bar0.writes_to(0xb830a0) == std::vector<uint64_t>{0x52u});
  CHECK(bar0.writes_to(0xb830b0) == std::vector<uint64_t>{0x80000081u});
  bar0.clear_log();
  CHECK(nv_turing_tlb_invalidate(chip(0x172), bar0, time, A::Vram, 0x5000, NvTuringTlbReason::Protect) == S::Ok);
  CHECK(bar0.writes_to(0xb830b0) == std::vector<uint64_t>{0x80000081u});
  // 16: the BAR flush, 0x7.
  bar0.clear_log();
  CHECK(nv_turing_bar_tlb_flush(chip(0x168), bar0, time) == S::Ok);
  CHECK(bar0.writes_to(0xb830b0) == std::vector<uint64_t>{0x80000007u});
  // Refusals and the 2 s timeout.
  RegisterModel untouched("bar0", 0x1000000);
  CHECK(nv_turing_tlb_invalidate(chip(0x180), untouched, time, A::Vram, 0, NvTuringTlbReason::Map) == S::Unsupported);
  CHECK(nv_turing_bar_tlb_flush(chip(0x1b2), untouched, time) == S::Unsupported);
  CHECK(nv_turing_tlb_invalidate(chip(0x164), untouched, time, A::Peer, 0, NvTuringTlbReason::Map) == S::BadArgument);
  CHECK(nv_turing_tlb_invalidate(chip(0x164), untouched, time, A::Vram, 0x800, NvTuringTlbReason::Map) == S::BadArgument);
  CHECK(untouched.accesses().empty());
  RegisterModel stuck("bar0", 0x1000000);
  stuck.define(0xb830b0).read_only(0x80000000u).reset_value(0x80000000u);
  const uint64_t start = time.now_us();
  CHECK(nv_turing_tlb_invalidate(chip(0x164), stuck, time, A::Vram, 0x1000, NvTuringTlbReason::Map) == S::Timeout);
  CHECK(time.now_us() - start >= 2'000'000 && time.now_us() - start < 2'100'000);
}

void bars() {
  DmaArena arena;
  HostTables tables;
  mf::NvMemFifoAddressSpace space(arena, tables);
  constexpr uint64_t kBar2 = 32ull << 20;
  CHECK(nv_turing_space_init(chip(0x164), space, 0, kBar2) == S::Ok);
  std::vector<uint8_t> block(0x1000, 0xee);
  NvTuringBar bar;
  bar.bar = 2;
  bar.block = ByteView(block.data(), block.size());
  bar.block_address = 0x7ff000;
  bar.space = &space;
  bar.bar_bytes = kBar2;
  {
    RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0xb80f50).reset_value(0xc);   // BAR2 pending and outstanding, cleared later
    time.at(500, [&] { bar0.poke(0xb80f50, 0); });
    bar0.define(0xb830b0).self_clearing(0x80000000u);
    CHECK(nv_turing_bar_bind(chip(0x164), bar0, time, bar) == S::Ok);
    // 9.6 step 2: MODE virtual, TARGET VRAM, PTR = block >> 12, DEBUG_CYA (bit 30) 0; then the BAR TLB flush of 16.
    CHECK(bar0.wrote_in_order({{0xb80f48, 0x800007ffu}, {0xb830b0, 0x80000007u}}));
    CHECK(bar0.writes_to(0xb80f40).empty());
    CHECK(time.now_us() >= 500);
    // The instance block: PDB with VER2 (bit 10) and 64 KiB big pages (bit 11), limit = size - 1, unused subcontexts INVALID (1).
    auto word = [&](uint32_t offset) {
      return uint32_t{block[offset]} | uint32_t{block[offset + 1]} << 8 | uint32_t{block[offset + 2]} << 16 | uint32_t{block[offset + 3]} << 24;
    };
    const uint64_t root = space.pdb().value().address;
    CHECK((word(0x200) & 0xfffff000u) == static_cast<uint32_t>(root) && (word(0x200) & 0x400u) != 0 && (word(0x200) & 0x800u) != 0);
    CHECK((word(0x200) & 0x3u) == 0);
    CHECK(word(0x208) == static_cast<uint32_t>(kBar2 - 1) && word(0x20c) == 0);
    CHECK(word(0x2a0) == word(0x200));   // subcontext 0 in use
    CHECK(word(0x2b0) == 1 && word(0x2b4) == 1 && word(0x2a0 + 0x10 * 63) == 1);
    // Unbind: bit 31 cleared, the status waited for.
    bar0.clear_log();
    bar0.poke(0xb80f48, 0x800007ffu);
    CHECK(nv_turing_bar_unbind(chip(0x164), bar0, time, 2) == S::Ok);
    CHECK(bar0.peek(0xb80f48) == 0x000007ffu && bar0.read_count(0xb80f50) >= 1);
  }
  {
    // BAR1 through 0xb80f40, bits 0 and 1 of the status; the status never settling is a timeout.
    RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0xb830b0).self_clearing(0x80000000u);
    NvTuringBar one = bar;
    one.bar = 1;
    CHECK(nv_turing_bar_bind(chip(0x172), bar0, time, one) == S::Ok);
    CHECK(bar0.writes_to(0xb80f40) == std::vector<uint64_t>{0x800007ffu} && bar0.writes_to(0xb80f48).empty());
    RegisterModel stuck("bar0", 0x1000000);
    stuck.define(0xb80f50).reset_value(0x1).read_only();
    const uint64_t start = time.now_us();
    CHECK(nv_turing_bar_bind(chip(0x172), stuck, time, one) == S::Timeout);
    CHECK(time.now_us() - start >= 2'000'000);
    CHECK(stuck.writes_to(0xb830b0).empty());   // no flush after a failed bind
  }
  {
    RegisterModel untouched("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    NvTuringBar b = bar;
    b.bar = 3;
    CHECK(nv_turing_bar_bind(chip(0x164), untouched, time, b) == S::BadArgument);
    b = bar;
    b.space = nullptr;
    CHECK(nv_turing_bar_bind(chip(0x164), untouched, time, b) == S::BadArgument);
    b = bar;
    b.bar_bytes = kBar2 * 2;   // the space does not cover the BAR
    CHECK(nv_turing_bar_bind(chip(0x164), untouched, time, b) == S::BadArgument);
    b = bar;
    b.block = ByteView(block.data(), 0x800);
    CHECK(nv_turing_bar_bind(chip(0x164), untouched, time, b) == S::BadArgument);
    b = bar;
    b.block_address = 0x7ff800;
    CHECK(nv_turing_bar_bind(chip(0x164), untouched, time, b) == S::BadArgument);
    CHECK(nv_turing_bar_bind(chip(0x180), untouched, time, bar) == S::Unsupported);
    CHECK(nv_turing_bar_unbind(chip(0x1b2), untouched, time, 2) == S::Unsupported);
    CHECK(nv_turing_bar_unbind(chip(0x164), untouched, time, 0) == S::BadArgument);
    CHECK(untouched.writes().empty());
    mf::NvMemFifoAddressSpace other(arena, tables);
    CHECK(nv_turing_space_init(chip(0x164), other, 0x100000, kBar2) == S::Ok);
    b = bar;
    b.space = &other;   // not starting at 0
    CHECK(nv_turing_bar_bind(chip(0x164), untouched, time, b) == S::BadArgument);
    other.shutdown();
  }
  space.shutdown();
  CHECK(nv_turing_mem_status_name(S::AlreadyMapped)[0] != '?');
}

}  // namespace

int main() {
  format();
  page_kinds();
  mappings();
  tlb();
  bars();
  return nvturingtest::report("NvTuringMemoryTest");
}

