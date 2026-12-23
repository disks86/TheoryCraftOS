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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmHub.hpp"

namespace hardware::amd_core {
namespace {

constexpr uint32_t v(uint32_t major, uint32_t minor, uint32_t revision) { return ip_version(major, minor, revision); }
constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

// The MTYPE value UC in the 3-bit MTYPE field of MC_VM_MX_L1_TLB_CNTL (9.6 step 4; the enumeration of 9.4).
constexpr uint32_t kL1TlbMtypeUc = 3;
// SYSTEM_ACCESS_MODE 3 (9.6 step 4).
constexpr uint32_t kSystemAccessMode = 3;
// VM_L2_BANK_SELECT_RESERVED_CID2 bit 25: the MMHUB private invalidation (9.7 step 5).
constexpr uint32_t kPrivateInvalidation = 1u << 25;
// The usec timeout of the CPU flush (9.7): 100 ms of 1 us polls.
constexpr uint32_t kFlushIterations = AmdCoreMmio::kWaitIterations;

struct Placed {
  uint32_t mask = 0, value = 0;
  void set(reg::Field field, uint32_t field_value) {
    mask |= field.mask();
    value = (value & ~field.mask()) | field.place(field_value);
  }
};

}  // namespace

const reg::HubLayout* gfxhub_layout(IpVersion gc) {
  if (gc.major == 9) return &reg::kGfxhub1_0;
  if (gc.major == 10 && gc.minor == 1) return &reg::kGfxhub2_0;
  if (gc.major == 10 && gc.minor == 3) return &reg::kGfxhub2_1;
  if (gc.major == 11 && gc.minor == 0) return &reg::kGfxhub3_0;
  if (gc.major == 12 && gc.minor == 0) return &reg::kGfxhub12_0;
  return nullptr;
}

const reg::HubLayout* mmhub_layout(IpVersion mmhub) {
  if (mmhub.major == 1 && mmhub.minor == 0) return &reg::kMmhub1_0;
  if (mmhub.major == 2 && mmhub.minor == 0) return &reg::kMmhub2_0;
  if (mmhub.major == 3 && mmhub.minor == 0) return &reg::kMmhub3_0;
  if (mmhub.major == 4 && mmhub.minor == 1) return &reg::kMmhub4_1;
  return nullptr;
}

bool hub_uses_semaphore(HubKind kind, uint32_t instance, IpVersion gc, bool virtual_function, bool picasso) {
  if (kind == HubKind::kGfx || virtual_function) return false;
  if (gc.major == 9) {
    const uint32_t base = gc.base();
    const bool excluded = base == v(9, 4, 2) || base == v(9, 4, 3) || base == v(9, 4, 4) || base == v(9, 5, 0) || picasso;
    return !excluded;
  }
  return instance == 0;
}

bool hub_needs_extra_heavyweight(IpVersion gc, bool xgmi) {
  const uint32_t base = gc.base();
  return (base == v(9, 4, 0) && xgmi) || base == v(9, 4, 3) || base == v(9, 4, 4) || base == v(9, 5, 0);
}

uint32_t invalidate_request(const reg::HubLayout& layout, uint32_t vmid, FlushType type) {
  Placed p;
  p.set(layout.inv_req_per_vmid_invalidate_req, 1u << (vmid & 15));
  p.set(layout.inv_req_flush_type, static_cast<uint32_t>(type));
  p.set(layout.inv_req_invalidate_l2_ptes, 1);
  p.set(layout.inv_req_invalidate_l2_pde0, 1);
  p.set(layout.inv_req_invalidate_l2_pde1, 1);
  p.set(layout.inv_req_invalidate_l2_pde2, 1);
  p.set(layout.inv_req_invalidate_l1_ptes, 1);
  return p.value;
}

bool assign_invalidation_engines(const EnginePolicy& policy, ArrayView<const RingEngineRequest> rings, ArrayView<uint8_t> engines) {
  if (engines.size() < rings.size()) [[unlikely]] return false;
  uint32_t available[2] = {kRingEngineMask, kRingEngineMask};
  if (policy.mes) available[0] &= ~(1u << 5);
  if (policy.unified_mes) available[0] &= ~(1u << 6);
  if (policy.umsch) available[1] &= ~(1u << 3);
  uint8_t group_engine[2][256];
  for (auto& hub : group_engine) {
    for (uint8_t& e : hub) e = 0xFF;
  }
  for (uint64_t i = 0; i < rings.size(); ++i) {
    const uint32_t hub = rings[i].hub == HubKind::kGfx ? 0 : 1;
    const uint8_t group = rings[i].share_group;
    if (group != 0 && group_engine[hub][group] != 0xFF) {
      engines[i] = group_engine[hub][group];
      continue;
    }
    if (available[hub] == 0) [[unlikely]] return false;
    const uint8_t engine = static_cast<uint8_t>(__builtin_ctz(available[hub]));
    available[hub] &= available[hub] - 1;
    engines[i] = engine;
    if (group != 0) group_engine[hub][group] = engine;
  }
  return true;
}

HubFaultStatus decode_fault_status(const reg::HubLayout& layout, uint32_t raw) {
  HubFaultStatus s;
  s.raw = raw;
  s.more_faults = layout.fault_status_more_faults.take(raw) != 0;
  s.walker_error = static_cast<uint8_t>(layout.fault_status_walker_error.take(raw));
  s.permission_faults = static_cast<uint8_t>(layout.fault_status_permission_faults.take(raw));
  s.mapping_error = layout.fault_status_mapping_error.take(raw) != 0;
  s.cid = static_cast<uint16_t>(layout.fault_status_cid.take(raw));
  s.write = layout.fault_status_rw.take(raw) != 0;
  s.atomic = layout.fault_status_atomic.take(raw) != 0;
  s.vmid = static_cast<uint8_t>(layout.fault_status_vmid.take(raw));
  s.vf = layout.fault_status_vf.take(raw) != 0;
  s.vfid = static_cast<uint8_t>(layout.fault_status_vfid.take(raw));
  s.prt = layout.fault_status_prt.take(raw) != 0;
  return s;
}

const char* gfxhub3_client_name(uint16_t cid) {
  static constexpr const char* kNames[] = {"CB/DB", nullptr, "GE1", "GE2", "CPF", "CPC", "CPG", "RLC", "TCP", "SQC (inst)", "SQC (data)",
                                           "SQG", nullptr, "SDMA0", "SDMA1", "GCR", "SDMA2", "SDMA3"};
  return cid < sizeof(kNames) / sizeof(kNames[0]) ? kNames[cid] : nullptr;
}

// --- AmdCoreVmHub --------------------------------------------------------------------------------------------------------------------

bool AmdCoreVmHub::word(reg::Reg r, uint32_t* out) const {
  if (!r.present() || r.segment >= bases_.size()) [[unlikely]] return false;
  const uint32_t base = bases_[r.segment];
  if (r.offset > 0xFFFFFFFFu - base) [[unlikely]] return false;
  *out = base + r.offset;
  return true;
}

bool AmdCoreVmHub::write(reg::Reg r, uint32_t value, uint32_t index_stride, uint32_t index) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  mmio_.write(w + index_stride * index, value);
  return true;
}

bool AmdCoreVmHub::read(reg::Reg r, uint32_t* value, uint32_t index_stride, uint32_t index) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  *value = mmio_.read(w + index_stride * index);
  return true;
}

bool AmdCoreVmHub::update(reg::Reg r, uint32_t mask, uint32_t value) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  (void)mmio_.update(w, mask, value);
  return true;
}

HubError AmdCoreVmHub::init(const HubInitConfig& c) {
  const reg::HubLayout& L = layout_;
  const PageTableGeometry& g = c.geometry;
  if (g.levels == 0 || g.max_pfn == 0 || c.fb_end < c.fb_start || c.gart_end < c.gart_start || (c.gart_start & 0xFFF) != 0) [[unlikely]] {
    return HubError::kBadConfig;
  }
  // Every register the sequence writes unconditionally must resolve before the first write: a hub is never left half-programmed by a
  // missing segment.
  const reg::Reg required[] = {L.context0_base_lo, L.context0_base_hi, L.context0_start_lo, L.context0_start_hi, L.context0_end_lo,
                               L.context0_end_hi, L.agp_base, L.agp_bot, L.agp_top, L.system_aperture_low, L.system_aperture_high,
                               L.default_addr_lsb, L.default_addr_msb, L.fault_default_lo, L.fault_default_hi, L.fault_cntl2, L.l1_tlb_cntl,
                               L.l2_cntl, L.l2_cntl2, L.l2_cntl3, L.l2_cntl4, L.context0_cntl, L.inv_range_lo, L.inv_range_hi, L.fault_cntl};
  for (const reg::Reg r : required) {
    uint32_t w = 0;
    if (!word(r, &w)) [[unlikely]] return HubError::kBadConfig;
  }
  bool ok = true;
  // 1. A VF places its own frame buffer.
  if (c.virtual_function) {
    if (L.fb_location_base.present()) ok &= write(L.fb_location_base, lo32(c.fb_start >> 24));
    if (L.fb_location_top.present()) ok &= write(L.fb_location_top, lo32(c.fb_end >> 24));
  }
  // 2. Context 0: the GART.
  ok &= write(L.context0_base_lo, lo32(c.gart_pde));
  ok &= write(L.context0_base_hi, hi32(c.gart_pde));
  ok &= write(L.context0_start_lo, lo32(c.gart_start >> 12));
  ok &= write(L.context0_start_hi, lo32(c.gart_start >> 44));
  ok &= write(L.context0_end_lo, lo32(c.gart_end >> 12));
  ok &= write(L.context0_end_hi, lo32(c.gart_end >> 44));
  // 3. System aperture.
  ok &= write(L.agp_base, 0);
  ok &= write(L.agp_bot, lo32(c.agp_start >> 24));
  ok &= write(L.agp_top, lo32(c.agp_end >> 24));
  const uint64_t low = c.fb_start < c.agp_start ? c.fb_start : c.agp_start;
  const uint64_t high = c.fb_end > c.agp_end ? c.fb_end : c.agp_end;
  ok &= write(L.system_aperture_low, lo32(low >> 18));
  ok &= write(L.system_aperture_high, lo32(high >> 18));
  ok &= write(L.default_addr_lsb, lo32(c.scratch_page_bus >> 12));
  ok &= write(L.default_addr_msb, lo32(c.scratch_page_bus >> 44));
  ok &= write(L.fault_default_lo, lo32(c.dummy_page_bus >> 12));
  ok &= write(L.fault_default_hi, lo32(c.dummy_page_bus >> 44));
  Placed cntl2;
  cntl2.set(L.fault_cntl2_active_page_migration_pte_read_retry, 1);
  cntl2.set(L.fault_cntl2_enable_retry_fault_interrupt, 1);
  ok &= update(L.fault_cntl2, cntl2.mask, cntl2.value);
  // 4. L1 TLB.
  Placed l1;
  l1.set(L.l1_tlb_cntl_enable_l1_tlb, 1);
  l1.set(L.l1_tlb_cntl_system_access_mode, kSystemAccessMode);
  l1.set(L.l1_tlb_cntl_enable_advanced_driver_model, 1);
  l1.set(L.l1_tlb_cntl_system_aperture_unmapped_access, 0);
  l1.set(L.l1_tlb_cntl_eco_bits, 0);
  l1.set(L.l1_tlb_cntl_mtype, kL1TlbMtypeUc);
  ok &= update(L.l1_tlb_cntl, l1.mask, l1.value);
  // 5. L2 cache.
  Placed l2;
  l2.set(L.l2_cntl_enable_l2_cache, 1);
  l2.set(L.l2_cntl_enable_l2_fragment_processing, 0);
  l2.set(L.l2_cntl_enable_default_page_out_to_system_memory, 1);
  l2.set(L.l2_cntl_l2_pde0_cache_tag_generation_mode, 0);
  l2.set(L.l2_cntl_pde_fault_classification, 0);
  l2.set(L.l2_cntl_context1_identity_access_mode, 1);
  l2.set(L.l2_cntl_identity_mode_fragment_size, 0);
  ok &= update(L.l2_cntl, l2.mask, l2.value);
  Placed l2b;
  l2b.set(L.l2_cntl2_invalidate_all_l1_tlbs, 1);
  l2b.set(L.l2_cntl2_invalidate_l2_cache, 1);
  ok &= update(L.l2_cntl2, l2b.mask, l2b.value);
  Placed l3;
  l3.set(L.l2_cntl3_bank_select, g.bank_select);
  l3.set(L.l2_cntl3_l2_cache_bigk_fragment_size, g.bigk_fragment_size);
  ok &= update(L.l2_cntl3, l3.mask, l3.value);
  Placed l4;
  l4.set(L.l2_cntl4_vmc_tap_pde_request_physical, c.xgmi_cpu_attached ? 1 : 0);
  l4.set(L.l2_cntl4_vmc_tap_pte_request_physical, c.xgmi_cpu_attached ? 1 : 0);
  ok &= update(L.l2_cntl4, l4.mask, l4.value);
  if (L.l2_cntl5.present()) ok &= update(L.l2_cntl5, L.l2_cntl5_l2_cache_smallk_fragment_size.mask(), 0);
  // 6. Context 0 (the CONTEXT1_CNTL fields: the generator checked both registers have the same layout).
  Placed c0;
  c0.set(L.context1_cntl_enable_context, 1);
  c0.set(L.context1_cntl_page_table_depth, 0);
  c0.set(L.context1_cntl_retry_permission_or_invalid_page_fault, 0);
  ok &= update(L.context0_cntl, c0.mask, c0.value);
  // 7. Identity aperture off.
  if (L.identity_low_lo.present()) {
    ok &= write(L.identity_low_lo, 0xFFFFFFFFu);
    ok &= write(L.identity_low_hi, 0xF);
    ok &= write(L.identity_high_lo, 0);
    ok &= write(L.identity_high_hi, 0);
    ok &= write(L.identity_offset_lo, 0);
    ok &= write(L.identity_offset_hi, 0);
  }
  // 8. Contexts 1 to 15 (left to the host on an MMHUB of a VF).
  if (!(c.virtual_function && kind_ == HubKind::kMm)) {
    Placed cn;
    cn.set(L.context1_cntl_enable_context, 1);
    cn.set(L.context1_cntl_page_table_depth, g.page_table_depth);
    cn.set(L.context1_cntl_page_table_block_size, g.page_table_block_size);
    cn.set(L.context1_cntl_retry_permission_or_invalid_page_fault, c.retry_faults ? 1 : 0);
    cn.set(L.context1_cntl_range_protection_fault_enable_default, 1);
    cn.set(L.context1_cntl_dummy_page_protection_fault_enable_default, 1);
    cn.set(L.context1_cntl_pde0_protection_fault_enable_default, 1);
    cn.set(L.context1_cntl_valid_protection_fault_enable_default, 1);
    cn.set(L.context1_cntl_read_protection_fault_enable_default, 1);
    cn.set(L.context1_cntl_write_protection_fault_enable_default, 1);
    cn.set(L.context1_cntl_execute_protection_fault_enable_default, 1);
    const uint64_t last_pfn = g.max_pfn - 1;
    uint32_t cntl0 = 0;
    ok &= word(L.context0_cntl, &cntl0);
    for (uint32_t n = 1; n < kVmidCount && ok; ++n) {
      (void)mmio_.update(cntl0 + n, cn.mask, cn.value);
      ok &= write(L.context0_start_lo, 0, 2, n);
      ok &= write(L.context0_start_hi, 0, 2, n);
      ok &= write(L.context0_end_lo, lo32(last_pfn), 2, n);
      ok &= write(L.context0_end_hi, hi32(last_pfn), 2, n);
    }
  }
  // 9. Every invalidation engine covers the whole space.
  for (uint32_t e = 0; e < kInvalidationEngines && ok; ++e) {
    ok &= write(L.inv_range_lo, 0xFFFFFFFFu, 2, e);
    ok &= write(L.inv_range_hi, 0x1F, 2, e);
  }
  // 10. Fault behaviour.
  const uint32_t on = c.fault_enable_default ? 1 : 0;
  Placed fc;
  fc.set(L.fault_cntl_range_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_pde0_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_pde1_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_pde2_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_translate_further_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_nack_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_dummy_page_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_valid_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_read_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_write_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_execute_protection_fault_enable_default, on);
  fc.set(L.fault_cntl_crash_on_no_retry_fault, on ^ 1);
  fc.set(L.fault_cntl_crash_on_retry_fault, on ^ 1);
  ok &= update(L.fault_cntl, fc.mask, fc.value);
  if (kind_ == HubKind::kGfx && L.cp_debug.present()) {
    ok &= update(L.cp_debug, L.cp_debug_cpg_utcl1_error_halt_disable.mask(), L.cp_debug_cpg_utcl1_error_halt_disable.place(1));
  }
  return ok ? HubError::kNone : HubError::kBadConfig;
}

void AmdCoreVmHub::disable() {
  const reg::HubLayout& L = layout_;
  uint32_t cntl0 = 0;
  if (word(L.context0_cntl, &cntl0)) {
    for (uint32_t n = 0; n < kVmidCount; ++n) mmio_.write(cntl0 + n, 0);
  }
  (void)update(L.l1_tlb_cntl, L.l1_tlb_cntl_enable_l1_tlb.mask(), 0);
  (void)update(L.l2_cntl, L.l2_cntl_enable_l2_cache.mask(), 0);
  (void)write(L.l2_cntl3, 0);
}

HubError AmdCoreVmHub::flush_cpu(uint32_t engine, uint32_t vmid, FlushType type, bool semaphore, bool extra_heavyweight,
                                 bool private_invalidation) {
  const reg::HubLayout& L = layout_;
  uint32_t sem = 0, req = 0, ack = 0;
  if (engine >= kInvalidationEngines || vmid >= kVmidCount || !word(L.inv_sem, &sem) || !word(L.inv_req, &req) || !word(L.inv_ack, &ack))
      [[unlikely]] {
    return HubError::kBadConfig;
  }
  sem += engine;
  req += engine;
  ack += engine;
  // A device that fell off the bus reads all-ones, which would look like an acquired semaphore and a set ACK bit.
  uint32_t last = 0;
  if (semaphore) {
    if (!mmio_.wait(sem, 1, 1, kFlushIterations, &last)) [[unlikely]] return HubError::kSemaphoreTimeout;
    if (last == 0xFFFFFFFFu) [[unlikely]] return HubError::kDeviceLost;
  }
  HubError result = HubError::kNone;
  const auto wait_ack = [&]() {
    if (!mmio_.wait(ack, 1u << vmid, 1u << vmid, kFlushIterations, &last)) [[unlikely]] return HubError::kAckTimeout;
    if (last == 0xFFFFFFFFu) [[unlikely]] return HubError::kDeviceLost;
    return HubError::kNone;
  };
  mmio_.write(req, invalidate_request(L, vmid, type));
  result = wait_ack();
  if (result == HubError::kNone && extra_heavyweight) {
    mmio_.write(req, invalidate_request(L, vmid, FlushType::kHeavyweight));
    result = wait_ack();
  }
  if (semaphore) mmio_.write(sem, 0);
  if (result == HubError::kNone && private_invalidation && L.bank_select_reserved_cid2.present()) {
    (void)update(L.bank_select_reserved_cid2, kPrivateInvalidation, kPrivateInvalidation);
  }
  return result;
}

bool AmdCoreVmHub::set_context_base(uint32_t vmid, uint64_t pde) {
  if (vmid >= kVmidCount) [[unlikely]] return false;
  return write(layout_.context0_base_lo, lo32(pde), 2, vmid) && write(layout_.context0_base_hi, hi32(pde), 2, vmid);
}

bool AmdCoreVmHub::read_and_clear_fault(HubFaultStatus* status) {
  uint32_t raw = 0;
  if (kind_ == HubKind::kGfx && !read(layout_.fault_status, &raw)) [[unlikely]] return false;   // dummy read: the status settles
  if (!read(layout_.fault_status, &raw)) [[unlikely]] return false;
  *status = decode_fault_status(layout_, raw);
  const reg::Field clear = layout_.fault_cntl_clear_protection_fault_status_addr;
  return update(layout_.fault_cntl, clear.mask(), clear.place(1));
}

}  // namespace hardware::amd_core
