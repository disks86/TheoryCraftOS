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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Hub.hpp"

namespace hardware::amd_gfx9 {

namespace {

namespace mh = reg::mi300::mmhub;
namespace gch = reg::mi300::gc;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPdb0FbBase = 0x00FFFFFFu;
constexpr uint32_t kPdb0AgpBot = 0x00FFFFFFu;
constexpr uint32_t kPdb0ApertureLow = 0x3FFFFFFFu;
constexpr uint32_t kSystemAccessMode = 3;
constexpr uint32_t kMtypeUc = 3;
constexpr uint32_t kPdb0Depth = 1;
constexpr uint32_t kPdb0BlockSize = 12;
constexpr uint32_t kIdentityLowLo = 0xFFFFFFFFu;
constexpr uint32_t kIdentityLowHi = 0xFu;
constexpr uint32_t kInvRangeLo = 0xFFFFFFFFu;
constexpr uint32_t kInvRangeHi = 0x1Fu;
constexpr uint32_t kMaxXgmiNodes = 8;
constexpr uint32_t kMaxXgmiNodeId = 7;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A set of fields to place in one register: the mask of every field named and the value they take.
struct Placed {
  uint32_t mask = 0, value = 0;
  void set(reg::Field f, uint32_t v) {
    mask |= f.mask();
    value = (value & ~f.mask()) | f.place(v);
  }
};

constexpr reg::Reg offset(reg::Reg r, uint32_t by) { return reg::Reg{r.segment, r.offset + by}; }

}  // namespace

bool AmdGfx9Mi300Hubs::hub_present(uint32_t hub) const {
  HubRef h;
  return resolve(hub, &h);
}

bool AmdGfx9Mi300Hubs::resolve(uint32_t hub, HubRef* out) const {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return false;
  const Mi300Topology& t = mmio_.topology();
  if (hub < kMi300MmHubBase) {
    const Optional<uint8_t> x = t.physical_xcc(hub - kMi300GfxHubBase);
    if (!x.has_value()) [[unlikely]] return false;
    *out = {&reg::mi300::hub::kGfxhub1_2, Mi300Block::kGc, *x};
    return true;
  }
  const uint32_t aid = hub - kMi300MmHubBase;
  if (aid >= kMi300MaxAid || !((t.aid_mask() >> aid) & 1u)) [[unlikely]] return false;
  *out = {&reg::mi300::hub::kMmhub1_8, Mi300Block::kMmhub, aid};
  return true;
}

void AmdGfx9Mi300Hubs::context0_base(const HubRef& h, const Mi300HubConfig& c) {
  const hub::Layout& L = *h.layout;
  // 4 step 1 / 5 step 1: with PDB0, from the start of VRAM (or vram_start under VF page migration) to the end of the GART.
  const uint64_t start = c.pdb0 ? (c.vf_xgmi_migration ? c.vram_start : c.fb_start) : c.gart_start;
  mmio_.write(h.block, h.instance, L.context0_base_lo, lo32(c.gart_pde));
  mmio_.write(h.block, h.instance, L.context0_base_hi, hi32(c.gart_pde));
  mmio_.write(h.block, h.instance, L.context0_start_lo, lo32(start >> 12));
  mmio_.write(h.block, h.instance, L.context0_start_hi, lo32(start >> 44));
  mmio_.write(h.block, h.instance, L.context0_end_lo, lo32(c.gart_end >> 12));
  mmio_.write(h.block, h.instance, L.context0_end_hi, lo32(c.gart_end >> 44));
}

void AmdGfx9Mi300Hubs::l2_setup(const HubRef& h, const ContextGeometry& g, bool tap_physical) {
  const hub::Layout& L = *h.layout;
  Placed l2;
  l2.set(L.l2_enable_l2_cache, 1);
  l2.set(L.l2_enable_fragment_processing, 1);
  l2.set(L.l2_pde0_cache_tag_generation_mode, 0);
  l2.set(L.l2_pde_fault_classification, 0);
  l2.set(L.l2_context1_identity_access_mode, 1);
  l2.set(L.l2_identity_mode_fragment_size, 0);
  (void)mmio_.update(h.block, h.instance, L.l2_cntl, l2.mask, l2.value);
  Placed l2b;
  l2b.set(L.l2_invalidate_all_l1_tlbs, 1);
  l2b.set(L.l2_invalidate_l2_cache, 1);
  (void)mmio_.update(h.block, h.instance, L.l2_cntl2, l2b.mask, l2b.value);
  uint32_t cntl3 = kL2Cntl3Reset;
  cntl3 = (cntl3 & ~L.l2_bank_select.mask()) | L.l2_bank_select.place(g.bank_select);
  cntl3 = (cntl3 & ~L.l2_bigk_fragment_size.mask()) | L.l2_bigk_fragment_size.place(g.bigk_fragment_size);
  mmio_.write(h.block, h.instance, L.l2_cntl3, cntl3);
  const uint32_t physical = tap_physical ? 1 : 0;
  uint32_t cntl4 = kL2Cntl4Reset;
  cntl4 = (cntl4 & ~L.l2_tap_pde_physical.mask()) | L.l2_tap_pde_physical.place(physical);
  cntl4 = (cntl4 & ~L.l2_tap_pte_physical.mask()) | L.l2_tap_pte_physical.place(physical);
  mmio_.write(h.block, h.instance, L.l2_cntl4, cntl4);
}

void AmdGfx9Mi300Hubs::identity_off(const HubRef& h) {
  const hub::Layout& L = *h.layout;
  mmio_.write(h.block, h.instance, L.identity_low_lo, kIdentityLowLo);
  mmio_.write(h.block, h.instance, L.identity_low_hi, kIdentityLowHi);
  mmio_.write(h.block, h.instance, L.identity_high_lo, 0);
  mmio_.write(h.block, h.instance, L.identity_high_hi, 0);
  mmio_.write(h.block, h.instance, L.identity_offset_lo, 0);
  mmio_.write(h.block, h.instance, L.identity_offset_hi, 0);
}

void AmdGfx9Mi300Hubs::common_contexts(const HubRef& h, bool pdb0) {
  const hub::Layout& L = *h.layout;
  // 4 step 5 / 5 step 6: context 0.
  Placed c0;
  c0.set(L.ctx_enable_context, 1);
  c0.set(L.ctx_page_table_depth, pdb0 ? kPdb0Depth : 0);
  c0.set(L.ctx_page_table_block_size, pdb0 ? kPdb0BlockSize : 0);
  c0.set(L.ctx_retry_permission_or_invalid_page_fault, 0);
  (void)mmio_.update(h.block, h.instance, L.context0_cntl, c0.mask, c0.value);
}

void AmdGfx9Mi300Hubs::invalidation_ranges(const HubRef& h) {
  const hub::Layout& L = *h.layout;
  for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
    mmio_.write(h.block, h.instance, offset(L.inv_range_lo, 2 * e), kInvRangeLo);
    mmio_.write(h.block, h.instance, offset(L.inv_range_hi, 2 * e), kInvRangeHi);
  }
}

namespace {

// Contexts 1-15 of 4 step 7 / 5 step 8: every default 1, retry always 1 on these parts.
Placed user_context_value(const hub::Layout& L, const ContextGeometry& g) {
  Placed cn;
  cn.set(L.ctx_enable_context, 1);
  cn.set(L.ctx_page_table_depth, g.depth);
  cn.set(L.ctx_page_table_block_size, g.block_size);
  cn.set(L.ctx_retry_permission_or_invalid_page_fault, 1);
  cn.set(L.ctx_default_range, 1);
  cn.set(L.ctx_default_dummy_page, 1);
  cn.set(L.ctx_default_pde0, 1);
  cn.set(L.ctx_default_valid, 1);
  cn.set(L.ctx_default_read, 1);
  cn.set(L.ctx_default_write, 1);
  cn.set(L.ctx_default_execute, 1);
  return cn;
}

Placed l1_tlb_value(const hub::Layout& L) {
  Placed l1;
  l1.set(L.l1_enable_l1_tlb, 1);
  l1.set(L.l1_system_access_mode, kSystemAccessMode);
  l1.set(L.l1_enable_advanced_driver_model, 1);
  l1.set(L.l1_system_aperture_unmapped_access, 0);
  l1.set(L.l1_mtype, kMtypeUc);
  l1.set(L.l1_atc_en, 1);
  return l1;
}

bool config_valid(const Mi300HubConfig& c, ContextGeometry* g) {
  if (!context_geometry(c.geometry, g)) [[unlikely]] return false;
  if (c.fb_end < c.fb_start || c.gart_end < c.gart_start || (c.gart_start & 0xFFF) != 0) [[unlikely]] return false;
  return true;
}

}  // namespace

Mi300Status AmdGfx9Mi300Hubs::gfxhub_enable(uint32_t logical_xcc_mask, const Mi300HubConfig& c) {
  ContextGeometry g;
  if (!config_valid(c, &g)) [[unlikely]] return Mi300Status::kBadConfig;
  const Mi300Topology& t = mmio_.topology();
  if (logical_xcc_mask == 0 || (logical_xcc_mask >> t.xcc_count()) != 0) [[unlikely]] return Mi300Status::kBadConfig;
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kGfxhub1_2;
  const bool aperture_off = c.pdb0 && c.cpu_attached;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < t.xcc_count(); ++n) {
    if (!((logical_xcc_mask >> n) & 1u)) continue;
    HubRef h;
    if (!resolve(mi300_gfxhub(n), &h)) [[unlikely]] return Mi300Status::kBadConfig;
    // 1.
    context0_base(h, c);
    // 2. MC_VM_AGP_* always, through the RLC path on a VF; the rest of the aperture on bare metal only.
    const uint32_t agp[3] = {0, aperture_off ? kPdb0AgpBot : lo32(c.agp_start >> 24), aperture_off ? 0 : lo32(c.agp_end >> 24)};
    const reg::Reg agp_regs[3] = {L.agp_base, L.agp_bot, L.agp_top};
    for (uint32_t i = 0; i < 3; ++i) {
      if (c.virtual_function) {
        const Optional<uint32_t> w = mmio_.word(h.block, h.instance, agp_regs[i]);
        if (!w.has_value() || !platform_.rlc_write(h.instance, *w, agp[i])) [[unlikely]] return Mi300Status::kFirmware;
      } else {
        mmio_.write(h.block, h.instance, agp_regs[i], agp[i]);
      }
    }
    if (!c.virtual_function) {
      if (aperture_off) {
        mmio_.write(h.block, h.instance, L.fb_location_top, 0);
        mmio_.write(h.block, h.instance, L.fb_location_base, kPdb0FbBase);
        mmio_.write(h.block, h.instance, L.system_aperture_low, kPdb0ApertureLow);
        mmio_.write(h.block, h.instance, L.system_aperture_high, 0);
      } else {
        const uint64_t low = c.fb_start < c.agp_start ? c.fb_start : c.agp_start;
        const uint64_t high = c.fb_end > c.agp_end ? c.fb_end : c.agp_end;
        mmio_.write(h.block, h.instance, L.system_aperture_low, lo32(low >> 18));
        mmio_.write(h.block, h.instance, L.system_aperture_high, lo32(high >> 18));
      }
      mmio_.write(h.block, h.instance, L.default_addr_lsb, lo32(c.scratch_page >> 12));
      mmio_.write(h.block, h.instance, L.default_addr_msb, lo32(c.scratch_page >> 44));
      mmio_.write(h.block, h.instance, L.fault_default_lo, lo32(c.dummy_page >> 12));
      mmio_.write(h.block, h.instance, L.fault_default_hi, lo32(c.dummy_page >> 44));
      Placed cntl2;
      cntl2.set(L.fault2_active_page_migration_pte_read_retry, 1);
      cntl2.set(L.fault2_enable_retry_fault_interrupt, 1);
      (void)mmio_.update(h.block, h.instance, L.fault_cntl2, cntl2.mask, cntl2.value);
    }
    // 3.
    const Placed l1 = l1_tlb_value(L);
    (void)mmio_.update(h.block, h.instance, L.l1_tlb_cntl, l1.mask, l1.value);
    // 4. (bare metal)
    if (!c.virtual_function) l2_setup(h, g, c.cpu_attached || c.app_apu);
    // 5.
    common_contexts(h, c.pdb0);
    // 6. (bare metal)
    if (!c.virtual_function) identity_off(h);
    // 7.
    const Placed cn = user_context_value(L, g);
    const uint64_t last_pfn = g.max_pfn - 1;
    for (uint32_t v = 1; v < kVmidCount; ++v) {
      (void)mmio_.update(h.block, h.instance, offset(L.context0_cntl, v), cn.mask, cn.value);
      mmio_.write(h.block, h.instance, offset(L.context0_start_lo, 2 * v), 0);
      mmio_.write(h.block, h.instance, offset(L.context0_start_hi, 2 * v), 0);
      mmio_.write(h.block, h.instance, offset(L.context0_end_lo, 2 * v), lo32(last_pfn));
      mmio_.write(h.block, h.instance, offset(L.context0_end_hi, 2 * v), hi32(last_pfn));
    }
    // 8.
    invalidation_ranges(h);
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::gfxhub_disable(uint32_t logical_xcc_mask, bool virtual_function) {
  const Mi300Topology& t = mmio_.topology();
  if (logical_xcc_mask == 0 || (logical_xcc_mask >> t.xcc_count()) != 0) [[unlikely]] return Mi300Status::kBadConfig;
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kGfxhub1_2;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < t.xcc_count(); ++n) {
    if (!((logical_xcc_mask >> n) & 1u)) continue;
    HubRef h;
    if (!resolve(mi300_gfxhub(n), &h)) [[unlikely]] return Mi300Status::kBadConfig;
    for (uint32_t v = 0; v < kVmidCount; ++v) mmio_.write(h.block, h.instance, offset(L.context0_cntl, v), 0);
    (void)mmio_.update(h.block, h.instance, L.l1_tlb_cntl, L.l1_enable_l1_tlb.mask() | L.l1_enable_advanced_driver_model.mask(), 0);
    if (!virtual_function) {
      (void)mmio_.update(h.block, h.instance, L.l2_cntl, L.l2_enable_l2_cache.mask(), 0);
      mmio_.write(h.block, h.instance, L.l2_cntl3, 0);
    }
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::gfxhub_set_fault_default(uint32_t logical_xcc_mask, bool redirect) {
  const Mi300Topology& t = mmio_.topology();
  if (logical_xcc_mask == 0 || (logical_xcc_mask >> t.xcc_count()) != 0) [[unlikely]] return Mi300Status::kBadConfig;
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kGfxhub1_2;
  const uint32_t v = redirect ? 1 : 0;
  const reg::Field defaults[] = {L.fault_default_range, L.fault_default_pde0, L.fault_default_pde1, L.fault_default_pde2,
                                 L.fault_default_translate_further, L.fault_default_nack, L.fault_default_dummy_page,
                                 L.fault_default_valid, L.fault_default_read, L.fault_default_write, L.fault_default_execute};
  Placed p;
  for (const reg::Field f : defaults) p.set(f, v);
  p.set(L.fault_crash_on_no_retry, v ^ 1);
  p.set(L.fault_crash_on_retry, v ^ 1);
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < t.xcc_count(); ++n) {
    if (!((logical_xcc_mask >> n) & 1u)) continue;
    HubRef h;
    if (!resolve(mi300_gfxhub(n), &h)) [[unlikely]] return Mi300Status::kBadConfig;
    (void)mmio_.update(h.block, h.instance, L.fault_cntl, p.mask, p.value);
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::mmhub_enable(const Mi300HubConfig& c) {
  ContextGeometry g;
  if (!config_valid(c, &g)) [[unlikely]] return Mi300Status::kBadConfig;
  if (c.mmhub_l1_indirect && !c.virtual_function) [[unlikely]] return Mi300Status::kBadConfig;
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kMmhub1_8;
  const Mi300Topology& t = mmio_.topology();
  const Placed l1 = l1_tlb_value(L);
  kernel::ScopedMutex guard(mutex_);
  // 3, indirect: AID 0's current value with the fields set, sent once to the PSP before the per-AID work.
  if (c.mmhub_l1_indirect) {
    const uint32_t current = mmio_.read(Mi300Block::kMmhub, 0, L.l1_tlb_cntl);
    if (current == kAllOnes) [[unlikely]] return Mi300Status::kDeviceLost;
    if (!platform_.psp_program_register(kMi300PspRegMmhubL1TlbCntl, (current & ~l1.mask) | l1.value)) [[unlikely]] {
      return Mi300Status::kFirmware;
    }
  }
  for (uint32_t aid = 0; aid < kMi300MaxAid; ++aid) {
    if (!((t.aid_mask() >> aid) & 1u)) continue;
    const HubRef h{&L, Mi300Block::kMmhub, aid};
    // 1.
    context0_base(h, c);
    // 2. (bare metal)
    if (!c.virtual_function) {
      if (c.pdb0) {
        mmio_.write(h.block, h.instance, L.agp_base, 0);
        mmio_.write(h.block, h.instance, L.agp_bot, kPdb0AgpBot);
        mmio_.write(h.block, h.instance, L.agp_top, 0);
        mmio_.write(h.block, h.instance, L.fb_location_top, 0);
        mmio_.write(h.block, h.instance, L.fb_location_base, kPdb0FbBase);
        mmio_.write(h.block, h.instance, L.system_aperture_low, kPdb0ApertureLow);
        mmio_.write(h.block, h.instance, L.system_aperture_high, 0);
      } else {
        mmio_.write(h.block, h.instance, L.agp_base, 0);
        mmio_.write(h.block, h.instance, L.agp_bot, lo32(c.agp_start >> 24));
        mmio_.write(h.block, h.instance, L.agp_top, lo32(c.agp_end >> 24));
        const uint64_t low = c.fb_start < c.agp_start ? c.fb_start : c.agp_start;
        const uint64_t high = c.fb_end > c.agp_end ? c.fb_end : c.agp_end;
        mmio_.write(h.block, h.instance, L.system_aperture_low, lo32(low >> 18));
        mmio_.write(h.block, h.instance, L.system_aperture_high, lo32(high >> 18));
      }
      mmio_.write(h.block, h.instance, L.default_addr_lsb, lo32(c.scratch_page >> 12));
      mmio_.write(h.block, h.instance, L.default_addr_msb, lo32(c.scratch_page >> 44));
      mmio_.write(h.block, h.instance, L.fault_default_lo, lo32(c.dummy_page >> 12));
      mmio_.write(h.block, h.instance, L.fault_default_hi, lo32(c.dummy_page >> 44));
      (void)mmio_.update(h.block, h.instance, L.fault_cntl2, L.fault2_active_page_migration_pte_read_retry.mask(),
                         L.fault2_active_page_migration_pte_read_retry.mask());
    }
    // 3. (directly unless the PSP wrote it above)
    if (!c.mmhub_l1_indirect) (void)mmio_.update(h.block, h.instance, L.l1_tlb_cntl, l1.mask, l1.value);
    // 4. and 5. (bare metal)
    if (!c.virtual_function) {
      l2_setup(h, g, c.cpu_attached || c.app_apu);
      for (uint32_t d = 0; d < kMi300DagbCount; ++d) {
        (void)mmio_.update(h.block, h.instance, offset(mh::kDagb0WrcliGpuSnoopOverride, d * kMi300DagbStride), kMi300DagbSdmaClientBit,
                           kMi300DagbSdmaClientBit);
        (void)mmio_.update(h.block, h.instance, offset(mh::kDagb0WrcliGpuSnoopOverrideValue, d * kMi300DagbStride),
                           kMi300DagbSdmaClientBit, kMi300DagbSdmaClientBit);
      }
    }
    // 6.
    common_contexts(h, c.pdb0);
    // 7. (bare metal)
    if (!c.virtual_function) identity_off(h);
    // 8.
    const Placed cn = user_context_value(L, g);
    const uint64_t last_pfn = g.max_pfn - 1;
    for (uint32_t v = 1; v < kVmidCount; ++v) {
      (void)mmio_.update(h.block, h.instance, offset(L.context0_cntl, v), cn.mask, cn.value);
      mmio_.write(h.block, h.instance, offset(L.context0_start_lo, 2 * v), 0);
      mmio_.write(h.block, h.instance, offset(L.context0_start_hi, 2 * v), 0);
      mmio_.write(h.block, h.instance, offset(L.context0_end_lo, 2 * v), lo32(last_pfn));
      mmio_.write(h.block, h.instance, offset(L.context0_end_hi, 2 * v), hi32(last_pfn));
    }
    // 9.
    invalidation_ranges(h);
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::mmhub_disable(bool virtual_function, bool l1_indirect) {
  if (l1_indirect && !virtual_function) [[unlikely]] return Mi300Status::kBadConfig;
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kMmhub1_8;
  const Mi300Topology& t = mmio_.topology();
  const uint32_t l1_bits = L.l1_enable_l1_tlb.mask() | L.l1_enable_advanced_driver_model.mask();
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t aid = 0; aid < kMi300MaxAid; ++aid) {
    if (!((t.aid_mask() >> aid) & 1u)) continue;
    for (uint32_t v = 0; v < kVmidCount; ++v) mmio_.write(Mi300Block::kMmhub, aid, offset(L.context0_cntl, v), 0);
    if (!virtual_function) {
      (void)mmio_.update(Mi300Block::kMmhub, aid, L.l2_cntl, L.l2_enable_l2_cache.mask(), 0);
      mmio_.write(Mi300Block::kMmhub, aid, L.l2_cntl3, 0);
    }
  }
  if (l1_indirect) {
    const uint32_t current = mmio_.read(Mi300Block::kMmhub, 0, L.l1_tlb_cntl);
    if (current == kAllOnes) [[unlikely]] return Mi300Status::kDeviceLost;
    if (!platform_.psp_program_register(kMi300PspRegMmhubL1TlbCntl, current & ~l1_bits)) [[unlikely]] return Mi300Status::kFirmware;
    return Mi300Status::kOk;
  }
  for (uint32_t aid = 0; aid < kMi300MaxAid; ++aid) {
    if ((t.aid_mask() >> aid) & 1u) (void)mmio_.update(Mi300Block::kMmhub, aid, L.l1_tlb_cntl, l1_bits, 0);
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::mmhub_set_fault_default(bool redirect, bool virtual_function) {
  if (virtual_function) [[unlikely]] return Mi300Status::kNotSupported;
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kMmhub1_8;
  const uint32_t v = redirect ? 1 : 0;
  const reg::Field defaults[] = {L.fault_default_range, L.fault_default_pde0, L.fault_default_pde1, L.fault_default_pde2,
                                 L.fault_default_translate_further, L.fault_default_nack, L.fault_default_dummy_page,
                                 L.fault_default_valid, L.fault_default_read, L.fault_default_write, L.fault_default_execute};
  Placed p;
  for (const reg::Field f : defaults) p.set(f, v);
  // Unlike GFXHUB 1.2, redirecting leaves the CRASH bits as they are; stopping on faults sets both.
  if (!redirect) {
    p.set(L.fault_crash_on_no_retry, 1);
    p.set(L.fault_crash_on_retry, 1);
  }
  const Mi300Topology& t = mmio_.topology();
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t aid = 0; aid < kMi300MaxAid; ++aid) {
    if ((t.aid_mask() >> aid) & 1u) (void)mmio_.update(Mi300Block::kMmhub, aid, L.fault_cntl, p.mask, p.value);
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::flush_once(const HubRef& h, uint32_t vmid, FlushType type) {
  const hub::Layout& L = *h.layout;
  // No semaphore on multi-AID parts and no UTCL2 dummy read on GC 9.4.2 and later (9.5, Vega.md 9.6).
  mmio_.write(h.block, h.instance, offset(L.inv_req, kDriverEngine), invalidate_request(L, vmid, type));
  const uint32_t bit = 1u << vmid;
  const Mi300Status s = mmio_.wait(h.block, h.instance, offset(L.inv_ack, kDriverEngine), bit, bit);
  if (s != Mi300Status::kOk) [[unlikely]] return s;
  // An all-ones read satisfies the wait: check the device is still there.
  if (mmio_.read(h.block, h.instance, offset(L.inv_ack, kDriverEngine)) == kAllOnes) [[unlikely]] return Mi300Status::kDeviceLost;
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::flush(uint32_t hub, uint32_t vmid, FlushType type) {
  if (vmid >= kVmidCount || static_cast<uint32_t>(type) > 2) [[unlikely]] return Mi300Status::kBadConfig;
  HubRef h;
  if (!resolve(hub, &h)) [[unlikely]] return Mi300Status::kBadConfig;
  kernel::ScopedMutex guard(mutex_);
  const Mi300Status first = flush_once(h, vmid, FlushType::kHeavyweight);
  if (first != Mi300Status::kOk) [[unlikely]] return first;
  return flush_once(h, vmid, type);
}

Mi300Status AmdGfx9Mi300Hubs::flush_all_legacy() {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const Mi300Topology& t = mmio_.topology();
  for (uint32_t n = 0; n < t.xcc_count(); ++n) {
    const Mi300Status s = flush(mi300_gfxhub(n), 0, FlushType::kLegacy);
    if (s != Mi300Status::kOk) [[unlikely]] return s;
  }
  for (uint32_t aid = 0; aid < kMi300MaxAid; ++aid) {
    if (!((t.aid_mask() >> aid) & 1u)) continue;
    const Mi300Status s = flush(mi300_mmhub(aid), 0, FlushType::kLegacy);
    if (s != Mi300Status::kOk) [[unlikely]] return s;
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::read_and_clear_fault(uint32_t hub, HubFault* fault) {
  HubRef h;
  if (!resolve(hub, &h)) [[unlikely]] return Mi300Status::kBadConfig;
  const hub::Layout& L = *h.layout;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t raw = mmio_.read(h.block, h.instance, L.fault_status);
  if (raw == kAllOnes) [[unlikely]] return Mi300Status::kDeviceLost;
  *fault = decode_hub_fault(L, raw);
  (void)mmio_.update(h.block, h.instance, L.fault_cntl, L.fault_clear_status.mask(), L.fault_clear_status.mask());
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::read_xgmi(bool cpu_attached, Mi300XgmiInfo* out) {
  HubRef h;
  if (!resolve(mi300_gfxhub(0), &h)) [[unlikely]] return Mi300Status::kBadConfig;
  const uint32_t cntl = mmio_.read(h.block, h.instance, gch::kMcVmXgmiLfbCntl);
  const uint32_t size = mmio_.read(h.block, h.instance, gch::kMcVmXgmiLfbSize);
  const uint32_t fb_offset = mmio_.read(h.block, h.instance, gch::kMcVmFbOffset);
  if (cntl == kAllOnes || size == kAllOnes || fb_offset == kAllOnes) [[unlikely]] return Mi300Status::kDeviceLost;
  const uint32_t max_region = gch::kMcVmXgmiLfbCntl_PfMaxRegion.take(cntl);
  const uint32_t region = gch::kMcVmXgmiLfbCntl_PfLfbRegion.take(cntl);
  Mi300XgmiInfo x;
  x.enabled = max_region != 0 || cpu_attached;
  if (x.enabled) {
    x.nodes = max_region + 1;
    x.node_id = region;
    if (x.nodes > kMaxXgmiNodes || x.node_id > kMaxXgmiNodeId) [[unlikely]] return Mi300Status::kBadConfig;
    x.node_segment_size = uint64_t{gch::kMcVmXgmiLfbSize_PfLfbSize.take(size)} << 24;
  }
  x.vram_base_offset = (uint64_t{gch::kMcVmFbOffset_FbOffset.take(fb_offset)} << 24) + uint64_t{x.node_id} * x.node_segment_size;
  *out = x;
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Hubs::read_fb_location(uint64_t* base, uint64_t* top) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] return mmio_.status();
  const hub::Layout& L = reg::mi300::hub::kMmhub1_8;
  const uint32_t b = mmio_.read(Mi300Block::kMmhub, 0, L.fb_location_base);
  const uint32_t t = mmio_.read(Mi300Block::kMmhub, 0, L.fb_location_top);
  if (b == kAllOnes || t == kAllOnes) [[unlikely]] return Mi300Status::kDeviceLost;
  *base = uint64_t{L.fb_base.take(b)} << 24;
  *top = uint64_t{L.fb_top.take(t)} << 24;
  return Mi300Status::kOk;
}

}  // namespace hardware::amd_gfx9
