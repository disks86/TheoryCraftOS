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

// Host test of the GFX9 memory controller and VM hubs (docs/Hardware/AMD/Vega.md 7.2, 9.1-9.7, 9.10, 10.4, 15.2) against the register
// BAR model and the invalidation-engine model: the generated hub layouts (checked against AmdgpuCore's tables of the same hubs), the
// per-chip hub rules, the context geometry, every register of the hub init on bare metal, on a VF (Vega 10 and others), with PDB0, with
// the last-256-KiB bug and on Aldebaran, disable, fault defaults and interrupts, the CPU flush (semaphore, dummy read, time-outs, a dead
// device, the Vega 20 hive), the ring flush, the fault status, MMHUB clock gating, the FB / XGMI reads, the MC windows, the GART table,
// the MTYPE choice and PTE flags, the fault IV, HDP init / invalidate / light sleep / RAS, the 7.2 step 5 order with its failure paths,
// the PASID flush, and several threads flushing at once.
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Hub.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9HubEngine;
namespace pte = hardware::amd_core::pte;
using hardware::amd_core::Mtype;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGc = 0x2000, kMm = 0x1A000, kHdp = 0x0F20, kAthub = 0x0C20, kNbio2 = 0x0D20;

uint64_t word_of(Chip chip, HubId id, hardware::amd_core::reg::Reg r) {
  const Bases b = bases(chip);
  const uint32_t* base = id == HubId::kGfx ? b.gc : b.mmhub;
  const uint32_t stride = (id == HubId::kMm1) ? 0x3000 : 0;
  return uint64_t{base[r.segment]} + r.offset + stride;
}
uint64_t byte_of(Chip chip, HubId id, hardware::amd_core::reg::Reg r) { return 4 * word_of(chip, id, r); }

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10, bool vf = false, uint8_t rev = 0)
      : chip(chip), mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), nbio(mmio, chip, bases(chip), vf), gmc(mmio, chip, rev, bases(chip), vf) {
    for (uint32_t i = 0; i < gmc.hub_count(); ++i) {
      const HubId id = static_cast<HubId>(i);
      const hub::Layout* L = hub_layout(chip, id);
      if (!L) continue;
      engines[i] = new FakeAmdGfx9HubEngine(gpu.bar, word_of(chip, id, L->inv_sem) + 17, word_of(chip, id, L->inv_req) + 17,
                                            word_of(chip, id, L->inv_ack) + 17, hub_uses_semaphore(chip, id, vf));
    }
  }
  ~Rig() {
    for (FakeAmdGfx9HubEngine* e : engines) delete e;
  }
  uint64_t b(HubId id, hardware::amd_core::reg::Reg r) const { return byte_of(chip, id, r); }
  uint64_t peek(HubId id, hardware::amd_core::reg::Reg r, uint32_t extra = 0) { return gpu.bar.peek(b(id, r) + 4ull * extra); }
  Chip chip;
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9Nbio nbio;
  AmdGfx9Gmc gmc;
  FakeAmdGfx9HubEngine* engines[3] = {nullptr, nullptr, nullptr};
};

HubInitConfig basic_config(Chip chip, uint8_t rev = 0) {
  HubInitConfig c;
  c.fb_start = 0x0000008000000000ull;
  c.fb_end = c.fb_start + (8ull << 30) - 1;
  c.gart_start = 0;
  c.gart_end = (512ull << 20) - 1;
  c.gart_pde = 0x0000008000100000ull | 1;
  c.scratch_page = 0x0000123456789000ull;
  c.dummy_page = 0x0000ABCDEF012000ull;
  c.geometry = vm_geometry(chip, rev);
  return c;
}

// --- Layouts and rules ---------------------------------------------------------------------------------------------------------------

bool same(hardware::amd_core::reg::Reg a, hardware::amd_core::reg::Reg b) { return a.segment == b.segment && a.offset == b.offset; }
bool same(hardware::driver::RegisterField a, hardware::driver::RegisterField b) { return a.shift == b.shift && a.bits == b.bits; }

void test_layouts_agree_with_amdgpu_core() {
  namespace core = hardware::amd_core::reg;
  const struct {
    const hub::Layout* mine;
    const core::HubLayout* theirs;
  } pairs[] = {{&hub::kGfxhub, &core::kGfxhub1_0}, {&hub::kMmhub1_0, &core::kMmhub1_0}};
  for (const auto& p : pairs) {
    const hub::Layout& m = *p.mine;
    const core::HubLayout& t = *p.theirs;
    CHECK(same(m.fb_location_base, t.fb_location_base));
    CHECK(same(m.fb_location_top, t.fb_location_top));
    CHECK(same(m.agp_base, t.agp_base) && same(m.agp_bot, t.agp_bot) && same(m.agp_top, t.agp_top));
    CHECK(same(m.system_aperture_low, t.system_aperture_low) && same(m.system_aperture_high, t.system_aperture_high));
    CHECK(same(m.default_addr_lsb, t.default_addr_lsb) && same(m.default_addr_msb, t.default_addr_msb));
    CHECK(same(m.l1_tlb_cntl, t.l1_tlb_cntl) && same(m.l1_mtype, t.l1_tlb_cntl_mtype));
    CHECK(same(m.l2_cntl, t.l2_cntl) && same(m.l2_cntl2, t.l2_cntl2) && same(m.l2_cntl3, t.l2_cntl3) && same(m.l2_cntl4, t.l2_cntl4));
    CHECK(same(m.l2_bank_select, t.l2_cntl3_bank_select) && same(m.l2_bigk_fragment_size, t.l2_cntl3_l2_cache_bigk_fragment_size));
    CHECK(same(m.fault_cntl, t.fault_cntl) && same(m.fault_cntl2, t.fault_cntl2) && same(m.fault_status, t.fault_status));
    CHECK(same(m.fault_crash_on_retry, t.fault_cntl_crash_on_retry_fault));
    CHECK(same(m.fault_default_lo, t.fault_default_lo) && same(m.identity_offset_hi, t.identity_offset_hi));
    CHECK(same(m.context0_cntl, t.context0_cntl) && same(m.context1_cntl, t.context1_cntl));
    CHECK(same(m.ctx_page_table_depth, t.context1_cntl_page_table_depth));
    CHECK(same(m.ctx_retry_permission_or_invalid_page_fault, t.context1_cntl_retry_permission_or_invalid_page_fault));
    CHECK(same(m.context0_base_lo, t.context0_base_lo) && same(m.context0_start_lo, t.context0_start_lo) &&
          same(m.context0_end_hi, t.context0_end_hi));
    CHECK(same(m.inv_sem, t.inv_sem) && same(m.inv_req, t.inv_req) && same(m.inv_ack, t.inv_ack));
    CHECK(same(m.inv_range_lo, t.inv_range_lo) && same(m.inv_range_hi, t.inv_range_hi));
    CHECK(same(m.req_flush_type, t.inv_req_flush_type) && same(m.req_l1_ptes, t.inv_req_invalidate_l1_ptes));
  }
  // The fields the AmdgpuCore layout does not carry.
  CHECK(same(hub::kGfxhub.l1_atc_en, {13, 1}));
  CHECK(same(hub::kMmhub1_0.l1_atc_en, {13, 1}));
  CHECK(same(hub::kGfxhub.status_fed, {30, 1}));
  CHECK(hub::kMmhub1_0.status_fed.mask() == 0);
  CHECK(same(hub::kMmhub1_0.atc_l2_misc_cg, {0, 0x064A}));
  CHECK(same(hub::kMmhub1_0.dagb0_cntl_misc2, {0, 0x0063}) && same(hub::kMmhub1_0.dagb1_cntl_misc2, {0, 0x00E3}));
  CHECK(!hub::kGfxhub.atc_l2_misc_cg.present());
  CHECK(same(hub::kGfxhub.fb_offset, {0, 0x096B}));
  CHECK(!hub::kMmhub1_0.fb_offset.present());
  // MMHUB 9.4.1: segment 1 of the Arcturus MMHUB, hub 1 at +0x3000.
  CHECK(same(hub::kMmhub9_4.context0_cntl, {1, 0x0A00}) && same(hub::kMmhub9_4.fb_location_base, {1, 0x0B00}));
  CHECK_EQ(hub::kMmhub9_4.instance_stride, 0x3000u);
}

void test_hub_rules() {
  CHECK(hub_layout(Chip::kVega10, HubId::kGfx) == &hub::kGfxhub);
  CHECK(hub_layout(Chip::kVega10, HubId::kMm0) == &hub::kMmhub1_0);
  CHECK(hub_layout(Chip::kVega10, HubId::kMm1) == nullptr);
  CHECK(hub_layout(Chip::kRenoir, HubId::kMm0) == &hub::kMmhub1_0);
  CHECK(hub_layout(Chip::kArcturus, HubId::kMm0) == &hub::kMmhub9_4);
  CHECK(hub_layout(Chip::kArcturus, HubId::kMm1) == &hub::kMmhub9_4);
  CHECK(hub_layout(Chip::kAldebaran, HubId::kMm0) == nullptr);   // MMHUB 1.7 (gap G-MMHUB17)
  CHECK(hub_exists(Chip::kAldebaran, HubId::kMm0));
  CHECK(!hub_exists(Chip::kVega20, HubId::kMm1));
  // Semaphore: MMHUB only, not on a VF, Picasso or Aldebaran.
  CHECK(!hub_uses_semaphore(Chip::kVega10, HubId::kGfx, false));
  CHECK(hub_uses_semaphore(Chip::kVega10, HubId::kMm0, false));
  CHECK(!hub_uses_semaphore(Chip::kVega10, HubId::kMm0, true));
  CHECK(!hub_uses_semaphore(Chip::kPicasso, HubId::kMm0, false));
  CHECK(hub_uses_semaphore(Chip::kRaven2, HubId::kMm0, false));
  CHECK(hub_uses_semaphore(Chip::kArcturus, HubId::kMm1, false));
  CHECK(!hub_uses_semaphore(Chip::kAldebaran, HubId::kMm0, false));
  // Dummy read: GFXHUB below 9.4.2.
  CHECK(hub_needs_dummy_read(Chip::kVega10, HubId::kGfx));
  CHECK(hub_needs_dummy_read(Chip::kArcturus, HubId::kGfx));
  CHECK(!hub_needs_dummy_read(Chip::kAldebaran, HubId::kGfx));
  CHECK(!hub_needs_dummy_read(Chip::kVega10, HubId::kMm0));
  // Request words.
  CHECK_EQ(invalidate_request(hub::kGfxhub, 0, FlushType::kLegacy), 0x007C0001u);
  CHECK_EQ(invalidate_request(hub::kGfxhub, 3, FlushType::kHeavyweight), 0x007E0008u);
  CHECK_EQ(invalidate_request(hub::kMmhub9_4, 15, FlushType::kLightweight), 0x007D8000u);
}

void test_context_geometry() {
  ContextGeometry g;
  CHECK(context_geometry(vm_geometry(Chip::kVega10, 0), &g));
  CHECK_EQ(g.depth, 3u);
  CHECK_EQ(g.block_size, 0u);
  CHECK_EQ(g.bank_select, 9u);
  CHECK_EQ(g.bigk_fragment_size, 6u);
  CHECK_EQ(g.max_pfn, 1ull << 36);
  CHECK(context_geometry(vm_geometry(Chip::kArcturus, 0), &g));
  CHECK_EQ(g.depth, 2u);
  CHECK_EQ(g.block_size, 9u);
  CHECK_EQ(g.bank_select, 12u);
  CHECK_EQ(g.bigk_fragment_size, 9u);
  CHECK(context_geometry(vm_geometry(Chip::kRaven, 8), &g));   // later Raven: 3 levels with translate-further
  CHECK_EQ(g.depth, 1u);
  CHECK_EQ(g.max_pfn, ((1ull << 47) + (1ull << 39)) >> 12);
  CHECK(context_geometry(vm_geometry(Chip::kRaven, 1), &g));   // first Raven silicon: 4 levels
  CHECK_EQ(g.depth, 3u);
  CHECK(!context_geometry(VmGeometry{1ull << 48, 5, 9, false}, &g));
  CHECK(!context_geometry(VmGeometry{1ull << 48, 1, 9, false}, &g));
  CHECK(!context_geometry(VmGeometry{0x800, 4, 9, false}, &g));
}

// --- Hub init ------------------------------------------------------------------------------------------------------------------------

void check_full_init(Rig& rig, HubId id, const HubInitConfig& c) {
  const hub::Layout& L = *hub_layout(rig.chip, id);
  CHECK_EQ(rig.peek(id, L.context0_base_lo), static_cast<uint32_t>(c.gart_pde));
  CHECK_EQ(rig.peek(id, L.context0_base_hi), c.gart_pde >> 32);
  CHECK_EQ(rig.peek(id, L.context0_start_lo), c.gart_start >> 12);
  CHECK_EQ(rig.peek(id, L.context0_end_lo), c.gart_end >> 12);
  CHECK_EQ(rig.peek(id, L.context0_end_hi), c.gart_end >> 44);
  CHECK_EQ(rig.peek(id, L.agp_base), 0u);
  CHECK_EQ(rig.peek(id, L.agp_bot), 0xFFFFFFu);
  CHECK_EQ(rig.peek(id, L.agp_top), 0u);
  CHECK_EQ(rig.peek(id, L.system_aperture_low), c.fb_start >> 18);
  CHECK_EQ(rig.peek(id, L.system_aperture_high), c.fb_end >> 18);
  CHECK_EQ(rig.peek(id, L.default_addr_lsb), static_cast<uint32_t>(c.scratch_page >> 12));
  CHECK_EQ(rig.peek(id, L.default_addr_msb), c.scratch_page >> 44);
  CHECK_EQ(rig.peek(id, L.fault_default_lo), static_cast<uint32_t>(c.dummy_page >> 12));
  CHECK_EQ(rig.peek(id, L.fault_default_hi), c.dummy_page >> 44);
  CHECK_EQ(rig.peek(id, L.fault_cntl2), id == HubId::kGfx ? 0xC0000u : 0x40000u);   // retry interrupt on GFXHUB only
  CHECK_EQ(rig.peek(id, L.l1_tlb_cntl), 0x3859u);   // ENABLE_L1_TLB, SYSTEM_ACCESS_MODE 3, ADM, MTYPE UC, ATC_EN
  CHECK_EQ(rig.peek(id, L.l2_cntl3), 0x80130009u);
  CHECK_EQ(rig.peek(id, L.l2_cntl4), 0x01u);
  CHECK_EQ(rig.peek(id, L.context0_cntl), 0x1u);
  CHECK_EQ(rig.peek(id, L.identity_low_lo), 0xFFFFFFFFu);
  CHECK_EQ(rig.peek(id, L.identity_low_hi), 0xFu);
  for (uint32_t n = 1; n < 16; ++n) {
    CHECK_EQ(rig.peek(id, L.context0_cntl, n), 0x555407u);   // depth 3, block 0, every *_ENABLE_DEFAULT
    CHECK_EQ(rig.peek(id, L.context0_start_lo, 2 * n), 0u);
    CHECK_EQ(rig.peek(id, L.context0_end_lo, 2 * n), 0xFFFFFFFFu);
    CHECK_EQ(rig.peek(id, L.context0_end_hi, 2 * n), 0xFu);
  }
  for (uint32_t e = 0; e < 18; ++e) {
    CHECK_EQ(rig.peek(id, L.inv_range_lo, 2 * e), 0xFFFFFFFFu);
    CHECK_EQ(rig.peek(id, L.inv_range_hi, 2 * e), 0x1Fu);
  }
}

void test_init_bare_metal() {
  Rig rig;
  const HubInitConfig c = basic_config(Chip::kVega10);
  for (HubId id : {HubId::kGfx, HubId::kMm0}) {
    const hub::Layout& L = *hub_layout(Chip::kVega10, id);
    // VM_L2_CNTL keeps the bits 9.5 does not name and clears PDE_FAULT_CLASSIFICATION.
    rig.gpu.bar.poke(rig.b(id, L.l2_cntl), (1u << 11) | (1u << 18) | (3u << 19));
    rig.gpu.bar.poke(rig.b(id, L.l2_cntl3), 0x12345678);   // overwritten from the reset value
    CHECK(rig.gmc.hub(id).init(c) == HubStatus::kOk);
    check_full_init(rig, id, c);
    CHECK_EQ(rig.peek(id, L.l2_cntl), (1u << 11) | 0x3u | (1u << 19));
    CHECK_EQ(rig.peek(id, L.l2_cntl2), 0x3u);
  }
  // Translate-further geometry (Arcturus): VM_L2_CNTL3 and contexts 1-15.
  Rig arct(Chip::kArcturus);
  HubInitConfig ac = basic_config(Chip::kArcturus);
  ac.retry_faults = true;
  CHECK(arct.gmc.hub(HubId::kMm1).init(ac) == HubStatus::kOk);
  const hub::Layout& M = hub::kMmhub9_4;
  CHECK_EQ(arct.peek(HubId::kMm1, M.l2_cntl3), 0x8014800Cu);
  CHECK_EQ(arct.peek(HubId::kMm1, M.context0_cntl, 5), 0x555400u | 1u | (2u << 1) | (9u << 3) | (1u << 7));
  CHECK_EQ(arct.gpu.bar.peek(4ull * (0x1A000 + 0x3000 + 0x0A00 + 5)), 0x555400u | 1u | (2u << 1) | (9u << 3) | (1u << 7));
  CHECK_EQ(arct.gpu.bar.peek(4ull * (0x1A000 + 0x0A00 + 5)), 0u);   // hub 0 untouched
}

void test_init_virtual_function() {
  // Vega 20 VF: no aperture, no L2, no identity aperture; context 0, L1 and contexts 1-15 are written.
  Rig vf(Chip::kVega20, true);
  const hub::Layout& L = hub::kGfxhub;
  const HubInitConfig base = basic_config(Chip::kVega20);
  HubInitConfig c = base;
  c.virtual_function = true;
  CHECK(vf.gmc.hub(HubId::kGfx).init(c) == HubStatus::kOk);
  CHECK(vf.gpu.bar.writes_to(vf.b(HubId::kGfx, L.system_aperture_low)).empty());
  CHECK(vf.gpu.bar.writes_to(vf.b(HubId::kGfx, L.agp_bot)).empty());
  CHECK(vf.gpu.bar.writes_to(vf.b(HubId::kGfx, L.fault_cntl2)).empty());
  CHECK(vf.gpu.bar.writes_to(vf.b(HubId::kGfx, L.l2_cntl)).empty());
  CHECK(vf.gpu.bar.writes_to(vf.b(HubId::kGfx, L.l2_cntl3)).empty());
  CHECK(vf.gpu.bar.writes_to(vf.b(HubId::kGfx, L.identity_low_lo)).empty());
  CHECK_EQ(vf.peek(HubId::kGfx, L.l1_tlb_cntl), 0x3859u);
  CHECK_EQ(vf.peek(HubId::kGfx, L.context0_base_lo), static_cast<uint32_t>(c.gart_pde));
  CHECK_EQ(vf.peek(HubId::kGfx, L.context0_cntl, 7), 0x555407u);
  // Vega 10 VF programs the aperture, but still no L2.
  Rig v10(Chip::kVega10, true);
  CHECK(v10.gmc.hub(HubId::kMm0).init(c) == HubStatus::kOk);
  CHECK_EQ(v10.peek(HubId::kMm0, hub::kMmhub1_0.system_aperture_low), c.fb_start >> 18);
  CHECK(v10.gpu.bar.writes_to(v10.b(HubId::kMm0, hub::kMmhub1_0.l2_cntl3)).empty());
}

void test_init_pdb0_and_quirks() {
  Rig rig(Chip::kAldebaran);
  HubInitConfig c = basic_config(Chip::kAldebaran);
  c.pdb0 = true;
  c.xgmi_cpu_attached = true;
  c.gart_start = 0x0000004000000000ull;
  c.gart_end = c.gart_start + (512ull << 20) - 1;
  const hub::Layout& L = hub::kGfxhub;
  CHECK(rig.gmc.hub(HubId::kGfx).init(c) == HubStatus::kOk);
  CHECK_EQ(rig.peek(HubId::kGfx, L.context0_start_lo), static_cast<uint32_t>(c.fb_start >> 12));   // START = fb_start
  CHECK_EQ(rig.peek(HubId::kGfx, L.context0_start_hi), c.fb_start >> 44);
  CHECK_EQ(rig.peek(HubId::kGfx, L.fb_location_top), 0u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.fb_location_base), 0x00FFFFFFu);
  CHECK_EQ(rig.peek(HubId::kGfx, L.agp_top), 0u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.agp_bot), 0x00FFFFFFu);
  CHECK_EQ(rig.peek(HubId::kGfx, L.system_aperture_low), 0x3FFFFFFFu);
  CHECK_EQ(rig.peek(HubId::kGfx, L.system_aperture_high), 0u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.l2_cntl4), 0xC1u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.context0_cntl), 0x1u | (1u << 1) | (12u << 3));
  // Aldebaran always retries.
  CHECK((rig.peek(HubId::kGfx, L.context0_cntl, 3) & (1u << 7)) != 0);
  // Aldebaran's MMHUB is not programmable here.
  CHECK(rig.gmc.hub(HubId::kMm0).init(c) == HubStatus::kAbsent);

  // Raven2: the aperture ends one 256 KiB unit later.
  Rig r2(Chip::kRaven2, false, 8);
  const HubInitConfig rc = basic_config(Chip::kRaven2, 8);
  CHECK(r2.gmc.hub(HubId::kMm0).init(rc) == HubStatus::kOk);
  CHECK_EQ(r2.peek(HubId::kMm0, hub::kMmhub1_0.system_aperture_high), (rc.fb_end >> 18) + 1);
  // An AGP window above VRAM moves the high end.
  Rig agp;
  HubInitConfig ag = basic_config(Chip::kVega10);
  ag.agp_start = 0x0000010000000000ull;
  ag.agp_end = ag.agp_start + (64ull << 30) - 1;
  CHECK(agp.gmc.hub(HubId::kGfx).init(ag) == HubStatus::kOk);
  CHECK_EQ(agp.peek(HubId::kGfx, hub::kGfxhub.agp_bot), ag.agp_start >> 24);
  CHECK_EQ(agp.peek(HubId::kGfx, hub::kGfxhub.agp_top), ag.agp_end >> 24);
  CHECK_EQ(agp.peek(HubId::kGfx, hub::kGfxhub.system_aperture_high), ag.agp_end >> 18);
  CHECK_EQ(agp.peek(HubId::kGfx, hub::kGfxhub.system_aperture_low), ag.fb_start >> 18);
}

void test_init_bad_config() {
  Rig rig;
  HubInitConfig c = basic_config(Chip::kVega10);
  c.fb_end = c.fb_start - 1;
  rig.gpu.bar.clear_log();
  CHECK(rig.gmc.hub(HubId::kGfx).init(c) == HubStatus::kBadConfig);
  c = basic_config(Chip::kVega10);
  c.gart_start = 0x800;
  CHECK(rig.gmc.hub(HubId::kGfx).init(c) == HubStatus::kBadConfig);
  c = basic_config(Chip::kVega10);
  c.geometry.levels = 0;
  CHECK(rig.gmc.hub(HubId::kGfx).init(c) == HubStatus::kBadConfig);
  CHECK(rig.gpu.bar.writes().empty());
  CHECK(rig.gmc.hub(HubId::kMm1).init(basic_config(Chip::kVega10)) == HubStatus::kAbsent);
}

void test_disable_faults_and_interrupts() {
  Rig rig;
  const hub::Layout& L = hub::kGfxhub;
  CHECK(rig.gmc.hub(HubId::kGfx).init(basic_config(Chip::kVega10)) == HubStatus::kOk);
  CHECK(rig.gmc.hub(HubId::kGfx).set_fault_interrupts(true) == HubStatus::kOk);
  for (uint32_t n = 0; n < 16; ++n) CHECK((rig.peek(HubId::kGfx, L.context0_cntl, n) & 0x2AAA00u) == 0x2AAA00u);
  CHECK(rig.gmc.hub(HubId::kGfx).set_fault_interrupts(false) == HubStatus::kOk);
  for (uint32_t n = 0; n < 16; ++n) CHECK((rig.peek(HubId::kGfx, L.context0_cntl, n) & 0x2AAA00u) == 0);
  CHECK_EQ(rig.peek(HubId::kGfx, L.context0_cntl, 4), 0x555407u);   // the rest kept

  rig.gpu.bar.poke(rig.b(HubId::kGfx, L.fault_cntl), 0x3FFFE000u);   // the client-ID fields stay
  CHECK(rig.gmc.hub(HubId::kGfx).set_fault_default(true) == HubStatus::kOk);
  CHECK_EQ(rig.peek(HubId::kGfx, L.fault_cntl), 0x3FFFFFFCu);
  CHECK(rig.gmc.hub(HubId::kGfx).set_fault_default(false) == HubStatus::kOk);
  CHECK_EQ(rig.peek(HubId::kGfx, L.fault_cntl), 0xFFFFE000u);

  CHECK(rig.gmc.hub(HubId::kGfx).disable() == HubStatus::kOk);
  for (uint32_t n = 0; n < 16; ++n) CHECK_EQ(rig.peek(HubId::kGfx, L.context0_cntl, n), 0u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.l1_tlb_cntl), 0x3859u & ~0x41u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.l2_cntl) & 1u, 0u);
  CHECK_EQ(rig.peek(HubId::kGfx, L.l2_cntl3), 0u);
}

// --- Flushes -------------------------------------------------------------------------------------------------------------------------

void test_cpu_flush() {
  Rig rig;
  const hub::Layout& G = hub::kGfxhub;
  const hub::Layout& M = hub::kMmhub1_0;
  // GFXHUB: no semaphore, one dummy read of the request register.
  CHECK(rig.gmc.flush_vmid(5, HubId::kGfx, FlushType::kLegacy) == HubStatus::kOk);
  CHECK(rig.engines[0]->requests() == std::vector<uint32_t>{0x007C0020u});
  CHECK_EQ(rig.gpu.bar.read_count(rig.b(HubId::kGfx, G.inv_req) + 4 * 17), 1u);
  CHECK_EQ(rig.gpu.bar.read_count(rig.b(HubId::kGfx, G.inv_sem) + 4 * 17), 0u);
  // MMHUB: the semaphore is taken and released, no dummy read.
  CHECK(rig.gmc.flush_vmid(5, HubId::kMm0, FlushType::kLightweight) == HubStatus::kOk);
  CHECK(rig.engines[1]->requests() == std::vector<uint32_t>{0x007D0020u});
  CHECK_EQ(rig.engines[1]->acquired(), 1u);
  CHECK_EQ(rig.engines[1]->released(), 1u);
  CHECK_EQ(rig.engines[1]->unheld_requests(), 0u);
  CHECK_EQ(rig.gpu.bar.read_count(rig.b(HubId::kMm0, M.inv_req) + 4 * 17), 0u);
  // Bad arguments.
  CHECK(rig.gmc.flush_vmid(16, HubId::kGfx, FlushType::kLegacy) == HubStatus::kBadConfig);
  CHECK(rig.gmc.flush_vmid(0, HubId::kMm1, FlushType::kLegacy) == HubStatus::kAbsent);

  // No acknowledge: a time-out, and the semaphore is still released.
  rig.engines[1]->clear();
  rig.engines[1]->set_deaf(true);
  CHECK(rig.gmc.flush_vmid(2, HubId::kMm0, FlushType::kLegacy) == HubStatus::kAckTimeout);
  CHECK_EQ(rig.engines[1]->released(), 1u);
  CHECK(!rig.engines[1]->held());
  rig.engines[1]->set_deaf(false);
  // The semaphore never granted: nothing is requested.
  rig.engines[1]->clear();
  rig.engines[1]->set_never_grant(true);
  CHECK(rig.gmc.flush_vmid(2, HubId::kMm0, FlushType::kLegacy) == HubStatus::kSemaphoreTimeout);
  CHECK(rig.engines[1]->requests().empty());
  rig.engines[1]->set_never_grant(false);
  // A dead device: all-ones is not a granted semaphore or an acknowledge.
  rig.gpu.bar.set_dead(true);
  CHECK(rig.gmc.flush_vmid(2, HubId::kMm0, FlushType::kLegacy) == HubStatus::kDeviceLost);
  CHECK(rig.gmc.flush_vmid(2, HubId::kGfx, FlushType::kLegacy) == HubStatus::kDeviceLost);
  rig.gpu.bar.set_dead(false);

  // Aldebaran GFXHUB: no dummy read; MMHUB: not programmable.
  Rig alde(Chip::kAldebaran);
  CHECK(alde.gmc.flush_vmid(1, HubId::kGfx, FlushType::kLegacy) == HubStatus::kOk);
  CHECK_EQ(alde.gpu.bar.read_count(alde.b(HubId::kGfx, G.inv_req) + 4 * 17), 0u);
  CHECK(alde.gmc.flush_vmid(1, HubId::kMm0, FlushType::kLegacy) == HubStatus::kAbsent);
  // A VF never takes the semaphore.
  Rig vf(Chip::kVega10, true);
  CHECK(vf.gmc.flush_vmid(4, HubId::kMm0, FlushType::kLegacy) == HubStatus::kOk);
  CHECK_EQ(vf.engines[1]->acquired(), 0u);
  // Arcturus: both MMHUB instances, at +0x3000 for the second.
  Rig arct(Chip::kArcturus);
  CHECK(arct.gmc.flush_vmid_all_hubs(6, FlushType::kLegacy) == HubStatus::kOk);
  for (int i = 0; i < 3; ++i) CHECK(arct.engines[i]->requests() == std::vector<uint32_t>{0x007C0040u});
  CHECK_EQ(arct.engines[2]->acquired(), 1u);
}

void test_vega20_hive_flush() {
  Rig rig(Chip::kVega20);
  rig.gpu.bar.poke(4ull * (kGc + xgmi_reg::kLfbCntlVega20), (1u << 4) | 1u);   // two nodes, this one is node 1
  rig.gpu.bar.poke(4ull * (kGc + xgmi_reg::kLfbSizeVega20), 0x200);
  XgmiInfo x;
  CHECK(rig.gmc.read_xgmi(&x) == GmcStatus::kOk);
  CHECK(rig.gmc.hive_heavyweight_first());
  CHECK(rig.gmc.flush_vmid(3, HubId::kMm0, FlushType::kLegacy) == HubStatus::kOk);
  CHECK(rig.engines[1]->requests() == (std::vector<uint32_t>{0x007E0008u, 0x007C0008u}));   // heavyweight first
  CHECK_EQ(rig.engines[1]->acquired(), 2u);
  CHECK_EQ(rig.engines[1]->overlaps(), 0u);
  // A single-node Vega 20 does not.
  Rig one(Chip::kVega20);
  CHECK(one.gmc.read_xgmi(&x) == GmcStatus::kOk);
  CHECK(!one.gmc.hive_heavyweight_first());
  CHECK(one.gmc.flush_vmid(3, HubId::kGfx, FlushType::kLegacy) == HubStatus::kOk);
  CHECK_EQ(one.engines[0]->requests().size(), 1u);
}

void test_ring_flush_and_context_base() {
  Rig rig;
  RingFlush f;
  CHECK(rig.gmc.hub(HubId::kMm0).ring_flush(4, 7, 0x0000001234567001ull, false, &f) == HubStatus::kOk);
  const hub::Layout& M = hub::kMmhub1_0;
  CHECK(f.semaphore);
  CHECK_EQ(f.sem_byte, rig.b(HubId::kMm0, M.inv_sem) + 4 * 4);
  CHECK_EQ(f.req_byte, rig.b(HubId::kMm0, M.inv_req) + 4 * 4);
  CHECK_EQ(f.ack_byte, rig.b(HubId::kMm0, M.inv_ack) + 4 * 4);
  CHECK_EQ(f.base_lo_byte, rig.b(HubId::kMm0, M.context0_base_lo) + 4 * 14);
  CHECK_EQ(f.base_hi_byte, rig.b(HubId::kMm0, M.context0_base_hi) + 4 * 14);
  CHECK_EQ(f.pde_lo, 0x34567001u);
  CHECK_EQ(f.pde_hi, 0x12u);
  CHECK_EQ(f.request, 0x007C0080u);
  CHECK_EQ(f.ack_mask, 0x80u);
  CHECK(rig.gmc.hub(HubId::kGfx).ring_flush(4, 7, 0, false, &f) == HubStatus::kOk);
  CHECK(!f.semaphore);
  CHECK(rig.gmc.hub(HubId::kGfx).ring_flush(18, 7, 0, false, &f) == HubStatus::kBadConfig);
  CHECK(rig.gmc.hub(HubId::kGfx).set_context_base(9, 0x0000ABCD12345001ull) == HubStatus::kOk);
  CHECK_EQ(rig.peek(HubId::kGfx, hub::kGfxhub.context0_base_lo, 18), 0x12345001u);
  CHECK_EQ(rig.peek(HubId::kGfx, hub::kGfxhub.context0_base_hi, 18), 0xABCDu);
  CHECK(rig.gmc.hub(HubId::kGfx).set_context_base(16, 0) == HubStatus::kBadConfig);
}

void test_fault_status() {
  Rig rig;
  const hub::Layout& G = hub::kGfxhub;
  // CID 0x1B, RW, VMID 5, PERMISSION_FAULTS 0x3, WALKER_ERROR 2, MORE_FAULTS, FED.
  const uint32_t raw = (1u << 0) | (2u << 1) | (3u << 4) | (0x1Bu << 9) | (1u << 18) | (5u << 20) | (1u << 30);
  rig.gpu.bar.poke(rig.b(HubId::kGfx, G.fault_status), raw);
  rig.gpu.bar.poke(rig.b(HubId::kGfx, G.fault_cntl), 0x1FFC);
  HubFault f;
  CHECK(rig.gmc.hub(HubId::kGfx).read_and_clear_fault(&f) == HubStatus::kOk);
  CHECK_EQ(rig.gpu.bar.read_count(rig.b(HubId::kGfx, G.fault_status)), 2u);   // the dummy read first
  CHECK(f.more_faults && f.write && f.fed && !f.mapping_error);
  CHECK_EQ(f.walker_error, 2u);
  CHECK_EQ(f.permission_faults, 3u);
  CHECK_EQ(f.cid, 0x1Bu);
  CHECK_EQ(f.vmid, 5u);
  CHECK_EQ(rig.peek(HubId::kGfx, G.fault_cntl), 0x1FFDu);
  // MMHUB: one read, no FED field.
  rig.gpu.bar.poke(rig.b(HubId::kMm0, hub::kMmhub1_0.fault_status), raw);
  CHECK(rig.gmc.hub(HubId::kMm0).read_and_clear_fault(&f) == HubStatus::kOk);
  CHECK_EQ(rig.gpu.bar.read_count(rig.b(HubId::kMm0, hub::kMmhub1_0.fault_status)), 1u);
  CHECK(!f.fed);
  // Aldebaran GFXHUB: no dummy read.
  Rig alde(Chip::kAldebaran);
  CHECK(alde.gmc.hub(HubId::kGfx).read_and_clear_fault(&f) == HubStatus::kOk);
  CHECK_EQ(alde.gpu.bar.read_count(alde.b(HubId::kGfx, G.fault_status)), 1u);
  // A dead device is not decoded and not cleared.
  rig.gpu.bar.set_dead(true);
  CHECK(rig.gmc.hub(HubId::kGfx).read_and_clear_fault(&f) == HubStatus::kDeviceLost);
  rig.gpu.bar.set_dead(false);
}

void test_mmhub_clock_gating() {
  Rig rig;
  const hub::Layout& M = hub::kMmhub1_0;
  const uint64_t cg = rig.b(HubId::kMm0, M.atc_l2_misc_cg), d0 = rig.b(HubId::kMm0, M.dagb0_cntl_misc2),
                 d1 = rig.b(HubId::kMm0, M.dagb1_cntl_misc2);
  rig.gpu.bar.poke(d0, 0x7FF);
  rig.gpu.bar.poke(d1, 0x0FC);
  CHECK(rig.gmc.hub(HubId::kMm0).set_medium_grain_clock_gating(true) == HubStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(cg), 1u << 18);
  CHECK_EQ(rig.gpu.bar.peek(d0), 0x703u);
  CHECK_EQ(rig.gpu.bar.peek(d1), 0x000u);
  rig.gpu.bar.clear_log();
  CHECK(rig.gmc.hub(HubId::kMm0).set_medium_grain_clock_gating(true) == HubStatus::kOk);
  CHECK(rig.gpu.bar.writes().empty());   // written only when changed
  CHECK(rig.gmc.hub(HubId::kMm0).set_light_sleep(true) == HubStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(cg), (1u << 18) | (1u << 19));
  CHECK(rig.gmc.hub(HubId::kMm0).set_medium_grain_clock_gating(false) == HubStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(cg), 1u << 19);
  CHECK_EQ(rig.gpu.bar.peek(d0), 0x7FFu);
  CHECK_EQ(rig.gpu.bar.peek(d1), 0x0FCu);
  CHECK(rig.gmc.hub(HubId::kGfx).set_medium_grain_clock_gating(true) == HubStatus::kAbsent);
  // Raven: medium grain needs DAGB0_CNTL_MISC2_RV (gap G-DAGBRV); light sleep works.
  Rig raven(Chip::kRaven);
  CHECK(raven.gmc.hub(HubId::kMm0).set_medium_grain_clock_gating(true) == HubStatus::kAbsent);
  CHECK(raven.gpu.bar.writes().empty());
  CHECK(raven.gmc.hub(HubId::kMm0).set_light_sleep(true) == HubStatus::kOk);
  CHECK_EQ(raven.gpu.bar.peek(cg), 1u << 19);
  // Arcturus (MMHUB 9.4.1) and Aldebaran: not in 9.10.
  Rig arct(Chip::kArcturus);
  CHECK(arct.gmc.hub(HubId::kMm0).set_medium_grain_clock_gating(true) == HubStatus::kAbsent);
  Rig alde(Chip::kAldebaran);
  CHECK(alde.gmc.hub(HubId::kMm0).set_light_sleep(true) == HubStatus::kAbsent);
}

// --- GMC -----------------------------------------------------------------------------------------------------------------------------

void test_read_fb_and_xgmi() {
  Rig rig;
  rig.gpu.bar.poke(4ull * (kMm + 0x082C), 0x8000);     // MC_VM_FB_LOCATION_BASE (MMHUB copy)
  rig.gpu.bar.poke(4ull * (kMm + 0x082D), 0x81FF);
  rig.gpu.bar.poke(4ull * (kGc + 0x096B), 0x12);       // MC_VM_FB_OFFSET (GFXHUB)
  rig.gpu.bar.poke(4ull * (kNbio2 + 0xC3), 8192);
  FbInfo fb;
  CHECK(rig.gmc.read_fb(rig.nbio, &fb) == GmcStatus::kOk);
  CHECK_EQ(fb.fb_location_base, 0x8000ull << 24);
  CHECK_EQ(fb.fb_location_top, 0x81FFull << 24);
  CHECK_EQ(fb.vram_base_offset, 0x12ull << 24);
  CHECK_EQ(fb.vram_bytes, 8ull << 30);
  CHECK(!fb.xgmi.enabled);
  XgmiInfo x;
  CHECK(rig.gmc.read_xgmi(&x) == GmcStatus::kAbsent);
  rig.gpu.bar.set_dead(true);
  CHECK(rig.gmc.read_fb(rig.nbio, &fb) == GmcStatus::kDeviceLost);
  rig.gpu.bar.set_dead(false);

  // Arcturus: the XGMI registers are one index higher; the FB location is the MMHUB 9.4.1 copy.
  Rig arct(Chip::kArcturus);
  arct.gpu.bar.poke(4ull * (kMm + 0x0B00), 0x100);
  arct.gpu.bar.poke(4ull * (kGc + 0x978), (7u << 4) | 5u);
  arct.gpu.bar.poke(4ull * (kGc + 0x979), 0x800);
  arct.gpu.bar.poke(4ull * (kNbio2 + 0xC3), 32768);
  CHECK(arct.gmc.read_fb(arct.nbio, &fb) == GmcStatus::kOk);
  CHECK(fb.xgmi.enabled);
  CHECK_EQ(fb.xgmi.node_id, 5u);
  CHECK_EQ(fb.xgmi.node_count, 8u);
  CHECK_EQ(fb.xgmi.segment_bytes, 0x800ull << 24);
  CHECK_EQ(fb.fb_location_base, 0x100ull << 24);
  // Node IDs above the chip's limit, above PF_MAX_REGION, or a hive without a segment size.
  Rig v20(Chip::kVega20);
  v20.gpu.bar.poke(4ull * (kGc + 0x977), (3u << 4) | 4u);
  v20.gpu.bar.poke(4ull * (kGc + 0x978), 0x200);
  CHECK(v20.gmc.read_xgmi(&x) == GmcStatus::kBadValue);
  v20.gpu.bar.poke(4ull * (kGc + 0x977), (7u << 4) | 1u);   // 8 nodes: above Vega 20's 4
  CHECK(v20.gmc.read_xgmi(&x) == GmcStatus::kBadValue);
  v20.gpu.bar.poke(4ull * (kGc + 0x977), (1u << 4) | 2u);   // node 2 of 2
  CHECK(v20.gmc.read_xgmi(&x) == GmcStatus::kBadValue);
  v20.gpu.bar.poke(4ull * (kGc + 0x977), (1u << 4) | 1u);
  v20.gpu.bar.poke(4ull * (kGc + 0x978), 0);
  CHECK(v20.gmc.read_xgmi(&x) == GmcStatus::kBadValue);
  Rig alde(Chip::kAldebaran);
  CHECK(alde.gmc.read_fb(alde.nbio, &fb) == GmcStatus::kAbsent);   // MMHUB 1.7
}

void test_place_windows() {
  Rig rig;
  FbInfo fb;
  fb.fb_location_base = 0x8000ull << 24;
  fb.vram_bytes = 8ull << 30;
  hardware::amd_core::McLayout layout;
  CHECK(rig.gmc.place_windows(fb, 0, false, false, &layout) == GmcStatus::kOk);
  CHECK_EQ(layout.vram_start, 0x8000ull << 24);
  CHECK_EQ(layout.vram_end, (0x8000ull << 24) + (8ull << 30) - 1);
  CHECK_EQ(layout.gart_bytes, 512ull << 20);
  CHECK_EQ(layout.gart_start % (4ull << 30), 0u);
  CHECK(layout.gart_end < layout.vram_start || layout.gart_start > layout.vram_end);
  CHECK(!layout.agp_enabled());
  // The SMU buffer is added; Raven has 1 GiB.
  CHECK(rig.gmc.place_windows(fb, 16ull << 20, false, false, &layout) == GmcStatus::kOk);
  CHECK_EQ(layout.gart_bytes, (512ull + 16) << 20);
  Rig raven(Chip::kRaven);
  CHECK(raven.gmc.place_windows(fb, 0, false, false, &layout) == GmcStatus::kOk);
  CHECK_EQ(layout.gart_bytes, 1ull << 30);
  // XGMI node 2 of 4: VRAM moves by two segments.
  fb.xgmi.enabled = true;
  fb.xgmi.node_id = 2;
  fb.xgmi.node_count = 4;
  fb.xgmi.segment_bytes = 32ull << 30;
  Rig v20(Chip::kVega20);
  CHECK(v20.gmc.place_windows(fb, 0, false, false, &layout) == GmcStatus::kOk);
  CHECK_EQ(layout.vram_start, (0x8000ull << 24) + (64ull << 30));
  FbInfo empty;
  CHECK(rig.gmc.place_windows(empty, 0, false, false, &layout) == GmcStatus::kBadValue);
  CHECK(rig.gmc.place_windows(fb, ~uint64_t{0}, false, false, &layout) == GmcStatus::kBadValue);
}

void test_gart() {
  std::vector<uint64_t> storage(512 * 1024 / 4096 * 0 + (512ull << 20) / 4096, 0xDEADBEEFull);
  AmdGfx9Gart gart;
  CHECK(AmdGfx9Gart::table_bytes(512ull << 20) == 1024 * 1024);
  CHECK(gart.attach(ArrayView<uint64_t>(storage.data(), 100), 0x8000000000ull, 0, 512ull << 20) == GmcStatus::kBadValue);
  CHECK(gart.attach(ArrayView<uint64_t>(storage.data(), storage.size()), 0x8000000800ull, 0, 512ull << 20) == GmcStatus::kBadValue);
  CHECK(gart.attach(ArrayView<uint64_t>(storage.data(), storage.size()), 0x8000000000ull, 0x10000, 512ull << 20 | 0x100) ==
        GmcStatus::kBadValue);
  CHECK(gart.attach(ArrayView<uint64_t>(storage.data(), storage.size()), 0x8000000000ull, 0x100000000ull, 512ull << 20) == GmcStatus::kOk);
  CHECK_EQ(gart.pages(), (512ull << 20) / 4096);
  CHECK_EQ(storage[0], 0u);   // cleared
  CHECK_EQ(storage.back(), 0u);
  CHECK_EQ(gart.pde(), 0x8000000001ull);
  CHECK_EQ(gart.page_mc(3), 0x100003000ull);
  const uint64_t pages[] = {0x0000123456789000ull, 0x0000000000002000ull};
  CHECK(gart.bind(10, ArrayView<const uint64_t>(pages, 2), true, true) == GmcStatus::kOk);
  const uint64_t sys_flags = (3ull << 57) | pte::kExecutable | pte::kValid | pte::kReadable | pte::kWriteable | pte::kSystem | pte::kSnooped;
  CHECK_EQ(gart.entry(10), pages[0] | sys_flags);
  CHECK_EQ(gart.entry(11), pages[1] | sys_flags);
  CHECK(gart.bind(12, ArrayView<const uint64_t>(pages, 1), false, false) == GmcStatus::kOk);
  CHECK_EQ(gart.entry(12), pages[0] | (3ull << 57) | pte::kExecutable | pte::kValid | pte::kReadable);
  // Out of range, misaligned or too wide: nothing written.
  CHECK(gart.bind(gart.pages() - 1, ArrayView<const uint64_t>(pages, 2), true, true) == GmcStatus::kBadValue);
  CHECK_EQ(gart.entry(gart.pages() - 1), 0u);
  const uint64_t bad[] = {0x2000, 0x3008};
  CHECK(gart.bind(20, ArrayView<const uint64_t>(bad, 2), true, true) == GmcStatus::kBadValue);
  CHECK_EQ(gart.entry(20), 0u);
  const uint64_t wide[] = {1ull << 48};
  CHECK(gart.bind(20, ArrayView<const uint64_t>(wide, 1), true, true) == GmcStatus::kBadValue);
  CHECK(gart.bind(~uint64_t{0}, ArrayView<const uint64_t>(pages, 1), true, true) == GmcStatus::kBadValue);
  CHECK(gart.unbind(10, 2) == GmcStatus::kOk);
  CHECK_EQ(gart.entry(10), 0u);
  CHECK_EQ(gart.entry(12), pages[0] | (3ull << 57) | pte::kExecutable | pte::kValid | pte::kReadable);
  CHECK(gart.unbind(gart.pages(), 1) == GmcStatus::kBadValue);
  CHECK(gart.unbind(1, ~uint64_t{0}) == GmcStatus::kBadValue);
}

void test_mtype_and_pte_flags() {
  MappingRequest r;
  // GC 9.0 to 9.3: UC for uncached or coherent, otherwise NC; system memory SNOOPED.
  r.location = MemoryLocation::kLocalVram;
  CHECK(choose_mtype(Chip::kVega10, r).mtype == Mtype::kNc);
  CHECK(!choose_mtype(Chip::kVega10, r).snooped);
  r.coherent = true;
  CHECK(choose_mtype(Chip::kVega10, r).mtype == Mtype::kUc);
  r.coherent = false;
  r.location = MemoryLocation::kSystem;
  CHECK(choose_mtype(Chip::kRaven, r).snooped);
  r.uncached = true;
  CHECK(choose_mtype(Chip::kRenoir, r).mtype == Mtype::kUc);
  r.uncached = false;
  // GC 9.4.1 / 9.4.2 local VRAM: UC / CC / RW.
  r.location = MemoryLocation::kLocalVram;
  CHECK(choose_mtype(Chip::kArcturus, r).mtype == Mtype::kRw);
  r.ext_coherent = true;
  CHECK(choose_mtype(Chip::kArcturus, r).mtype == Mtype::kCc);
  r.uncached = true;
  CHECK(choose_mtype(Chip::kAldebaran, r).mtype == Mtype::kUc);
  r.uncached = r.ext_coherent = false;
  CHECK(!choose_mtype(Chip::kAldebaran, r).snooped);
  r.cpu_attached_xgmi = true;
  CHECK(choose_mtype(Chip::kAldebaran, r).snooped);
  CHECK(!choose_mtype(Chip::kArcturus, r).snooped);   // only 9.4.2
  r.cpu_attached_xgmi = false;
  // Peer VRAM: UC if uncached or coherent, else NC; SNOOPED in the same hive.
  r.location = MemoryLocation::kPeerVramHive;
  CHECK(choose_mtype(Chip::kArcturus, r).mtype == Mtype::kNc);
  CHECK(choose_mtype(Chip::kArcturus, r).snooped);
  r.coherent = true;
  CHECK(choose_mtype(Chip::kArcturus, r).mtype == Mtype::kUc);
  r.location = MemoryLocation::kPeerVramPcie;
  CHECK(!choose_mtype(Chip::kArcturus, r).snooped);
  r.coherent = false;
  r.location = MemoryLocation::kSystem;
  CHECK(choose_mtype(Chip::kAldebaran, r).mtype == Mtype::kNc);
  CHECK(choose_mtype(Chip::kAldebaran, r).snooped);

  CHECK_EQ(gfx9_mtype_bits(Mtype::kNc), 0u);
  CHECK_EQ(gfx9_mtype_bits(Mtype::kWc), 1ull << 57);
  CHECK_EQ(gfx9_mtype_bits(Mtype::kRw), 1ull << 57);
  CHECK_EQ(gfx9_mtype_bits(Mtype::kCc), 2ull << 57);
  CHECK_EQ(gfx9_mtype_bits(Mtype::kUc), 3ull << 57);

  MappingRequest w;
  w.location = MemoryLocation::kLocalVram;
  w.writeable = w.executable = true;
  CHECK_EQ(user_pte_flags(Chip::kArcturus, w), (1ull << 57) | pte::kValid | pte::kReadable | pte::kWriteable | pte::kExecutable);
  w.location = MemoryLocation::kSystem;
  CHECK_EQ(user_pte_flags(Chip::kVega10, w), pte::kValid | pte::kReadable | pte::kWriteable | pte::kExecutable | pte::kSystem | pte::kSnooped);
  w.prt = true;
  const uint64_t prt = user_pte_flags(Chip::kVega10, w);
  CHECK((prt & pte::kPrt) != 0 && (prt & pte::kValid) == 0);
  // Bits 52 and 53 are never set.
  for (int loc = 0; loc < 4; ++loc) {
    for (int bits = 0; bits < 64; ++bits) {
      MappingRequest m;
      m.location = static_cast<MemoryLocation>(loc);
      m.uncached = bits & 1, m.coherent = bits & 2, m.ext_coherent = bits & 4, m.writeable = bits & 8, m.prt = bits & 16;
      m.cpu_attached_xgmi = bits & 32;
      for (Chip chip : {Chip::kVega10, Chip::kArcturus, Chip::kAldebaran}) CHECK((user_pte_flags(chip, m) & (3ull << 52)) == 0);
    }
  }
  CHECK_EQ(gart_pte_flags(false, true), (3ull << 57) | pte::kExecutable | pte::kValid | pte::kReadable | pte::kWriteable);
}

void test_fault_iv() {
  VmFaultIv f;
  const uint32_t src[] = {0x12345, 0x80 | 0x20 | 0x3, 0x7FF, 0};
  CHECK(decode_vm_fault_iv(Chip::kVega10, kClientUtcl2, ArrayView<const uint32_t>(src, 4), &f));
  CHECK(f.hub == HubId::kGfx);
  CHECK_EQ(f.address, (0x12345ull << 12) | (3ull << 44));
  CHECK(f.retry && f.write && !f.read && !f.execute);
  CHECK_EQ(f.cam_entry, 0x3FFu);
  CHECK(decode_vm_fault_iv(Chip::kVega10, kClientVmc, ArrayView<const uint32_t>(src, 3), &f));
  CHECK(f.hub == HubId::kMm0);
  CHECK(!decode_vm_fault_iv(Chip::kVega10, kClientVmc1, ArrayView<const uint32_t>(src, 3), &f));
  CHECK(decode_vm_fault_iv(Chip::kArcturus, kClientVmc1, ArrayView<const uint32_t>(src, 3), &f));
  CHECK(f.hub == HubId::kMm1);
  CHECK(!decode_vm_fault_iv(Chip::kVega10, 0x14, ArrayView<const uint32_t>(src, 3), &f));
  CHECK(!decode_vm_fault_iv(Chip::kVega10, kClientVmc, ArrayView<const uint32_t>(src, 2), &f));
  const uint32_t rx[] = {0, 0x40 | 0x10, 0};
  CHECK(decode_vm_fault_iv(Chip::kVega10, kClientVmc, ArrayView<const uint32_t>(rx, 3), &f));
  CHECK(f.read && f.execute && !f.retry && !f.write);
}

void test_hdp() {
  Rig rig;
  const uint64_t misc = 4ull * (kHdp + hdp_reg::kMiscCntl), base = 4ull * (kHdp + hdp_reg::kNonsurfaceBase),
                 base_hi = 4ull * (kHdp + hdp_reg::kNonsurfaceBaseHi), mmhub = 4ull * (kHdp + hdp_reg::kMmhubCntl),
                 power = 4ull * (kHdp + hdp_reg::kMemPower), inv = 4ull * (kHdp + hdp_reg::kReadCacheInvalidate),
                 edc = 4ull * (kHdp + hdp_reg::kEdcCnt), flush = 4ull * (kNbio2 + nbio_reg::kHdpMemCoherencyFlushCntl);
  rig.gpu.bar.poke(misc, 0x00C0);
  CHECK(rig.gmc.hdp_init(rig.nbio, 0x0000123456789A00ull) == GmcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(misc), 0x00C1u);
  CHECK_EQ(rig.gpu.bar.peek(base), 0x23456789Au & 0xFFFFFFFFu);
  CHECK_EQ(rig.gpu.bar.peek(base_hi), 0x12u);
  CHECK(rig.gpu.bar.writes_to(mmhub).empty());
  CHECK(rig.gpu.bar.writes_to(flush) == std::vector<uint64_t>{0});   // the HDP flush (no remap set up)
  // Arcturus (HDP 4.2.1): HDP_MMHUB_GCC.
  Rig arct(Chip::kArcturus);
  CHECK(arct.gmc.hdp_init(arct.nbio, 0) == GmcStatus::kOk);
  CHECK_EQ(arct.gpu.bar.peek(mmhub), 0x2u);
  // Aldebaran (HDP 4.4.0): the read-buffer watermark 2.
  Rig alde(Chip::kAldebaran);
  CHECK(alde.gmc.hdp_init(alde.nbio, 0) == GmcStatus::kOk);
  CHECK_EQ(alde.gpu.bar.peek(misc), 0x8001u);
  // A VF writes neither MISC_CNTL nor the non-surface base, but flushes.
  Rig vf(Chip::kVega10, true);
  CHECK(vf.gmc.hdp_init(vf.nbio, 0x1000000) == GmcStatus::kOk);
  CHECK(vf.gpu.bar.writes_to(misc).empty());
  CHECK(vf.gpu.bar.writes_to(base).empty());
  CHECK(vf.gpu.bar.writes_to(flush).size() == 1);

  // Invalidate: write 1 and read back; nothing on HDP 4.4.0.
  rig.gpu.bar.clear_log();
  CHECK(rig.gmc.hdp_invalidate() == GmcStatus::kOk);
  CHECK(rig.gpu.bar.writes_to(inv) == std::vector<uint64_t>{1});
  CHECK_EQ(rig.gpu.bar.read_count(inv), 1u);
  alde.gpu.bar.clear_log();
  CHECK(alde.gmc.hdp_invalidate() == GmcStatus::kOk);
  CHECK(alde.gpu.bar.writes().empty());

  // Light sleep: LS_ENABLE on HDP 4.0.0; the four CTRL bits on Vega 20.
  CHECK(rig.gmc.set_hdp_light_sleep(true) == GmcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(power), 1u);
  rig.gpu.bar.clear_log();
  CHECK(rig.gmc.set_hdp_light_sleep(true) == GmcStatus::kOk);
  CHECK(rig.gpu.bar.writes().empty());
  CHECK(rig.gmc.set_hdp_light_sleep(false) == GmcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(power), 0u);
  Rig v20(Chip::kVega20);
  v20.gpu.bar.poke(power, 0x100);
  CHECK(v20.gmc.set_hdp_light_sleep(true) == GmcStatus::kOk);
  CHECK_EQ(v20.gpu.bar.peek(power), 0x30103u);
  CHECK(v20.gmc.set_hdp_light_sleep(false) == GmcStatus::kOk);
  CHECK_EQ(v20.gpu.bar.peek(power), 0x100u);

  // RAS: not on Vega 10; read (and read-clear) on Vega 20; cleared by writing 0 on Aldebaran.
  uint32_t ue = 0;
  CHECK(rig.gmc.query_hdp_ras(&ue) == GmcStatus::kAbsent);
  v20.gpu.bar.poke(edc, 5);
  v20.gpu.bar.clear_log();
  CHECK(v20.gmc.query_hdp_ras(&ue) == GmcStatus::kOk);
  CHECK_EQ(ue, 5u);
  CHECK(v20.gpu.bar.writes().empty());
  alde.gpu.bar.poke(edc, 2);
  CHECK(alde.gmc.query_hdp_ras(&ue) == GmcStatus::kOk);
  CHECK_EQ(ue, 7u);
  CHECK(alde.gpu.bar.writes_to(edc) == std::vector<uint64_t>{0});
}

class FakePlatform final : public IGmcPlatform {
 public:
  bool release_legacy_vga() override {
    calls += "vga ";
    return vga_ok;
  }
  bool request_mmhub_power_gating() override {
    calls += "pg ";
    return pg_ok;
  }
  bool umc_init() override {
    calls += "umc ";
    return umc_ok;
  }
  std::string calls;
  bool vga_ok = true, pg_ok = true, umc_ok = true;
};

GmcInitParams init_params(Rig& rig) {
  FbInfo fb;
  fb.fb_location_base = 0x8000ull << 24;
  fb.vram_bytes = 8ull << 30;
  GmcInitParams p;
  CHECK(rig.gmc.place_windows(fb, 0, false, false, &p.layout) == GmcStatus::kOk);
  p.gart_pde = 0x8000100000ull | 1;
  p.scratch_page = 0x1000;
  p.dummy_page = 0x2000;
  return p;
}

// The position of the first write to `byte` in the BAR's write log, or -1.
long first_write(Rig& rig, uint64_t byte) {
  const auto writes = rig.gpu.bar.writes();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == byte) return static_cast<long>(i);
  }
  return -1;
}

void test_hw_init_order() {
  Rig rig;
  FakePlatform platform;
  const GmcInitParams p = init_params(rig);
  HubStatus hs;
  CHECK(rig.gmc.hw_init(rig.gc, rig.nbio, platform, p, &hs) == GmcStatus::kOk);
  CHECK(hs == HubStatus::kOk);
  CHECK(platform.calls == "vga ");   // Vega 10: display, no MMHUB power gating, no RAS
  const long golden = first_write(rig, 4ull * (kMm + golden::kMmhub100[0].index));
  const long athub = first_write(rig, 4ull * (kAthub + golden::kAthub100[0].index));
  const long hdp = first_write(rig, 4ull * (kHdp + hdp_reg::kNonsurfaceBase));
  const long fault = first_write(rig, rig.b(HubId::kGfx, hub::kGfxhub.fault_cntl));
  const long fault_mm = first_write(rig, rig.b(HubId::kMm0, hub::kMmhub1_0.fault_cntl));
  const long flush_gfx = first_write(rig, rig.b(HubId::kGfx, hub::kGfxhub.inv_req) + 4 * 17);
  const long flush_mm = first_write(rig, rig.b(HubId::kMm0, hub::kMmhub1_0.inv_req) + 4 * 17);
  const long gart_gfx = first_write(rig, rig.b(HubId::kGfx, hub::kGfxhub.context0_base_lo));
  const long gart_mm = first_write(rig, rig.b(HubId::kMm0, hub::kMmhub1_0.context0_base_lo));
  CHECK(golden >= 0 && golden < athub);
  CHECK(athub < hdp && hdp < fault && fault < fault_mm && fault_mm < flush_gfx && flush_gfx < flush_mm);
  CHECK(flush_mm < gart_gfx && gart_gfx < gart_mm);
  CHECK(rig.engines[0]->requests() == std::vector<uint32_t>{0x007C0001u});   // VMID 0
  CHECK_EQ(rig.peek(HubId::kGfx, hub::kGfxhub.fault_cntl) & 0x1FFCu, 0x1FFCu);
  CHECK_EQ(rig.peek(HubId::kMm0, hub::kMmhub1_0.context0_cntl), 1u);
  CHECK_EQ(rig.peek(HubId::kGfx, hub::kGfxhub.system_aperture_low), p.layout.vram_start >> 18);

  // Raven: MMHUB power gating; Vega 20: the UMC init, before the GART.
  Rig raven(Chip::kRaven);
  FakePlatform rp;
  CHECK(raven.gmc.hw_init(raven.gc, raven.nbio, rp, init_params(raven)) == GmcStatus::kOk);
  CHECK(rp.calls == "vga pg ");
  Rig v20(Chip::kVega20);
  FakePlatform vp;
  CHECK(v20.gmc.hw_init(v20.gc, v20.nbio, vp, init_params(v20)) == GmcStatus::kOk);
  CHECK(vp.calls == "vga umc ");
  // A failing UMC init stops before the GART is enabled.
  Rig v20b(Chip::kVega20);
  FakePlatform bad;
  bad.umc_ok = false;
  CHECK(v20b.gmc.hw_init(v20b.gc, v20b.nbio, bad, init_params(v20b)) == GmcStatus::kPlatformFailed);
  CHECK(first_write(v20b, v20b.b(HubId::kGfx, hub::kGfxhub.context0_base_lo)) < 0);
  // A failing VGA release stops before the HDP.
  Rig v10(Chip::kVega10);
  FakePlatform novga;
  novga.vga_ok = false;
  CHECK(v10.gmc.hw_init(v10.gc, v10.nbio, novga, init_params(v10)) == GmcStatus::kPlatformFailed);
  CHECK(first_write(v10, 4ull * (kHdp + hdp_reg::kNonsurfaceBase)) < 0);
  // A hub that does not acknowledge: kHubFailed with the hub's status.
  Rig deaf(Chip::kVega10);
  FakePlatform dp;
  deaf.engines[1]->set_deaf(true);
  CHECK(deaf.gmc.hw_init(deaf.gc, deaf.nbio, dp, init_params(deaf), &hs) == GmcStatus::kHubFailed);
  CHECK(hs == HubStatus::kAckTimeout);
  // Arcturus: no display, three hubs (no UMC call needed beyond RAS: Arcturus has RAS).
  Rig arct(Chip::kArcturus);
  FakePlatform ap;
  CHECK(arct.gmc.hw_init(arct.gc, arct.nbio, ap, init_params(arct)) == GmcStatus::kOk);
  CHECK(ap.calls == "umc ");
  CHECK_EQ(arct.gpu.bar.peek(4ull * (kMm + 0x3000 + 0x0A00)), 1u);   // MMHUB1 context 0 enabled
  // Aldebaran: MMHUB 1.7 is not programmable here; nothing is written.
  Rig alde(Chip::kAldebaran);
  FakePlatform alp;
  alde.gpu.bar.clear_log();
  CHECK(alde.gmc.hw_init(alde.gc, alde.nbio, alp, init_params(alde), &hs) == GmcStatus::kAbsent);
  CHECK(hs == HubStatus::kAbsent);
  CHECK(alde.gpu.bar.writes().empty());
  CHECK(alp.calls.empty());

  // GART disable.
  CHECK(rig.gmc.gart_disable() == GmcStatus::kOk);
  CHECK_EQ(rig.peek(HubId::kGfx, hub::kGfxhub.context0_cntl), 0u);
  CHECK_EQ(rig.peek(HubId::kMm0, hub::kMmhub1_0.l2_cntl3), 0u);
  CHECK(alde.gmc.gart_disable() == GmcStatus::kAbsent);
  CHECK(rig.gmc.set_fault_interrupts(true) == GmcStatus::kOk);
  CHECK_EQ(rig.peek(HubId::kMm0, hub::kMmhub1_0.context0_cntl, 3) & 0x2AAA00u, 0x2AAA00u);
}

void test_pasid_flush() {
  Rig rig;
  const uint64_t map = 4ull * (kAthub + 0x0C);
  rig.gpu.bar.poke(map + 4 * 3, 0x80000042u);
  rig.gpu.bar.poke(map + 4 * 9, 0x80000042u);
  rig.gpu.bar.poke(map + 4 * 5, 0x00000042u);   // not VALID
  rig.gpu.bar.poke(map + 4 * 6, 0x80000043u);
  rig.gpu.bar.poke(map, 0x80000042u);           // VMID 0 is never a process VMID
  uint32_t flushed = 0;
  CHECK(rig.gmc.flush_pasid(0x42, FlushType::kLegacy, false, &flushed) == HubStatus::kOk);
  CHECK_EQ(flushed, (1u << 3) | (1u << 9));
  CHECK(rig.engines[0]->requests() == (std::vector<uint32_t>{0x007C0008u, 0x007C0200u}));
  CHECK(rig.engines[1]->requests().empty());
  CHECK(rig.gmc.flush_pasid(0x42, FlushType::kHeavyweight, true, &flushed) == HubStatus::kOk);
  CHECK(rig.engines[1]->requests() == (std::vector<uint32_t>{0x007E0008u, 0x007E0200u}));
  CHECK(rig.gmc.flush_pasid(0, FlushType::kLegacy, false) == HubStatus::kBadConfig);
  CHECK(rig.gmc.flush_pasid(0x10000, FlushType::kLegacy, false) == HubStatus::kBadConfig);
  CHECK(rig.gmc.flush_pasid(0x77, FlushType::kLegacy, false, &flushed) == HubStatus::kOk);
  CHECK_EQ(flushed, 0u);
  rig.gpu.bar.set_dead(true);
  CHECK(rig.gmc.flush_pasid(0x42, FlushType::kLegacy, false) == HubStatus::kDeviceLost);
  rig.gpu.bar.set_dead(false);
}

void test_threads() {
  // Several threads flush both hubs at once: every flush succeeds, the MMHUB semaphore is taken and released once per flush, and no
  // request is written while another is waiting for its acknowledge.
  Rig rig;
  constexpr int kThreads = 4, kFlushes = 50;
  std::vector<std::thread> threads;
  int failures[kThreads] = {};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&rig, &failures, t]() {
      for (int i = 0; i < kFlushes; ++i) {
        const uint32_t vmid = static_cast<uint32_t>((t * kFlushes + i) % 16);
        if (rig.gmc.flush_vmid(vmid, HubId::kGfx, FlushType::kLegacy) != HubStatus::kOk) ++failures[t];
        if (rig.gmc.flush_vmid(vmid, HubId::kMm0, FlushType::kLightweight) != HubStatus::kOk) ++failures[t];
        HubFault f;
        if (rig.gmc.hub(HubId::kGfx).read_and_clear_fault(&f) != HubStatus::kOk) ++failures[t];
      }
    });
  }
  for (auto& th : threads) th.join();
  for (int t = 0; t < kThreads; ++t) CHECK_EQ(failures[t], 0);
  CHECK_EQ(rig.engines[0]->requests().size(), uint64_t{kThreads * kFlushes});
  CHECK_EQ(rig.engines[1]->acquired(), uint32_t{kThreads * kFlushes});
  CHECK_EQ(rig.engines[1]->released(), uint32_t{kThreads * kFlushes});
  CHECK_EQ(rig.engines[0]->overlaps(), 0u);
  CHECK_EQ(rig.engines[1]->overlaps(), 0u);
  CHECK_EQ(rig.engines[1]->unheld_requests(), 0u);
}

}  // namespace

int main() {
  test_layouts_agree_with_amdgpu_core();
  test_hub_rules();
  test_context_geometry();
  test_init_bare_metal();
  test_init_virtual_function();
  test_init_pdb0_and_quirks();
  test_init_bad_config();
  test_disable_faults_and_interrupts();
  test_cpu_flush();
  test_vega20_hive_flush();
  test_ring_flush_and_context_base();
  test_fault_status();
  test_mmhub_clock_gating();
  test_read_fb_and_xgmi();
  test_place_windows();
  test_gart();
  test_mtype_and_pte_flags();
  test_fault_iv();
  test_hdp();
  test_hw_init_order();
  test_pasid_flush();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9GmcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9GmcTest: all passed\n");
  return 0;
}
