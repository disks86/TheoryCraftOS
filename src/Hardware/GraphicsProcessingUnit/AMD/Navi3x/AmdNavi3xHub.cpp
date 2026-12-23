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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace gc = reg::gc;
using reg::hub::HubReg;
using reg::hub::HubTable;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A value built field by field: `mask` collects the fields set, for a read-modify-write of only those.
struct Placed {
  uint32_t mask = 0, value = 0;
  constexpr Placed& set(driver::RegisterField field, uint32_t v) {
    mask |= field.mask();
    value = (value & ~field.mask()) | field.place(v);
    return *this;
  }
};

// 9.4 step 4: SYSTEM_ACCESS_MODE 3, MTYPE UC (3).
constexpr uint32_t kSystemAccessMode = 3, kMtypeUc = 3;
// 9.5 step 5: the MMHUB re-arm bit of MMVM_L2_BANK_SELECT_RESERVED_CID2.
constexpr uint32_t kRearmBit = 1u << 25;
// 9.4 step 5 with translate further: BANK_SELECT 12, BIGK fragment 9; otherwise 9 and 6.
constexpr uint32_t kBankSelect = 9, kBigk = 6, kBankSelectTf = 12, kBigkTf = 9;

// The seven context fault fields of 9.4 step 8 (DEFAULT) and of the fault-interrupt paragraph (INTERRUPT).
constexpr driver::RegisterField kContextFaultDefaults[] = {
    gc::GcvmContext1Cntl::kRangeProtectionFaultEnableDefault, gc::GcvmContext1Cntl::kDummyPageProtectionFaultEnableDefault,
    gc::GcvmContext1Cntl::kPde0ProtectionFaultEnableDefault,  gc::GcvmContext1Cntl::kValidProtectionFaultEnableDefault,
    gc::GcvmContext1Cntl::kReadProtectionFaultEnableDefault,  gc::GcvmContext1Cntl::kWriteProtectionFaultEnableDefault,
    gc::GcvmContext1Cntl::kExecuteProtectionFaultEnableDefault};
constexpr driver::RegisterField kContextFaultInterrupts[] = {
    gc::GcvmContext1Cntl::kRangeProtectionFaultEnableInterrupt, gc::GcvmContext1Cntl::kDummyPageProtectionFaultEnableInterrupt,
    gc::GcvmContext1Cntl::kPde0ProtectionFaultEnableInterrupt,  gc::GcvmContext1Cntl::kValidProtectionFaultEnableInterrupt,
    gc::GcvmContext1Cntl::kReadProtectionFaultEnableInterrupt,  gc::GcvmContext1Cntl::kWriteProtectionFaultEnableInterrupt,
    gc::GcvmContext1Cntl::kExecuteProtectionFaultEnableInterrupt};
constexpr uint32_t mask_of(const driver::RegisterField (&fields)[7]) {
  uint32_t m = 0;
  for (const driver::RegisterField f : fields) m |= f.mask();
  return m;
}
constexpr uint32_t kContextFaultInterruptMask = mask_of(kContextFaultInterrupts);

// 9.4 step 10: the eleven *_PROTECTION_FAULT_ENABLE_DEFAULT bits of VM_L2_PROTECTION_FAULT_CNTL.
using FaultCntl = gc::GcvmL2ProtectionFaultCntl;
constexpr driver::RegisterField kL2FaultDefaults[] = {
    FaultCntl::kRangeProtectionFaultEnableDefault, FaultCntl::kPde0ProtectionFaultEnableDefault,
    FaultCntl::kPde1ProtectionFaultEnableDefault,  FaultCntl::kPde2ProtectionFaultEnableDefault,
    FaultCntl::kTranslateFurtherProtectionFaultEnableDefault, FaultCntl::kNackProtectionFaultEnableDefault,
    FaultCntl::kDummyPageProtectionFaultEnableDefault, FaultCntl::kValidProtectionFaultEnableDefault,
    FaultCntl::kReadProtectionFaultEnableDefault, FaultCntl::kWriteProtectionFaultEnableDefault,
    FaultCntl::kExecuteProtectionFaultEnableDefault};

}  // namespace

const char* hub_status_name(HubStatus status) {
  switch (status) {
    case HubStatus::kOk: return "ok";
    case HubStatus::kAbsent: return "absent";
    case HubStatus::kBadConfig: return "bad configuration";
    case HubStatus::kTimeout: return "timeout";
    case HubStatus::kDeviceLost: return "device lost";
    case HubStatus::kSkipped: return "skipped";
    case HubStatus::kFirmware: return "firmware path failed";
  }
  return "?";
}

const HubTable& gfxhub_table(reg::GcHeader header) {
  switch (header) {
    case reg::GcHeader::Gc1103: return reg::hub::kGfxhub3_0_3;
    case reg::GcHeader::Gc1150: return reg::hub::kGfxhub11_5_0;
    case reg::GcHeader::Gc1100: break;
  }
  return reg::hub::kGfxhub3_0;
}

const HubTable* mmhub_table(amd_core::IpVersion v) {
  if (v.major != 3) return nullptr;
  if (v.minor == 0) {
    switch (v.revision) {
      case 0: return &reg::hub::kMmhub3_0_0;
      case 1: return &reg::hub::kMmhub3_0_1;
      case 2: return &reg::hub::kMmhub3_0_2;
      default: return nullptr;
    }
  }
  return v.minor == 3 ? &reg::hub::kMmhub3_3_0 : nullptr;
}

uint32_t l2_cntl3_base(const HubTable& table) { return &table == &reg::hub::kGfxhub3_0 ? 0x80120007u : 0x80100007u; }

uint32_t invalidate_request(uint32_t vmid, uint32_t flush_type) {
  using R = gc::GcvmInvalidateEng0Req;
  return Placed{}
      .set(R::kPerVmidInvalidateReq, 1u << (vmid & 15))
      .set(R::kFlushType, flush_type)
      .set(R::kInvalidateL2Ptes, 1)
      .set(R::kInvalidateL2Pde0, 1)
      .set(R::kInvalidateL2Pde1, 1)
      .set(R::kInvalidateL2Pde2, 1)
      .set(R::kInvalidateL1Ptes, 1)
      .set(R::kClearProtectionFaultStatusAddr, 0)
      .value;
}

FaultStatus decode_fault_status(uint32_t raw) {
  using S = gc::GcvmL2ProtectionFaultStatus;
  FaultStatus s;
  s.raw = raw;
  s.more_faults = S::kMoreFaults.take(raw) != 0;
  s.walker_error = static_cast<uint8_t>(S::kWalkerError.take(raw));
  s.permission_faults = static_cast<uint8_t>(S::kPermissionFaults.take(raw));
  s.mapping_error = S::kMappingError.take(raw) != 0;
  s.cid = static_cast<uint16_t>(S::kCid.take(raw));
  s.write = S::kRw.take(raw) != 0;
  s.atomic = S::kAtomic.take(raw) != 0;
  s.vmid = static_cast<uint8_t>(S::kVmid.take(raw));
  s.vf = S::kVf.take(raw) != 0;
  s.vfid = static_cast<uint8_t>(S::kVfid.take(raw));
  s.prt = S::kPrt.take(raw) != 0;
  return s;
}

const char* gfxhub_client_name(uint16_t cid) {
  static constexpr const char* kNames[] = {"CB/DB", nullptr, "GE1",   "GE2",   "CPF", "CPC",   "CPG",   "RLC",   "TCP",
                                           "SQC (inst)", "SQC (data)", "SQG", nullptr, "SDMA0", "SDMA1", "GCR", "SDMA2", "SDMA3"};
  return cid < sizeof(kNames) / sizeof(kNames[0]) ? kNames[cid] : nullptr;
}

const char* mmhub3_client_name(uint16_t cid, bool write) {
  // 9.6: the MMHUB 3.0.0 ids. Read and write share most; VCN0 is 20 for writes and 52 for reads; 2, 3, 10 to 15 are write clients only.
  static constexpr const char* kCommon[24] = {"VMC",   nullptr, nullptr, nullptr, "DCEDMC", "DCEVGA", "MP0",   "MP1",
                                              "MPIO",  nullptr, nullptr, nullptr, nullptr,  nullptr,  nullptr, nullptr,
                                              "HDP",   "LSDMA", "JPEG",  "VCNU0", nullptr,  "VSCH",   "VCNU1", "VCN1"};
  static constexpr const char* kWriteOnly[16] = {nullptr, nullptr, "DBGUNBIO", "DCEDWB", nullptr, nullptr, nullptr, nullptr,
                                                 nullptr, nullptr, "DBGU0",    "DBGU1",  "DBGU2", "DBGU3", "XDP",   "OSSSYS"};
  if (write && cid == 20) return "VCN0";
  if (!write && cid == 52) return "VCN0";
  if (cid >= 24) return nullptr;
  if (kCommon[cid] != nullptr) return kCommon[cid];
  return write && cid < 16 ? kWriteOnly[cid] : nullptr;
}

FaultVector decode_fault_vector(uint32_t src_data0, uint32_t src_data1, uint32_t src_data2) {
  FaultVector v;
  v.address = (uint64_t{src_data0} << 12) | (uint64_t{src_data1 & 0xFu} << 44);
  v.retry = (src_data1 & 0x80u) != 0;
  v.write = (src_data1 & 0x20u) != 0;
  v.cam_index = static_cast<uint16_t>(src_data2 & 0x3FFu);
  return v;
}

HubStatus place_mc(const VramLocation& vram, const McPlan& plan, amd_core::McLayout* out) {
  amd_core::McLayoutInput in;
  in.generation = amd_core::GmcGeneration::kGc11;
  in.gc = plan.gc;
  in.fb_location_base = vram.fb_base;
  in.vram_bytes = vram.vram_bytes;
  in.gart_bytes = plan.gart_bytes;
  in.virtual_function = plan.sriov;
  // 9.2 step 3: the AGP window exists on GC below 11.5.0 only.
  const bool below_11_5 = plan.gc.major == 11 && plan.gc.minor < 5;
  in.agp_requested = plan.agp_requested && below_11_5;
  if (plan.gc.major != 11) [[unlikely]] return HubStatus::kBadConfig;
  return amd_core::place_mc_windows(in, out) == amd_core::McLayoutError::kNone ? HubStatus::kOk : HubStatus::kBadConfig;
}

// --- AmdNavi3xHub ----------------------------------------------------------------------------------------------------------------------

AmdNavi3xHub::AmdNavi3xHub(driver::IRegisterSpace& mmio, const HubTable& table, HubKind kind, ArrayView<const uint32_t> bases)
    : mmio_(mmio), table_(table), kind_(kind), bases_(bases) {}

bool AmdNavi3xHub::dword(HubReg r, uint32_t* out, uint32_t extra) const {
  if (!r.present || r.segment >= bases_.size()) [[unlikely]] return false;
  const uint64_t d = uint64_t{bases_[r.segment]} + r.index + extra;
  if (d * 4 + 4 > mmio_.length()) [[unlikely]] return false;
  *out = static_cast<uint32_t>(d);
  return true;
}

bool AmdNavi3xHub::resolve(ArrayView<const HubReg> regs) const {
  for (const HubReg r : regs) {
    uint32_t d = 0;
    if (!dword(r, &d)) [[unlikely]] return false;
  }
  return true;
}

uint32_t AmdNavi3xHub::context_cntl_stride() const { return table_.context1_cntl.index - table_.context0_cntl.index; }
uint32_t AmdNavi3xHub::context_address_stride() const { return table_.context1_base_lo.index - table_.context0_base_lo.index; }
uint32_t AmdNavi3xHub::engine_stride() const { return table_.eng1_req.index - table_.eng0_req.index; }
uint32_t AmdNavi3xHub::engine_range_stride() const { return table_.eng1_range_lo.index - table_.eng0_range_lo.index; }

uint32_t AmdNavi3xHub::read_at(uint32_t d) { return mmio_.read32(uint64_t{d} * 4); }
void AmdNavi3xHub::write_at(uint32_t d, uint32_t value) { mmio_.write32(uint64_t{d} * 4, value); }

bool AmdNavi3xHub::poll_at(uint32_t d, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint32_t* last) {
  return mmio_.poll32(uint64_t{d} * 4, mask, expected, time, kUsecTimeoutUs, 1, last);
}

HubStatus AmdNavi3xHub::read_vram_location(uint32_t vram_mib, VramLocation* out) {
  uint32_t base = 0, offset = 0;
  if (!dword(table_.fb_location_base, &base) || !dword(table_.fb_offset, &offset)) [[unlikely]] return HubStatus::kAbsent;
  if (vram_mib == 0 || vram_mib == 0xFFFFFFFFu) [[unlikely]] return HubStatus::kBadConfig;
  const uint32_t b = read_at(base), o = read_at(offset);
  if (b == 0xFFFFFFFFu || o == 0xFFFFFFFFu) [[unlikely]] return HubStatus::kDeviceLost;
  VramLocation v;
  v.fb_base = uint64_t{gc::GcmcVmFbLocationBase::kFbBase.take(b)} << 24;
  v.fb_offset = uint64_t{gc::GcmcVmFbOffset::kFbOffset.take(o)} << 24;
  v.vram_bytes = uint64_t{vram_mib} << 20;
  *out = v;
  return HubStatus::kOk;
}

HubStatus AmdNavi3xHub::enable(const HubEnableConfig& c, IHdpFlush& hdp, driver::ITimeSource& time, uint32_t* vm_context_cntl) {
  const HubTable& t = table_;
  const amd_core::PageTableGeometry& g = c.geometry;
  if (g.max_pfn == 0 || g.max_pfn > (uint64_t{1} << 36) || c.fb_end < c.fb_start || c.gart_end < c.gart_start ||
      (c.gart_start & 0xFFF) != 0 || g.page_table_depth > 3 || g.page_table_block_size > 15) [[unlikely]] {
    return HubStatus::kBadConfig;
  }
  const bool gfx = kind_ == HubKind::kGfx;
  // GFXHUB 3.0.3 and 11.5.0 skip step 3 under SR-IOV; GFXHUB 3.0 and every MMHUB do it.
  const bool aperture_step = !(c.sriov && gfx && &t != &reg::hub::kGfxhub3_0);
  // Every register written unconditionally must resolve before the first write.
  const HubReg always[] = {t.context0_base_lo, t.context0_base_hi, t.context0_start_lo, t.context0_start_hi, t.context0_end_lo,
                           t.context0_end_hi, t.l1_tlb_cntl, t.context0_cntl, t.context1_cntl, t.context1_base_lo, t.eng0_req,
                           t.eng1_req, t.eng0_ack, t.eng0_range_lo, t.eng0_range_hi, t.eng1_range_lo};
  if (!resolve(always)) [[unlikely]] return HubStatus::kAbsent;
  if (aperture_step) {
    const HubReg aperture[] = {t.agp_base, t.agp_bot, t.agp_top, t.system_aperture_low, t.system_aperture_high, t.default_addr_lsb,
                               t.default_addr_msb, t.fault_default_lo, t.fault_default_hi, t.fault_cntl2};
    if (!resolve(aperture)) [[unlikely]] return HubStatus::kAbsent;
  }
  if (!c.sriov) {
    const HubReg native[] = {t.l2_cntl, t.l2_cntl2, t.l2_cntl3, t.l2_cntl4, t.l2_cntl5, t.identity_low_lo, t.identity_low_hi,
                             t.identity_high_lo, t.identity_high_hi, t.identity_offset_lo, t.identity_offset_hi, t.fault_cntl};
    if (!resolve(native)) [[unlikely]] return HubStatus::kAbsent;
  }
  if (gfx && !resolve(ArrayView<const HubReg>(&t.cp_debug, 1))) [[unlikely]] return HubStatus::kAbsent;
  const bool sriov_fb = c.sriov && gfx && &t == &reg::hub::kGfxhub3_0;
  if (sriov_fb) {
    const HubReg fb[] = {t.fb_location_base, t.fb_location_top};
    if (!resolve(fb)) [[unlikely]] return HubStatus::kAbsent;
  }
  const uint32_t cntl_stride = context_cntl_stride(), addr_stride = context_address_stride(), range_stride = engine_range_stride();
  if (cntl_stride == 0 || addr_stride == 0 || range_stride == 0) [[unlikely]] return HubStatus::kAbsent;

  uint32_t d = 0;
  const auto w = [&](HubReg r, uint32_t value, uint32_t extra = 0) {
    if (dword(r, &d, extra)) write_at(d, value);
  };
  const auto u = [&](HubReg r, const Placed& p) {
    if (dword(r, &d)) write_at(d, (read_at(d) & ~p.mask) | p.value);
  };

  // MMHUB under SR-IOV: the contexts-disable register = 0 where the hub has it (9.3).
  if (c.sriov && !gfx && t.contexts_disable.present) w(t.contexts_disable, 0);
  // 1. SR-IOV guest on GFXHUB 3.0: the VF places its frame buffer.
  if (sriov_fb) {
    w(t.fb_location_base, lo32(c.fb_start >> 24));
    w(t.fb_location_top, lo32(c.fb_end >> 24));
  }
  // 2. Context 0: the GART.
  w(t.context0_base_lo, lo32(c.gart_pde));
  w(t.context0_base_hi, hi32(c.gart_pde));
  w(t.context0_start_lo, lo32(c.gart_start >> 12));
  w(t.context0_start_hi, lo32(c.gart_start >> 44));
  w(t.context0_end_lo, lo32(c.gart_end >> 12));
  w(t.context0_end_hi, lo32(c.gart_end >> 44));
  // 3. System aperture.
  if (aperture_step) {
    w(t.agp_base, 0);
    w(t.agp_bot, lo32(c.agp_start >> 24));
    w(t.agp_top, lo32(c.agp_end >> 24));
    const uint64_t low = c.fb_start < c.agp_start ? c.fb_start : c.agp_start;
    const uint64_t high = c.fb_end > c.agp_end ? c.fb_end : c.agp_end;
    w(t.system_aperture_low, lo32(low >> 18));
    w(t.system_aperture_high, lo32(high >> 18));
    w(t.default_addr_lsb, lo32(c.scratch_page >> 12));
    w(t.default_addr_msb, lo32(c.scratch_page >> 44));
    w(t.fault_default_lo, lo32(c.dummy_page_bus >> 12));
    w(t.fault_default_hi, lo32(c.dummy_page_bus >> 44));
    u(t.fault_cntl2, Placed{}
                         .set(gc::GcvmL2ProtectionFaultCntl2::kActivePageMigrationPteReadRetry, 1)
                         .set(gc::GcvmL2ProtectionFaultCntl2::kEnableRetryFaultInterrupt, 1));
  }
  // 4. L1 TLB.
  using L1 = gc::GcmcVmMxL1TlbCntl;
  u(t.l1_tlb_cntl, Placed{}
                       .set(L1::kEnableL1Tlb, 1)
                       .set(L1::kSystemAccessMode, kSystemAccessMode)
                       .set(L1::kEnableAdvancedDriverModel, 1)
                       .set(L1::kSystemApertureUnmappedAccess, 0)
                       .set(L1::kEcoBits, 0)
                       .set(L1::kMtype, kMtypeUc));
  // 5. L2 cache (not under SR-IOV).
  if (!c.sriov) {
    using C = gc::GcvmL2Cntl;
    u(t.l2_cntl, Placed{}
                     .set(C::kEnableL2Cache, 1)
                     .set(C::kEnableL2FragmentProcessing, 0)
                     .set(C::kEnableDefaultPageOutToSystemMemory, 1)
                     .set(C::kL2Pde0CacheTagGenerationMode, 0)
                     .set(C::kPdeFaultClassification, 0)
                     .set(C::kContext1IdentityAccessMode, 1)
                     .set(C::kIdentityModeFragmentSize, 0));
    u(t.l2_cntl2, Placed{}.set(gc::GcvmL2Cntl2::kInvalidateAllL1Tlbs, 1).set(gc::GcvmL2Cntl2::kInvalidateL2Cache, 1));
    const bool tf = g.translate_further;
    Placed l3{~0u, l2_cntl3_base(t)};
    l3.set(gc::GcvmL2Cntl3::kBankSelect, tf ? kBankSelectTf : kBankSelect);
    l3.set(gc::GcvmL2Cntl3::kL2CacheBigkFragmentSize, tf ? kBigkTf : kBigk);
    w(t.l2_cntl3, l3.value);
    Placed l4{~0u, kL2Cntl4Base};
    l4.set(gc::GcvmL2Cntl4::kVmcTapPdeRequestPhysical, 0).set(gc::GcvmL2Cntl4::kVmcTapPteRequestPhysical, 0);
    w(t.l2_cntl4, l4.value);
    Placed l5{~0u, kL2Cntl5Base};
    l5.set(gc::GcvmL2Cntl5::kL2CacheSmallkFragmentSize, 0);
    w(t.l2_cntl5, l5.value);
  }
  // 6. Context 0.
  using C0 = gc::GcvmContext0Cntl;
  u(t.context0_cntl, Placed{}.set(C0::kEnableContext, 1).set(C0::kPageTableDepth, 0).set(C0::kRetryPermissionOrInvalidPageFault, 0));
  // 7. Identity aperture off (not under SR-IOV).
  if (!c.sriov) {
    w(t.identity_low_lo, 0xFFFFFFFFu);
    w(t.identity_low_hi, 0x0000000Fu);
    w(t.identity_high_lo, 0);
    w(t.identity_high_hi, 0);
    w(t.identity_offset_lo, 0);
    w(t.identity_offset_hi, 0);
  }
  // 8. Contexts 1 to 15.
  using C1 = gc::GcvmContext1Cntl;
  Placed cn;
  cn.set(C1::kEnableContext, 1).set(C1::kPageTableDepth, g.page_table_depth).set(C1::kPageTableBlockSize, g.page_table_block_size);
  for (const driver::RegisterField f : kContextFaultDefaults) cn.set(f, 1);
  cn.set(C1::kRetryPermissionOrInvalidPageFault, c.no_retry ? 0 : 1);
  const uint64_t last_pfn = g.max_pfn - 1;
  for (uint32_t i = 0; i < kHubVmids - 1; ++i) {
    if (dword(t.context1_cntl, &d, i * cntl_stride)) write_at(d, (read_at(d) & ~cn.mask) | cn.value);
    w(t.context0_start_lo, 0, (i + 1) * addr_stride);
    w(t.context0_start_hi, 0, (i + 1) * addr_stride);
    w(t.context0_end_lo, lo32(last_pfn), (i + 1) * addr_stride);
    w(t.context0_end_hi, hi32(last_pfn), (i + 1) * addr_stride);
  }
  if (vm_context_cntl != nullptr && dword(t.context1_cntl, &d)) *vm_context_cntl = read_at(d);
  // 9. Every invalidation engine covers the whole space.
  for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
    w(t.eng0_range_lo, 0xFFFFFFFFu, e * range_stride);
    w(t.eng0_range_hi, 0x1F, e * range_stride);
  }
  // 10. Fault behaviour: the CP must not halt on a page fault (GFXHUB); the L2 fault defaults (not under SR-IOV).
  if (gfx) u(t.cp_debug, Placed{}.set(gc::CpDebug::kCpgUtcl1ErrorHaltDisable, 1));
  if (!c.sriov) {
    const uint32_t v = c.stop_on_every_fault ? 0 : 1;
    Placed fc;
    for (const driver::RegisterField f : kL2FaultDefaults) fc.set(f, v);
    fc.set(FaultCntl::kCrashOnNoRetryFault, v ^ 1).set(FaultCntl::kCrashOnRetryFault, v ^ 1);
    u(t.fault_cntl, fc);
  }
  // 11. HDP flush, then invalidate VMID 0 on this hub (through the registers: no firmware runs yet).
  if (!hdp.flush_hdp()) [[unlikely]] return HubStatus::kFirmware;
  FlushOptions options;
  options.semaphore = !gfx && !c.sriov;
  options.sriov = c.sriov;
  return flush_registers(0, options, time);
}

HubStatus AmdNavi3xHub::disable() {
  const HubTable& t = table_;
  const HubReg regs[] = {t.context0_cntl, t.context1_cntl, t.l1_tlb_cntl, t.l2_cntl, t.l2_cntl3};
  if (!resolve(regs)) [[unlikely]] return HubStatus::kAbsent;
  const uint32_t stride = context_cntl_stride();
  uint32_t d = 0;
  for (uint32_t n = 0; n < kHubVmids; ++n) {
    if (dword(t.context0_cntl, &d, n * stride)) write_at(d, 0);
  }
  using L1 = gc::GcmcVmMxL1TlbCntl;
  if (dword(t.l1_tlb_cntl, &d)) write_at(d, read_at(d) & ~(L1::kEnableL1Tlb.mask() | L1::kEnableAdvancedDriverModel.mask()));
  if (dword(t.l2_cntl, &d)) write_at(d, read_at(d) & ~gc::GcvmL2Cntl::kEnableL2Cache.mask());
  if (dword(t.l2_cntl3, &d)) write_at(d, 0);
  return HubStatus::kOk;
}

HubStatus AmdNavi3xHub::set_fault_interrupts(bool enable) {
  const HubReg regs[] = {table_.context0_cntl, table_.context1_cntl};
  if (!resolve(regs)) [[unlikely]] return HubStatus::kAbsent;
  const uint32_t stride = context_cntl_stride();
  uint32_t d = 0;
  for (uint32_t n = 0; n < kHubVmids; ++n) {
    if (!dword(table_.context0_cntl, &d, n * stride)) [[unlikely]] return HubStatus::kAbsent;
    const uint32_t old = read_at(d);
    write_at(d, enable ? (old | kContextFaultInterruptMask) : (old & ~kContextFaultInterruptMask));
  }
  return HubStatus::kOk;
}

HubStatus AmdNavi3xHub::set_context_base(uint32_t vmid, uint64_t pde) {
  if (vmid >= kHubVmids) [[unlikely]] return HubStatus::kBadConfig;
  const uint32_t stride = context_address_stride();
  uint32_t lo = 0, hi = 0;
  if (!table_.context1_base_lo.present || !dword(table_.context0_base_lo, &lo, vmid * stride) ||
      !dword(table_.context0_base_hi, &hi, vmid * stride)) [[unlikely]] {
    return HubStatus::kAbsent;
  }
  write_at(lo, lo32(pde));
  write_at(hi, hi32(pde));
  return HubStatus::kOk;
}

HubStatus AmdNavi3xHub::flush_registers(uint32_t vmid, const FlushOptions& o, driver::ITimeSource& time) {
  const HubTable& t = table_;
  const uint32_t stride = engine_stride();
  uint32_t sem = 0, req = 0, ack = 0;
  const bool use_sem = o.semaphore && kind_ == HubKind::kMm && !o.sriov;
  if (stride == 0 || !dword(t.eng0_req, &req, kDriverEngine * stride) || !dword(t.eng0_ack, &ack, kDriverEngine * stride) ||
      (use_sem && !dword(t.eng0_sem, &sem, kDriverEngine * stride))) [[unlikely]] {
    return HubStatus::kAbsent;
  }
  kernel::ScopedMutex guard(flush_lock_);
  uint32_t last = 0;
  if (use_sem) {
    if (!poll_at(sem, 1, 1, time, &last)) [[unlikely]] return HubStatus::kTimeout;
    if (last == 0xFFFFFFFFu) [[unlikely]] return HubStatus::kDeviceLost;
  }
  const uint32_t bit = 1u << vmid;
  write_at(req, invalidate_request(vmid, o.flush_type));
  HubStatus result = HubStatus::kOk;
  if (!poll_at(ack, bit, bit, time, &last)) [[unlikely]] {
    result = HubStatus::kTimeout;
  } else if (last == 0xFFFFFFFFu) [[unlikely]] {
    result = HubStatus::kDeviceLost;
  }
  if (use_sem) write_at(sem, 0);
  // 5. The MMHUB re-arm: set bit 25, read it back (not under SR-IOV, where the hub has the register).
  uint32_t cid2 = 0;
  if (result == HubStatus::kOk && kind_ == HubKind::kMm && !o.sriov && dword(t.bank_select_reserved_cid2, &cid2)) {
    write_at(cid2, read_at(cid2) | kRearmBit);
    (void)read_at(cid2);
  }
  return result;
}

HubStatus AmdNavi3xHub::flush_cpu(uint32_t vmid, const FlushOptions& o, IHdpFlush& hdp, driver::ITimeSource& time) {
  if (vmid >= kHubVmids || o.flush_type > 7) [[unlikely]] return HubStatus::kBadConfig;
  // 1. GFXHUB while GC is powered down: nothing to flush (an ordinary outcome).
  if (kind_ == HubKind::kGfx && !o.gc_powered) return HubStatus::kSkipped;
  // 2. HDP flush.
  if (!hdp.flush_hdp()) [[unlikely]] return HubStatus::kFirmware;
  // 3. The firmware does the write and the wait when the MES ring or a KIQ runs.
  if (o.firmware != nullptr && o.firmware->running()) {
    const uint32_t stride = engine_stride();
    uint32_t req = 0, ack = 0;
    if (stride == 0 || !dword(table_.eng0_req, &req, kDriverEngine * stride) || !dword(table_.eng0_ack, &ack, kDriverEngine * stride))
        [[unlikely]] {
      return HubStatus::kAbsent;
    }
    return o.firmware->write_wait(req, invalidate_request(vmid, o.flush_type), ack, 1u << vmid) ? HubStatus::kOk : HubStatus::kFirmware;
  }
  // 4 and 5. The registers.
  return flush_registers(vmid, o, time);
}

bool AmdNavi3xHub::emit_vm_flush(amd_core::AmdCorePm4Writer& writer, uint32_t engine, uint32_t vmid, uint64_t pde, bool semaphore) {
  const uint32_t es = engine_stride(), as = context_address_stride();
  uint32_t sem = 0, req = 0, ack = 0, lo = 0, hi = 0;
  const bool use_sem = semaphore && kind_ == HubKind::kMm;
  if (engine >= kInvalidationEngines || vmid >= kHubVmids || es == 0 || as == 0 || !dword(table_.eng0_req, &req, engine * es) ||
      !dword(table_.eng0_ack, &ack, engine * es) || (use_sem && !dword(table_.eng0_sem, &sem, engine * es)) ||
      !dword(table_.context0_base_lo, &lo, vmid * as) || !dword(table_.context0_base_hi, &hi, vmid * as)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  // 1. (MMHUB) acquire the engine's semaphore.
  if (use_sem) writer.wait_register(sem, 1, 1, amd_core::WaitFunction::kEqual, 0x20);
  // 2. The page-directory base of the VMID.
  writer.write_register(lo, lo32(pde));
  writer.write_register(hi, hi32(pde));
  // 3. REQ, then wait for the VMID's ACK bit.
  writer.write_then_wait(req, ack, invalidate_request(vmid), 1u << vmid, 0x20);
  // 4. (MMHUB) release.
  if (use_sem) writer.write_register(sem, 0);
  return writer.ok();
}

bool AmdNavi3xHub::emit_vm_flush(amd_core::AmdCoreSdmaWriter& writer, uint32_t engine, uint32_t vmid, uint64_t pde) {
  const uint32_t as = context_address_stride();
  uint32_t lo = 0, hi = 0;
  if (kind_ != HubKind::kGfx || engine >= kInvalidationEngines || vmid >= kHubVmids || as == 0 ||
      !dword(table_.context0_base_lo, &lo, vmid * as) || !dword(table_.context0_base_hi, &hi, vmid * as)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.register_write(lo, lo32(pde));
  writer.register_write(hi, hi32(pde));
  writer.vm_invalidation(engine, invalidate_request(vmid), vmid);
  return writer.ok();
}

HubStatus AmdNavi3xHub::read_fault(FaultStatus* out) {
  uint32_t status = 0, cntl = 0;
  if (!dword(table_.fault_status, &status) || !dword(table_.fault_cntl, &cntl)) [[unlikely]] return HubStatus::kAbsent;
  uint32_t raw = read_at(status);
  if (kind_ == HubKind::kGfx) raw = read_at(status);   // GFXHUB: the second read is the settled value
  if (raw == 0xFFFFFFFFu) [[unlikely]] return HubStatus::kDeviceLost;
  *out = decode_fault_status(raw);
  write_at(cntl, read_at(cntl) | FaultCntl::kClearProtectionFaultStatusAddr.mask());
  return HubStatus::kOk;
}

}  // namespace hardware::amd_navi3x
