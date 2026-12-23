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

// Section 9 of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: the unit's entry encoders (worked out by hand here), and the MemoryAndSubmission
// unit's GGTT encoder, aliasing PPGTT (section 7 step 8 and the per-engine enable), fence registers and GGTT flush checked against the
// same section for the three chips. Where the wave 1 code differs from section 9 the test pins the difference down exactly (the status
// file's integration requests R1 to R3 name them), so that a change on either side shows up here.
#include <stdio.h>
#include <algorithm>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20;

Gen7Variant variant(uint16_t device, bool edram = false) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  v.edram = edram;
  return v;
}

const Gen7Variant kIvb = variant(0x0162), kByt = variant(0x0f31), kHsw = variant(0x0416), kHswE = variant(0x0d22, true);

uint32_t pte(const Gen7Variant& v, uint64_t a, Gen7Usage u, bool ro = false, bool ppgtt = false) {
  uint32_t e = 0xdeadbeef;
  if (encode_pte(v, a, u, ro, ppgtt, &e) != MemStatus::Ok) return 0xdeadbeef;
  return e;
}

void test_encode_by_hand() {
  constexpr uint64_t a = 0x12'3456'7000ull;   // bits 39:32 = 0x12
  // Ivy Bridge: 0x120 for the high bits, bits 2:1 the level.
  CHECK(pte(kIvb, a, Gen7Usage::Uncached) == 0x34567123u);
  CHECK(pte(kIvb, a, Gen7Usage::Shared) == 0x34567125u);
  CHECK(pte(kIvb, a, Gen7Usage::Scanout) == 0x34567123u);
  CHECK(pte(kIvb, a, Gen7Usage::ContextImage) == 0x34567127u);
  CHECK(pte(kIvb, a, Gen7Usage::Shared, false, true) == 0x34567125u);
  // Bay Trail: bit 1 writable, bit 2 snooped.
  CHECK(pte(kByt, a, Gen7Usage::Uncached) == 0x34567123u);
  CHECK(pte(kByt, a, Gen7Usage::Shared) == 0x34567127u);
  CHECK(pte(kByt, a, Gen7Usage::Shared, true) == 0x34567125u);
  CHECK(pte(kByt, a, Gen7Usage::Scanout) == 0x34567123u);
  CHECK(pte(kByt, a, Gen7Usage::Uncached, true, true) == 0x34567121u);
  // Haswell: bits 38:32 in 10:4, the 4-bit value in 11 and 3:1.
  CHECK(pte(kHsw, a, Gen7Usage::Uncached) == 0x34567121u);
  CHECK(pte(kHsw, a, Gen7Usage::Shared) == 0x34567125u);   // 0x2
  CHECK(pte(kHsw, a, Gen7Usage::Scanout) == 0x34567121u);  // no eDRAM: uncached
  CHECK(pte(kHswE, a, Gen7Usage::Shared) == 0x34567921u);  // 0x8: bit 11
  CHECK(pte(kHswE, a, Gen7Usage::Scanout) == 0x3456712fu); // 0x7
  CHECK(pte(kHswE, a, Gen7Usage::ContextImage) == 0x34567921u);
  // PPGTT on eDRAM parts: below 8.
  CHECK(pte(kHswE, a, Gen7Usage::Shared, false, true) == 0x34567125u);
  CHECK(pte(kHswE, a, Gen7Usage::ContextImage, false, true) == 0x34567125u);
  CHECK(pte(kHswE, a, Gen7Usage::Scanout, false, true) == 0x3456712fu);
  for (uint32_t u = 0; u < static_cast<uint32_t>(Gen7Usage::Count); ++u)
    for (const bool pp : {false, true}) CHECK(cache_value(kHswE, static_cast<Gen7Usage>(u), true) < 8 || !pp);
  // The widest addresses: bit 39 on Ivy Bridge and Bay Trail, not on Haswell.
  CHECK(pte(kIvb, 0x80'0000'0000ull, Gen7Usage::Uncached) == 0x00000803u);
  CHECK(pte(kByt, 0xff'ffff'f000ull, Gen7Usage::Uncached) == 0xfffffff3u);
  CHECK(pte(kHsw, 0x7f'ffff'f000ull, Gen7Usage::Uncached) == 0xfffff7f1u);
  uint32_t e = 0;
  CHECK(encode_pte(kHsw, 0x80'0000'0000ull, Gen7Usage::Uncached, false, false, &e) == MemStatus::BadArgument);
  CHECK(encode_pte(kIvb, 0x100'0000'0000ull, Gen7Usage::Uncached, false, false, &e) == MemStatus::BadArgument);
  CHECK(encode_pte(kIvb, 0x1800, Gen7Usage::Uncached, false, false, &e) == MemStatus::BadArgument);
  CHECK(encode_pte(kIvb, 0x1000, Gen7Usage::Uncached, true, false, &e) == MemStatus::BadArgument);   // no writable bit
  CHECK(encode_pte(kHsw, 0x1000, Gen7Usage::Uncached, true, false, &e) == MemStatus::BadArgument);
  CHECK(encode_pte(kIvb, 0x1000, Gen7Usage::Count, false, false, &e) == MemStatus::BadArgument);
}

void test_decode_round_trip() {
  const uint64_t addresses[] = {0x1000, 0xfffff000ull, 0x1'0000'0000ull, 0x12'3456'7000ull, 0x7f'ffff'f000ull, 0xff'ffff'f000ull};
  for (const Gen7Variant& v : {kIvb, kByt, kHsw, kHswE}) {
    for (const uint64_t a : addresses) {
      if ((a >> pte_address_bits(v)) != 0) continue;
      for (uint32_t u = 0; u < static_cast<uint32_t>(Gen7Usage::Count); ++u) {
        for (const bool pp : {false, true}) {
          for (const bool ro : {false, true}) {
            if (ro && !v.byt()) continue;
            uint32_t e = 0;
            CHECK(encode_pte(v, a, static_cast<Gen7Usage>(u), ro, pp, &e) == MemStatus::Ok);
            const Gen7Pte d = decode_pte(v, e);
            CHECK(d.valid && d.address == a && d.cache == cache_value(v, static_cast<Gen7Usage>(u), pp) && d.writable == !ro);
            // The wave 1 decoder reads the same address.
            CHECK(im::ggtt_decode(mem_device(v), e).address == a);
          }
        }
      }
    }
  }
  CHECK(!decode_pte(kIvb, 0x34567124u).valid);
}

// The wave 1 GGTT encoder against section 9. Equal where the three cache levels name the same thing; the differences are R1.
void test_wave1_ggtt_encoder() {
  constexpr uint64_t a = 0x12'3456'7000ull;
  auto wave1 = [](const Gen7Variant& v, im::CacheLevel c, bool ro = false) {
    im::GgttPage page;
    page.address = a;
    page.cache = c;
    page.read_only = ro;
    uint64_t e = 0;
    return im::ggtt_encode(mem_device(v), page, &e) == MemStatus::Ok ? static_cast<uint32_t>(e) : 0xdeadbeefu;
  };
  for (const Gen7Variant& v : {kIvb, kByt, kHsw, kHswE}) CHECK(wave1(v, im::CacheLevel::Uncached) == pte(v, a, Gen7Usage::Uncached));
  CHECK(wave1(kByt, im::CacheLevel::Cached) == pte(kByt, a, Gen7Usage::Shared));
  CHECK(wave1(kByt, im::CacheLevel::Cached, true) == pte(kByt, a, Gen7Usage::Shared, true));
  CHECK(wave1(kHsw, im::CacheLevel::Cached) == pte(kHsw, a, Gen7Usage::Shared));
  CHECK(wave1(kHswE, im::CacheLevel::Cached) == pte(kHswE, a, Gen7Usage::Shared));
  CHECK(wave1(kHsw, im::CacheLevel::DisplayWriteThrough) == pte(kHsw, a, Gen7Usage::Scanout));
  CHECK(wave1(kHswE, im::CacheLevel::DisplayWriteThrough) == pte(kHswE, a, Gen7Usage::Scanout));
  CHECK(wave1(kIvb, im::CacheLevel::DisplayWriteThrough) == pte(kIvb, a, Gen7Usage::Scanout));
  // R1: on Ivy Bridge the wave 1 "cached" level is L3 + LLC (3), which section 9 keeps for the context image; shared objects are LLC (2).
  CHECK(wave1(kIvb, im::CacheLevel::Cached) == pte(kIvb, a, Gen7Usage::ContextImage));
  CHECK(wave1(kIvb, im::CacheLevel::Cached) != pte(kIvb, a, Gen7Usage::Shared));
}

void test_pde_and_directory() {
  uint32_t e = 0;
  CHECK(encode_pde(0x12'3456'7000ull, &e) == MemStatus::Ok && e == 0x34567121u);
  CHECK(encode_pde(0x80'0000'0000ull, &e) == MemStatus::Ok && e == 0x00000801u);   // the 0xff0 form on every chip
  CHECK(encode_pde(0x1800, &e) == MemStatus::BadArgument && encode_pde(0x100'0000'0000ull, &e) == MemStatus::BadArgument);
  uint32_t base = 0;
  CHECK(pp_dir_base(0x1000, &base) == MemStatus::Ok && base == 0x01000000u);
  CHECK(pp_dir_base(16, &base) == MemStatus::Ok && base == (64u << 10));
  CHECK(pp_dir_base(0, &base) == MemStatus::Ok && base == 0);
  CHECK(pp_dir_base(8, &base) == MemStatus::BadArgument);
  CHECK(pp_dir_base((512u << 10) - 512, &base) == MemStatus::Ok);
  CHECK(pp_dir_base((512u << 10) - 496, &base) == MemStatus::BadArgument);
  // Scratch: valid and uncached; the PPGTT's read-only on Bay Trail.
  CHECK(scratch_ggtt_entry(kByt, 0x5000, &e) == MemStatus::Ok && e == 0x5003u);
  CHECK(scratch_ppgtt_entry(kByt, 0x5000, &e) == MemStatus::Ok && e == 0x5001u);
  CHECK(scratch_ppgtt_entry(kIvb, 0x5000, &e) == MemStatus::Ok && e == 0x5003u);
  CHECK(scratch_ppgtt_entry(kHswE, 0x5000, &e) == MemStatus::Ok && e == 0x5001u);
}

void test_mocs() {
  CHECK(mocs(kIvb, MocsUse::Default) == 1 && mocs(kByt, MocsUse::Default) == 1 && mocs(kHsw, MocsUse::Default) == 1);
  CHECK(mocs(kIvb, MocsUse::Uncached) == 0 && mocs(kByt, MocsUse::Uncached) == 0 && mocs(kHsw, MocsUse::Uncached) == 2);
  CHECK(mocs_ivb(true, true, true) == 7 && mocs_hsw(true, 3) == 7 && mocs_hsw(false, 2) == 4);
}

// A GTT window of 4-byte entries.
class Window final : public hardware::driver::IRegisterSpace {
 public:
  explicit Window(uint64_t entries) : e(entries, 0) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (bytes != 4 || offset / 4 >= e.size()) return ~uint64_t{0};
    return e[offset / 4];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 4 && offset / 4 < e.size()) e[offset / 4] = static_cast<uint32_t>(value);
  }
  uint64_t length() const override { return e.size() * 4; }
  std::vector<uint32_t> e;
};

struct MemRig {
  explicit MemRig(const Gen7Variant& variant)
      : v(variant), fw(gt.regs, time, {mem_device(v)}), uncore(gt.regs, time, fw, mem_device(v)), tlb(uncore), window(kEntries),
        ggtt(window, uncore, tlb, arena), aliasing(ggtt, uncore, arena), fences(uncore) {
    gt.follow_forcewake(true);
    gt.plain(0x14090, 0x00000004);   // GAC_ECO_BITS: a firmware bit that must survive
    gt.plain(0x4090, 0x00000010 | 0x40);   // GAM_ECOCHK: bit 4 set by the firmware, bit 6 (the Haswell clock-gating bit)
    scratch = arena.allocate_dma(4096, 4096);
    im::GgttConfig config;
    config.entries = kEntries;
    config.mappable_bytes = 256 * MiB;
    config.scratch_bus = reinterpret_cast<uint64_t>(scratch);
    init = ggtt.initialize(config);
  }
  static constexpr uint64_t kEntries = 256 * 1024;   // 1 GiB of GGTT
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  drivertest::DmaArena arena{16 * MiB};
  im::IntelMemForcewake fw;
  im::IntelMemUncore uncore;
  im::IntelMemTlb tlb;
  Window window;
  im::IntelMemGgtt ggtt;
  im::IntelMemAliasingPpgtt aliasing;
  im::IntelMemFences fences;
  void* scratch = nullptr;
  MemStatus init = MemStatus::NotReady;
};

void test_wave1_ggtt_and_flush(const Gen7Variant& v) {
  MemRig r(v);
  CHECK(r.init == MemStatus::Ok);
  uint32_t scratch = 0;
  CHECK(scratch_ggtt_entry(v, reinterpret_cast<uint64_t>(r.scratch), &scratch) == MemStatus::Ok);
  CHECK(r.window.e.front() == scratch && r.window.e.back() == scratch);   // section 7 step 5: every unused slot on scratch
  // Section 6: after entry writes, GFX_FLSH_CNTL_GEN6 = 1 and a read back (all three chips: the wave 1 code always flushes on gen 7).
  CHECK(!r.gt.regs.writes_to(0x101008).empty() && r.gt.regs.writes_to(0x101008).back() == 1);
  const size_t flushes = r.gt.regs.writes_to(0x101008).size();
  uint64_t address = 0;
  im::GgttPlacement placement;
  CHECK(r.ggtt.allocate(4096, placement, &address) == MemStatus::Ok);
  uint32_t mine = 0;
  CHECK(encode_pte(v, 0x7654'3000ull, Gen7Usage::ContextImage, false, false, &mine) == MemStatus::Ok);
  const uint64_t raw[1] = {mine};
  CHECK(r.ggtt.bind_raw(address, raw) == MemStatus::Ok);
  CHECK(r.window.e[address / 4096] == mine && r.ggtt.entry(address / 4096) == mine);
  CHECK(r.gt.regs.writes_to(0x101008).size() == flushes + 1);
  CHECK(r.gt.regs.read_count(0x101008) >= flushes + 1);
}

// Section 7 step 8 and section 9 "Aliasing PPGTT" against the wave 1 aliasing PPGTT.
void test_wave1_aliasing_ppgtt(const Gen7Variant& v) {
  MemRig r(v);
  CHECK(r.init == MemStatus::Ok);
  CHECK(r.aliasing.initialize() == MemStatus::Ok);
  const uint64_t slot = r.aliasing.directory_ggtt_address() / 4096;
  CHECK(slot % kPpgttSlotAlignment == 0);
  uint32_t base = 0;
  CHECK(pp_dir_base(slot, &base) == MemStatus::Ok && base == r.aliasing.directory_base());
  // Every directory entry points at the scratch table (one table for all): the PDE form of section 9.
  const uint32_t pde = r.window.e[slot];
  CHECK((pde & 0xFFFu) == ((pde & 0xFF0u) | 1u));   // only the valid bit among the control bits
  for (uint32_t i = 0; i < kPpgttDirectoryEntries; ++i) CHECK(r.window.e[slot + i] == pde);
  const uint64_t scratch_table = decode_pte(kIvb, pde).address;   // the 40-bit form on every chip
  const uint32_t* table = reinterpret_cast<const uint32_t*>(scratch_table);
  // R2: section 9 maps the scratch page read-only on Bay Trail; the wave 1 scratch table maps it writable on every chip.
  const Gen7Pte scratch_pte = decode_pte(v, table[0]);
  CHECK(scratch_pte.valid && scratch_pte.cache == 0 + (v.ivb() ? kIvbUncached : 0));
  CHECK(scratch_pte.writable);
  for (uint32_t i = 0; i < kPpgttTableEntries; ++i) CHECK(table[i] == table[0]);
  // Enable: GAC_ECO_BITS bits 9:8 = 3; GAM_ECOCHK Haswell 4:3 = 3, else bit 3 set and bit 4 clear; per engine RING_MODE bit 9, DCLV,
  // DIR_BASE.
  const uint32_t engines[] = {kRenderBase, kVideoBase, kBlitterBase, kVideoEnhanceBase};
  const uint32_t count = v.hsw() ? 4u : 3u;
  const MemStatus enabled = r.aliasing.enable(ArrayView<const uint32_t>(engines, count));
  if (enabled != MemStatus::Ok) printf("enable: %d\n", static_cast<int>(enabled));
  CHECK(enabled == MemStatus::Ok);
  CHECK(r.gt.regs.peek(0x14090) == (0x4u | (3u << 8)));
  CHECK(r.gt.regs.peek(0x4090) == (v.hsw() ? (0x40u | 0x18u) : (0x40u | 0x08u)));
  for (uint32_t i = 0; i < count; ++i) {
    CHECK(r.gt.regs.writes_to(engines[i] + 0x29c) == std::vector<uint64_t>{0x02000200u});
    CHECK(r.gt.regs.writes_to(engines[i] + 0x220) == std::vector<uint64_t>{0xFFFFFFFFu});
    CHECK(r.gt.regs.writes_to(engines[i] + 0x228) == std::vector<uint64_t>{base});
  }
  // A mapping: the leaf is the chip's GGTT form; the directory entry for it is the table's PDE.
  void* page = r.arena.allocate_dma(4096, 4096);
  const uint64_t bus = reinterpret_cast<uint64_t>(page);
  CHECK(r.aliasing.map(0x40000000, bus, 4096, im::CacheLevel::Cached) == MemStatus::Ok);
  const uint32_t new_pde = r.window.e[slot + (0x40000000u >> 22)];
  CHECK(new_pde != pde && (new_pde & 1u));
  const uint32_t* leaf_table = reinterpret_cast<const uint32_t*>(decode_pte(kIvb, new_pde).address);
  const uint32_t leaf = leaf_table[(0x40000000u >> 12) & 1023u];
  CHECK(decode_pte(v, leaf).address == bus);
  if (v.ivb()) {
    CHECK(leaf == pte(v, bus, Gen7Usage::ContextImage, false, true));   // R1: level 3, where section 9 has 2 for shared objects
  } else if (v.hsw() && v.edram) {
    CHECK(decode_pte(v, leaf).cache == kHswEdramWbAge3);                // R3: 0x8 in a PPGTT entry, where section 9 keeps below 8
    CHECK(leaf != pte(v, bus, Gen7Usage::Shared, false, true));
  } else {
    CHECK(leaf == pte(v, bus, Gen7Usage::Shared, false, true));
  }
  CHECK(r.aliasing.needs_reload());
}

// Section 9 "Tiling, fences": count, location, value, constraints, write order, restore.
void test_wave1_fences(const Gen7Variant& v) {
  MemRig r(v);
  const im::IntelMemDevice d = mem_device(v);
  CHECK(im::fence_count(d) == facts(v).fence_count && r.fences.count() == (v.byt() ? 16u : 32u));
  for (uint32_t n = 0; n < r.fences.count(); ++n) CHECK(im::fence_register(d, n) == 0x100000u + 8u * n);
  CHECK(im::max_pitch(d) == 0x800);
  auto doc_value = [](uint64_t start, uint64_t size, uint32_t stride, bool y) {
    return ((start + size - 4096) << 32) | start | (uint64_t{stride / 128 - 1} << 32) | (uint64_t{y} << 1) | 1u;
  };
  struct Case { uint64_t start, size; uint32_t stride; im::Tiling tiling; };
  const Case cases[] = {
      {0x100000, 0x40000, 4096, im::Tiling::X}, {0x0, 0x1000000, 512, im::Tiling::X}, {0x200000, 0x80000, 128, im::Tiling::Y},
      {0x3000, 0x200000, 0x800 * 128, im::Tiling::X}, {0x10000000, 0x4000000, 0x400 * 128, im::Tiling::Y},
  };
  for (const Case& c : cases) {
    im::FenceRegion region{c.start, c.size, c.stride, c.tiling};
    uint64_t value = 0;
    CHECK(im::fence_encode(d, region, &value) == MemStatus::Ok);
    CHECK(value == doc_value(c.start, c.size, c.stride, c.tiling == im::Tiling::Y));
  }
  // Constraints: a pitch above 0x800 units, not a multiple of the tile width, zero.
  uint64_t value = 0;
  CHECK(im::fence_encode(d, {0, 0x100000, 0x801 * 128, im::Tiling::Y}, &value) == MemStatus::BadArgument);
  CHECK(im::fence_encode(d, {0, 0x100000, 128, im::Tiling::X}, &value) == MemStatus::BadArgument);
  CHECK(im::fence_encode(d, {0, 0x100000, 0, im::Tiling::Y}, &value) == MemStatus::BadArgument);
  uint64_t fenced = 0, alignment = 0;
  CHECK(im::fence_layout(d, 100000, 4096, im::Tiling::X, &fenced, &alignment) == MemStatus::Ok && fenced == 4u * 4096 * 8);
  CHECK(im::fence_layout(d, 100000, 4096, im::Tiling::Y, &fenced, &alignment) == MemStatus::Ok && fenced == 4096u * 32);
  CHECK(alignment == 4096);
  // Write order: low 0, read low, high, low, read low.
  im::FenceRegion region{0x100000, 0x40000, 4096, im::Tiling::X};
  uint32_t index = 99;
  CHECK(r.fences.pin(7, region, nullptr, &index) == MemStatus::Ok && index < r.fences.count());
  const uint32_t low = 0x100000u + 8u * index;
  std::vector<std::pair<uint64_t, bool>> order;
  for (const auto& a : r.gt.regs.accesses())
    if (a.offset == low || a.offset == low + 4) order.push_back({a.offset, a.write});
  const std::vector<std::pair<uint64_t, bool>> expected = {{low, true}, {low, false}, {low + 4, true}, {low, true}, {low, false}};
  CHECK(order == expected);
  const uint64_t doc = doc_value(0x100000, 0x40000, 4096, false);
  CHECK(r.gt.regs.peek(low) == static_cast<uint32_t>(doc) && r.gt.regs.peek(low + 4) == (doc >> 32));
  // Lost in a reset: rewritten from the software state.
  r.gt.regs.poke(low, 0);
  r.gt.regs.poke(low + 4, 0);
  CHECK(r.fences.restore() == MemStatus::Ok);
  CHECK(r.gt.regs.peek(low) == static_cast<uint32_t>(doc) && r.gt.regs.peek(low + 4) == (doc >> 32));
  r.fences.unpin(7);
  CHECK(r.fences.release(7) == MemStatus::Ok && r.gt.regs.peek(low) == 0);
}

}  // namespace

int main() {
  test_encode_by_hand();
  test_decode_round_trip();
  test_wave1_ggtt_encoder();
  test_pde_and_directory();
  test_mocs();
  for (const Gen7Variant& v : {kIvb, kByt, kHsw, kHswE}) {
    test_wave1_ggtt_and_flush(v);
    test_wave1_aliasing_ppgtt(v);
    test_wave1_fences(v);
  }
  if (g_failed) {
    printf("IntelGen7MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7MemoryTest: all passed\n");
  return 0;
}
