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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Hub.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

constexpr uint32_t kSystemAccessMode = 3;   // 9.5 step 3
constexpr uint32_t kMtypeUc = 3;            // 9.4: UC = 3
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kKiqAckPolls = 100'000;   // the usual timeout at 1 us steps (the 8.3 fallback of the KIQ flush)
// 9.5 step 2, PDB0: the apertures disabled.
constexpr uint32_t kPdb0FbBase = 0x00FFFFFFu;
constexpr uint32_t kPdb0AgpBot = 0x00FFFFFFu;
constexpr uint32_t kPdb0ApertureLow = 0x3FFFFFFFu;
// 9.5 step 5, PDB0: context 0 depth 1, block size 12.
constexpr uint32_t kPdb0Depth = 1;
constexpr uint32_t kPdb0BlockSize = 12;
// 9.5 step 8: every invalidation engine covers the whole space.
constexpr uint32_t kInvRangeLo = 0xFFFFFFFFu;
constexpr uint32_t kInvRangeHi = 0x1F;
// 9.5 step 6: the identity aperture off.
constexpr uint32_t kIdentityLowLo = 0xFFFFFFFFu;
constexpr uint32_t kIdentityLowHi = 0xF;

struct Placed {
  uint32_t mask = 0, value = 0;
  void set(reg::Field field, uint32_t field_value) {
    mask |= field.mask();
    value = (value & ~field.mask()) | field.place(field_value);
  }
};

constexpr bool raven_family(Chip chip) { return chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2; }

// The clock-gating disable bits of DAGBn_CNTL_MISC2 (9.10).
uint32_t dagb_cg_mask(const hub::Layout& L) {
  return L.dagb_disable_wrreq_cg.mask() | L.dagb_disable_wrret_cg.mask() | L.dagb_disable_rdreq_cg.mask() |
         L.dagb_disable_rdret_cg.mask() | L.dagb_disable_tlbwr_cg.mask() | L.dagb_disable_tlbrd_cg.mask();
}

}  // namespace

const hub::Layout* hub_layout(Chip chip, HubId id) {
  if (!hub_exists(chip, id)) return nullptr;
  if (id == HubId::kGfx) return &hub::kGfxhub;
  if (chip == Chip::kArcturus) return &hub::kMmhub9_4;
  if (chip == Chip::kAldebaran) return nullptr;   // MMHUB 1.7: no companion lists its registers (gap G-MMHUB17)
  return &hub::kMmhub1_0;
}

bool hub_exists(Chip chip, HubId id) { return id != HubId::kMm1 || chip == Chip::kArcturus; }

bool hub_uses_semaphore(Chip chip, HubId id, bool virtual_function) {
  return id != HubId::kGfx && !virtual_function && chip != Chip::kPicasso && chip != Chip::kAldebaran;
}

bool hub_needs_dummy_read(Chip chip, HubId id) { return id == HubId::kGfx && chip != Chip::kAldebaran; }

uint32_t invalidate_request(const hub::Layout& L, uint32_t vmid, FlushType type) {
  Placed p;
  p.set(L.req_per_vmid, 1u << (vmid & 15));
  p.set(L.req_flush_type, static_cast<uint32_t>(type));
  p.set(L.req_l2_ptes, 1);
  p.set(L.req_l2_pde0, 1);
  p.set(L.req_l2_pde1, 1);
  p.set(L.req_l2_pde2, 1);
  p.set(L.req_l1_ptes, 1);
  p.set(L.req_clear_fault_status, 0);
  return p.value;
}

bool context_geometry(const VmGeometry& g, ContextGeometry* out) {
  // Two to four levels (PAGE_TABLE_DEPTH is two bits), 9-bit blocks, and a VM of at least one page.
  if (g.levels < 2 || g.levels > 4 || g.block_bits < 9 || g.block_bits > 24 || (g.vm_bytes >> 12) == 0) [[unlikely]] return false;
  ContextGeometry c;
  c.depth = g.levels - 1 - (g.translate_further ? 1 : 0);
  c.block_size = g.translate_further ? 9 : g.block_bits - 9;
  c.bank_select = g.translate_further ? 12 : 9;
  c.bigk_fragment_size = g.translate_further ? 9 : 6;
  c.max_pfn = g.vm_bytes >> 12;
  *out = c;
  return true;
}

HubFault decode_hub_fault(const hub::Layout& L, uint32_t raw) {
  HubFault f;
  f.raw = raw;
  f.more_faults = L.status_more_faults.take(raw) != 0;
  f.walker_error = static_cast<uint8_t>(L.status_walker_error.take(raw));
  f.permission_faults = static_cast<uint8_t>(L.status_permission_faults.take(raw));
  f.mapping_error = L.status_mapping_error.take(raw) != 0;
  f.cid = static_cast<uint16_t>(L.status_cid.take(raw));
  f.write = L.status_rw.take(raw) != 0;
  f.vmid = static_cast<uint8_t>(L.status_vmid.take(raw));
  f.fed = L.status_fed.take(raw) != 0;
  return f;
}

AmdGfx9Hub::AmdGfx9Hub(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, HubId id)
    : mmio_(mmio), chip_(chip), id_(id), layout_(hub_layout(chip, id)) {
  const uint32_t* source = id == HubId::kGfx ? bases.gc : bases.mmhub;
  for (uint32_t i = 0; i < 3; ++i) bases_[i] = source[i];
  base_count_ = 3;
  instance_offset_ = (id == HubId::kMm1 && layout_) ? layout_->instance_stride : 0;
}

bool AmdGfx9Hub::word(reg::Reg r, uint32_t* out) const {
  if (!layout_ || !r.present() || r.segment >= base_count_) [[unlikely]] return false;
  const uint32_t base = bases_[r.segment];
  if (base == 0) [[unlikely]] return false;
  const uint64_t w = uint64_t{base} + r.offset + instance_offset_;
  if (w > 0xFFFFFFFFull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(w);
  return true;
}

HubStatus AmdGfx9Hub::init(const HubInitConfig& c) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  const hub::Layout& L = *layout_;
  ContextGeometry g;
  if (!context_geometry(c.geometry, &g) || c.fb_end < c.fb_start || c.gart_end < c.gart_start || (c.gart_start & 0xFFF) != 0) [[unlikely]] {
    return HubStatus::kBadConfig;
  }
  // Every register the sequence writes, resolved before the first write.
  struct Words {
    uint32_t fb_base, fb_top, agp_base, agp_bot, agp_top, ap_low, ap_high, def_lsb, def_msb, fdef_lo, fdef_hi, fault_cntl2, l1, l2, l2b,
        l2c, l2d, ctx0, ctx0_base_lo, ctx0_base_hi, ctx0_start_lo, ctx0_start_hi, ctx0_end_lo, ctx0_end_hi, id_low_lo, id_low_hi,
        id_high_lo, id_high_hi, id_off_lo, id_off_hi, inv_range_lo, inv_range_hi;
  } w{};
  const bool ok = word(L.fb_location_base, &w.fb_base) && word(L.fb_location_top, &w.fb_top) && word(L.agp_base, &w.agp_base) &&
                  word(L.agp_bot, &w.agp_bot) && word(L.agp_top, &w.agp_top) && word(L.system_aperture_low, &w.ap_low) &&
                  word(L.system_aperture_high, &w.ap_high) && word(L.default_addr_lsb, &w.def_lsb) &&
                  word(L.default_addr_msb, &w.def_msb) && word(L.fault_default_lo, &w.fdef_lo) &&
                  word(L.fault_default_hi, &w.fdef_hi) && word(L.fault_cntl2, &w.fault_cntl2) && word(L.l1_tlb_cntl, &w.l1) &&
                  word(L.l2_cntl, &w.l2) && word(L.l2_cntl2, &w.l2b) && word(L.l2_cntl3, &w.l2c) && word(L.l2_cntl4, &w.l2d) &&
                  word(L.context0_cntl, &w.ctx0) && word(L.context0_base_lo, &w.ctx0_base_lo) &&
                  word(L.context0_base_hi, &w.ctx0_base_hi) && word(L.context0_start_lo, &w.ctx0_start_lo) &&
                  word(L.context0_start_hi, &w.ctx0_start_hi) && word(L.context0_end_lo, &w.ctx0_end_lo) &&
                  word(L.context0_end_hi, &w.ctx0_end_hi) && word(L.identity_low_lo, &w.id_low_lo) &&
                  word(L.identity_low_hi, &w.id_low_hi) && word(L.identity_high_lo, &w.id_high_lo) &&
                  word(L.identity_high_hi, &w.id_high_hi) && word(L.identity_offset_lo, &w.id_off_lo) &&
                  word(L.identity_offset_hi, &w.id_off_hi) && word(L.inv_range_lo, &w.inv_range_lo) &&
                  word(L.inv_range_hi, &w.inv_range_hi);
  if (!ok) [[unlikely]] return HubStatus::kBadConfig;

  kernel::ScopedMutex guard(mutex_);
  // 1. Context 0: the GART (or, with PDB0, from the start of VRAM to the end of the GART).
  const uint64_t start = c.pdb0 ? c.fb_start : c.gart_start;
  mmio_.write(w.ctx0_base_lo, lo32(c.gart_pde));
  mmio_.write(w.ctx0_base_hi, hi32(c.gart_pde));
  mmio_.write(w.ctx0_start_lo, lo32(start >> 12));
  mmio_.write(w.ctx0_start_hi, lo32(start >> 44));
  mmio_.write(w.ctx0_end_lo, lo32(c.gart_end >> 12));
  mmio_.write(w.ctx0_end_hi, lo32(c.gart_end >> 44));

  // 2. The system aperture: skipped on a VF, except on Vega 10, whose VF programs it.
  if (!c.virtual_function || chip_ == Chip::kVega10) {
    if (c.pdb0) {
      mmio_.write(w.fb_top, 0);
      mmio_.write(w.fb_base, kPdb0FbBase);
      mmio_.write(w.agp_base, 0);
      mmio_.write(w.agp_top, 0);
      mmio_.write(w.agp_bot, kPdb0AgpBot);
      mmio_.write(w.ap_low, kPdb0ApertureLow);
      mmio_.write(w.ap_high, 0);
    } else {
      mmio_.write(w.agp_base, 0);
      mmio_.write(w.agp_bot, lo32(c.agp_start >> 24));
      mmio_.write(w.agp_top, lo32(c.agp_end >> 24));
      const uint64_t low = c.fb_start < c.agp_start ? c.fb_start : c.agp_start;
      // Raven2, Renoir and Green Sardine cannot reach the last 256 KiB of VRAM through the aperture: it ends one unit later.
      const uint64_t fb_high = (c.fb_end >> 18) + (system_aperture_last_256k_bug(chip_) ? 1 : 0);
      const uint64_t agp_high = c.agp_end >> 18;
      mmio_.write(w.ap_low, lo32(low >> 18));
      mmio_.write(w.ap_high, lo32(fb_high > agp_high ? fb_high : agp_high));
    }
    mmio_.write(w.def_lsb, lo32(c.scratch_page >> 12));
    mmio_.write(w.def_msb, lo32(c.scratch_page >> 44));
    mmio_.write(w.fdef_lo, lo32(c.dummy_page >> 12));
    mmio_.write(w.fdef_hi, lo32(c.dummy_page >> 44));
    Placed cntl2;
    cntl2.set(L.fault2_active_page_migration_pte_read_retry, 1);
    if (id_ == HubId::kGfx) cntl2.set(L.fault2_enable_retry_fault_interrupt, 1);
    rmw(w.fault_cntl2, cntl2.mask, cntl2.value);
  }

  // 3. The L1 TLB.
  Placed l1;
  l1.set(L.l1_enable_l1_tlb, 1);
  l1.set(L.l1_system_access_mode, kSystemAccessMode);
  l1.set(L.l1_enable_advanced_driver_model, 1);
  l1.set(L.l1_system_aperture_unmapped_access, 0);
  l1.set(L.l1_mtype, kMtypeUc);
  l1.set(L.l1_atc_en, 1);
  rmw(w.l1, l1.mask, l1.value);

  // 4. The L2 (not on a VF).
  if (!c.virtual_function) {
    Placed l2;
    l2.set(L.l2_enable_l2_cache, 1);
    l2.set(L.l2_enable_fragment_processing, 1);
    l2.set(L.l2_pde0_cache_tag_generation_mode, 0);
    l2.set(L.l2_pde_fault_classification, 0);
    l2.set(L.l2_context1_identity_access_mode, 1);
    l2.set(L.l2_identity_mode_fragment_size, 0);
    rmw(w.l2, l2.mask, l2.value);
    Placed l2b;
    l2b.set(L.l2_invalidate_all_l1_tlbs, 1);
    l2b.set(L.l2_invalidate_l2_cache, 1);
    rmw(w.l2b, l2b.mask, l2b.value);
    uint32_t cntl3 = kL2Cntl3Reset;
    cntl3 = (cntl3 & ~L.l2_bank_select.mask()) | L.l2_bank_select.place(g.bank_select);
    cntl3 = (cntl3 & ~L.l2_bigk_fragment_size.mask()) | L.l2_bigk_fragment_size.place(g.bigk_fragment_size);
    mmio_.write(w.l2c, cntl3);
    const uint32_t physical = c.xgmi_cpu_attached ? 1 : 0;
    uint32_t cntl4 = kL2Cntl4Reset;
    cntl4 = (cntl4 & ~L.l2_tap_pde_physical.mask()) | L.l2_tap_pde_physical.place(physical);
    cntl4 = (cntl4 & ~L.l2_tap_pte_physical.mask()) | L.l2_tap_pte_physical.place(physical);
    mmio_.write(w.l2d, cntl4);
  }

  // 5. Context 0.
  Placed c0;
  c0.set(L.ctx_enable_context, 1);
  c0.set(L.ctx_page_table_depth, c.pdb0 ? kPdb0Depth : 0);
  c0.set(L.ctx_page_table_block_size, c.pdb0 ? kPdb0BlockSize : 0);
  c0.set(L.ctx_retry_permission_or_invalid_page_fault, 0);
  rmw(w.ctx0, c0.mask, c0.value);

  // 6. The identity aperture off (not on a VF).
  if (!c.virtual_function) {
    mmio_.write(w.id_low_lo, kIdentityLowLo);
    mmio_.write(w.id_low_hi, kIdentityLowHi);
    mmio_.write(w.id_high_lo, 0);
    mmio_.write(w.id_high_hi, 0);
    mmio_.write(w.id_off_lo, 0);
    mmio_.write(w.id_off_hi, 0);
  }

  // 7. Contexts 1-15. Aldebaran always retries.
  Placed cn;
  cn.set(L.ctx_enable_context, 1);
  cn.set(L.ctx_page_table_depth, g.depth);
  cn.set(L.ctx_page_table_block_size, g.block_size);
  cn.set(L.ctx_retry_permission_or_invalid_page_fault, (c.retry_faults || chip_ == Chip::kAldebaran) ? 1 : 0);
  cn.set(L.ctx_default_range, 1);
  cn.set(L.ctx_default_dummy_page, 1);
  cn.set(L.ctx_default_pde0, 1);
  cn.set(L.ctx_default_valid, 1);
  cn.set(L.ctx_default_read, 1);
  cn.set(L.ctx_default_write, 1);
  cn.set(L.ctx_default_execute, 1);
  const uint64_t last_pfn = g.max_pfn - 1;
  for (uint32_t n = 1; n < kVmidCount; ++n) {
    rmw(w.ctx0 + n, cn.mask, cn.value);
    mmio_.write(w.ctx0_start_lo + 2 * n, 0);
    mmio_.write(w.ctx0_start_hi + 2 * n, 0);
    mmio_.write(w.ctx0_end_lo + 2 * n, lo32(last_pfn));
    mmio_.write(w.ctx0_end_hi + 2 * n, hi32(last_pfn));
  }

  // 8. Invalidation engines 0-17.
  for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
    mmio_.write(w.inv_range_lo + 2 * e, kInvRangeLo);
    mmio_.write(w.inv_range_hi + 2 * e, kInvRangeHi);
  }
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::disable() {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  const hub::Layout& L = *layout_;
  uint32_t ctx0 = 0, l1 = 0, l2 = 0, l2c = 0;
  if (!word(L.context0_cntl, &ctx0) || !word(L.l1_tlb_cntl, &l1) || !word(L.l2_cntl, &l2) || !word(L.l2_cntl3, &l2c)) [[unlikely]] {
    return HubStatus::kBadConfig;
  }
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < kVmidCount; ++n) mmio_.write(ctx0 + n, 0);
  rmw(l1, L.l1_enable_l1_tlb.mask() | L.l1_enable_advanced_driver_model.mask(), 0);
  rmw(l2, L.l2_enable_l2_cache.mask(), 0);
  mmio_.write(l2c, 0);
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::set_fault_default(bool redirect) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  const hub::Layout& L = *layout_;
  uint32_t cntl = 0;
  if (!word(L.fault_cntl, &cntl)) [[unlikely]] return HubStatus::kBadConfig;
  const uint32_t v = redirect ? 1 : 0;
  const reg::Field defaults[] = {L.fault_default_range, L.fault_default_pde0, L.fault_default_pde1, L.fault_default_pde2,
                            L.fault_default_translate_further, L.fault_default_nack, L.fault_default_dummy_page, L.fault_default_valid,
                            L.fault_default_read, L.fault_default_write, L.fault_default_execute};
  Placed p;
  for (const reg::Field f : defaults) p.set(f, v);
  p.set(L.fault_crash_on_no_retry, v ^ 1);
  p.set(L.fault_crash_on_retry, v ^ 1);
  kernel::ScopedMutex guard(mutex_);
  rmw(cntl, p.mask, p.value);
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::set_fault_interrupts(bool enable) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  const hub::Layout& L = *layout_;
  uint32_t ctx0 = 0;
  if (!word(L.context0_cntl, &ctx0)) [[unlikely]] return HubStatus::kBadConfig;
  const uint32_t mask = L.ctx_interrupt_range.mask() | L.ctx_interrupt_dummy_page.mask() | L.ctx_interrupt_pde0.mask() |
                        L.ctx_interrupt_valid.mask() | L.ctx_interrupt_read.mask() | L.ctx_interrupt_write.mask() |
                        L.ctx_interrupt_execute.mask();
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < kVmidCount; ++n) rmw(ctx0 + n, mask, enable ? mask : 0);
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::flush_once(uint32_t vmid, FlushType type, bool semaphore, uint32_t sem, uint32_t req, uint32_t ack) {
  uint32_t last = 0;
  if (semaphore) {
    if (!mmio_.wait(sem, 1, 1, amd_core::AmdCoreMmio::kWaitIterations, &last)) [[unlikely]] return HubStatus::kSemaphoreTimeout;
    if (last == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;   // all-ones looks like a granted semaphore
  }
  mmio_.write(req, invalidate_request(*layout_, vmid, type));
  if (hub_needs_dummy_read(chip_, id_)) (void)mmio_.read(req);
  HubStatus result = HubStatus::kOk;
  const uint32_t bit = 1u << vmid;
  if (!mmio_.wait(ack, bit, bit, amd_core::AmdCoreMmio::kWaitIterations, &last)) [[unlikely]] {
    result = HubStatus::kAckTimeout;
  } else if (last == kAllOnes) [[unlikely]] {
    result = HubStatus::kDeviceLost;
  }
  if (semaphore) mmio_.write(sem, 0);
  return result;
}

HubStatus AmdGfx9Hub::flush(uint32_t vmid, FlushType type, bool virtual_function, bool heavyweight_first) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  if (vmid >= kVmidCount || static_cast<uint32_t>(type) > 2) [[unlikely]] return HubStatus::kBadConfig;
  uint32_t sem = 0, req = 0, ack = 0;
  if (!word(layout_->inv_sem, &sem) || !word(layout_->inv_req, &req) || !word(layout_->inv_ack, &ack)) [[unlikely]] {
    return HubStatus::kBadConfig;
  }
  sem += kDriverEngine;
  req += kDriverEngine;
  ack += kDriverEngine;
  const bool semaphore = hub_uses_semaphore(chip_, id_, virtual_function);
  kernel::ScopedMutex guard(mutex_);
  if (heavyweight_first) {
    const HubStatus first = flush_once(vmid, FlushType::kHeavyweight, semaphore, sem, req, ack);
    if (first != HubStatus::kOk) [[unlikely]] return first;
  }
  return flush_once(vmid, type, semaphore, sem, req, ack);
}

HubStatus AmdGfx9Hub::kiq_flush_once(amd_core::AmdCoreKiq& kiq, uint32_t vmid, FlushType type, bool write_wait, uint32_t req,
                                     uint32_t ack, bool can_sleep) {
  const uint32_t request = invalidate_request(*layout_, vmid, type);
  const uint32_t bit = 1u << vmid;
  if (write_wait) {
    // WAIT_REG_MEM operation 1 writes the reference (the request word) to REQ and waits for (ACK & mask) == (reference & mask); the
    // request word has PER_VMID_INVALIDATE_REQ bit vmid set, so the wait is for ACK bit vmid.
    const amd_core::KiqStatus s = kiq.write_then_wait(req, ack, request, bit, can_sleep);
    return s == amd_core::KiqStatus::kOk ? HubStatus::kOk : HubStatus::kKiqFailed;
  }
  // 8.3 fallback: the write and the wait as separate requests, both through the KIQ so that the GFXHUB registers are reached while
  // GFXOFF is active.
  if (kiq.write_register(req, request, can_sleep) != amd_core::KiqStatus::kOk) [[unlikely]] return HubStatus::kKiqFailed;
  for (uint32_t i = 0; i < kKiqAckPolls; ++i) {
    uint32_t value = 0;
    if (kiq.read_register(ack, &value, can_sleep) != amd_core::KiqStatus::kOk) [[unlikely]] return HubStatus::kKiqFailed;
    if (value == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
    if ((value & bit) != 0) return HubStatus::kOk;
    mmio_.time().delay_us(1);
  }
  return HubStatus::kAckTimeout;
}

HubStatus AmdGfx9Hub::kiq_flush(amd_core::AmdCoreKiq& kiq, uint32_t vmid, FlushType type, bool write_wait, bool heavyweight_first,
                                bool can_sleep) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  if (vmid >= kVmidCount || static_cast<uint32_t>(type) > 2) [[unlikely]] return HubStatus::kBadConfig;
  uint32_t req = 0, ack = 0;
  if (!word(layout_->inv_req, &req) || !word(layout_->inv_ack, &ack)) [[unlikely]] return HubStatus::kBadConfig;
  req += kDriverEngine;
  ack += kDriverEngine;
  // The MMIO flush and this one share engine 17: one at a time.
  kernel::ScopedMutex guard(mutex_);
  if (heavyweight_first) {
    const HubStatus first = kiq_flush_once(kiq, vmid, FlushType::kHeavyweight, write_wait, req, ack, can_sleep);
    if (first != HubStatus::kOk) [[unlikely]] return first;
  }
  return kiq_flush_once(kiq, vmid, type, write_wait, req, ack, can_sleep);
}

HubStatus AmdGfx9Hub::set_context_base(uint32_t vmid, uint64_t pde) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  uint32_t lo = 0, hi = 0;
  if (vmid >= kVmidCount || !word(layout_->context0_base_lo, &lo) || !word(layout_->context0_base_hi, &hi)) [[unlikely]] {
    return HubStatus::kBadConfig;
  }
  mmio_.write(lo + 2 * vmid, lo32(pde));
  mmio_.write(hi + 2 * vmid, hi32(pde));
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::ring_flush(uint32_t engine, uint32_t vmid, uint64_t pde, bool virtual_function, RingFlush* out) const {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  uint32_t sem = 0, req = 0, ack = 0, lo = 0, hi = 0;
  if (engine >= kInvalidationEngines || vmid >= kVmidCount || !word(layout_->inv_sem, &sem) || !word(layout_->inv_req, &req) ||
      !word(layout_->inv_ack, &ack) || !word(layout_->context0_base_lo, &lo) || !word(layout_->context0_base_hi, &hi)) [[unlikely]] {
    return HubStatus::kBadConfig;
  }
  RingFlush f;
  f.semaphore = hub_uses_semaphore(chip_, id_, virtual_function);
  f.sem_byte = 4 * (sem + engine);
  f.base_lo_byte = 4 * (lo + 2 * vmid);
  f.base_hi_byte = 4 * (hi + 2 * vmid);
  f.pde_lo = lo32(pde);
  f.pde_hi = hi32(pde);
  f.req_byte = 4 * (req + engine);
  f.ack_byte = 4 * (ack + engine);
  f.request = invalidate_request(*layout_, vmid, FlushType::kLegacy);
  f.ack_mask = 1u << vmid;
  *out = f;
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::read_and_clear_fault(HubFault* fault) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  uint32_t status = 0, cntl = 0;
  if (!word(layout_->fault_status, &status) || !word(layout_->fault_cntl, &cntl)) [[unlikely]] return HubStatus::kBadConfig;
  kernel::ScopedMutex guard(mutex_);
  if (hub_needs_dummy_read(chip_, id_)) (void)mmio_.read(status);
  const uint32_t raw = mmio_.read(status);
  if (raw == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  *fault = decode_hub_fault(*layout_, raw);
  const reg::Field clear = layout_->fault_clear_status;
  rmw(cntl, clear.mask(), clear.place(1));
  return HubStatus::kOk;
}

bool AmdGfx9Hub::clock_gating_registers(uint32_t* cg, uint32_t* dagb0, uint32_t* dagb1) const {
  return word(layout_->atc_l2_misc_cg, cg) && word(layout_->dagb0_cntl_misc2, dagb0) && word(layout_->dagb1_cntl_misc2, dagb1);
}

HubStatus AmdGfx9Hub::set_medium_grain_clock_gating(bool enable) {
  if (!layout_ || id_ == HubId::kGfx || !layout_->atc_l2_misc_cg.present()) [[unlikely]] return HubStatus::kAbsent;
  if (!(clock_gating_flags(chip_) & kCgMcMgcg)) return HubStatus::kOk;
  if (raven_family(chip_)) [[unlikely]] return HubStatus::kAbsent;   // DAGB0_CNTL_MISC2_RV: in no companion (gap G-DAGBRV)
  uint32_t cg = 0, dagb0 = 0, dagb1 = 0;
  if (!clock_gating_registers(&cg, &dagb0, &dagb1)) [[unlikely]] return HubStatus::kBadConfig;
  const hub::Layout& L = *layout_;
  const uint32_t dagb_mask = dagb_cg_mask(L);
  kernel::ScopedMutex guard(mutex_);
  const uint32_t old_cg = mmio_.read(cg);
  const uint32_t new_cg = (old_cg & ~L.cg_enable.mask()) | L.cg_enable.place(enable ? 1 : 0);
  if (new_cg != old_cg) mmio_.write(cg, new_cg);
  const uint32_t dagbs[] = {dagb0, dagb1};
  for (const uint32_t dagb : dagbs) {
    const uint32_t old = mmio_.read(dagb);
    const uint32_t value = enable ? (old & ~dagb_mask) : (old | dagb_mask);
    if (value != old) mmio_.write(dagb, value);
  }
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::set_light_sleep(bool enable) {
  if (!layout_ || id_ == HubId::kGfx || !layout_->atc_l2_misc_cg.present()) [[unlikely]] return HubStatus::kAbsent;
  if (!(clock_gating_flags(chip_) & kCgMcLs)) return HubStatus::kOk;
  uint32_t cg = 0;
  if (!word(layout_->atc_l2_misc_cg, &cg)) [[unlikely]] return HubStatus::kBadConfig;
  const reg::Field ls = layout_->cg_mem_ls_enable;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t old = mmio_.read(cg);
  const uint32_t value = (old & ~ls.mask()) | ls.place(enable ? 1 : 0);
  if (value != old) mmio_.write(cg, value);
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::read_fb_location(uint32_t* base, uint32_t* top) {
  if (!layout_) [[unlikely]] return HubStatus::kAbsent;
  uint32_t b = 0, t = 0;
  if (!word(layout_->fb_location_base, &b) || !word(layout_->fb_location_top, &t)) [[unlikely]] return HubStatus::kBadConfig;
  const uint32_t base_value = mmio_.read(b);
  const uint32_t top_value = mmio_.read(t);
  if (base_value == kAllOnes || top_value == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  *base = layout_->fb_base.take(base_value);
  *top = layout_->fb_top.take(top_value);
  return HubStatus::kOk;
}

HubStatus AmdGfx9Hub::read_fb_offset(uint32_t* offset) {
  if (!layout_ || !layout_->fb_offset.present()) [[unlikely]] return HubStatus::kAbsent;
  uint32_t w = 0;
  if (!word(layout_->fb_offset, &w)) [[unlikely]] return HubStatus::kBadConfig;
  const uint32_t value = mmio_.read(w);
  if (value == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  *offset = layout_->fb_offset_field.take(value);
  return HubStatus::kOk;
}

}  // namespace hardware::amd_gfx9
