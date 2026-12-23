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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xNbio.hpp"

namespace hardware::amd_navi1x {
namespace {

namespace gc = reg::gc;
namespace mm = reg::mmhub;

constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
constexpr bool same(driver::RegisterField a, driver::RegisterField b) { return a.shift == b.shift && a.bits == b.bits; }

// The GFXHUB field constants are used for both hubs: the MMHUB 2.0 fields must sit at the same places.
static_assert(same(gc::kGcvmL2Cntl_EnableL2Cache, mm::kMmvmL2Cntl_EnableL2Cache) &&
              same(gc::kGcvmL2Cntl_EnableDefaultPageOutToSystemMemory, mm::kMmvmL2Cntl_EnableDefaultPageOutToSystemMemory) &&
              same(gc::kGcvmL2Cntl_Context1IdentityAccessMode, mm::kMmvmL2Cntl_Context1IdentityAccessMode) &&
              same(gc::kGcvmL2Cntl_IdentityModeFragmentSize, mm::kMmvmL2Cntl_IdentityModeFragmentSize) &&
              same(gc::kGcvmL2Cntl_PdeFaultClassification, mm::kMmvmL2Cntl_PdeFaultClassification) &&
              same(gc::kGcvmL2Cntl_L2Pde0CacheTagGenerationMode, mm::kMmvmL2Cntl_L2Pde0CacheTagGenerationMode) &&
              same(gc::kGcvmL2Cntl2_InvalidateAllL1Tlbs, mm::kMmvmL2Cntl2_InvalidateAllL1Tlbs) &&
              same(gc::kGcvmL2Cntl2_InvalidateL2Cache, mm::kMmvmL2Cntl2_InvalidateL2Cache) &&
              same(gc::kGcvmL2Cntl3_BankSelect, mm::kMmvmL2Cntl3_BankSelect) &&
              same(gc::kGcvmL2Cntl3_L2CacheBigkFragmentSize, mm::kMmvmL2Cntl3_L2CacheBigkFragmentSize) &&
              same(gc::kGcvmL2Cntl4_VmcTapPdeRequestPhysical, mm::kMmvmL2Cntl4_VmcTapPdeRequestPhysical) &&
              same(gc::kGcvmL2Cntl4_VmcTapPteRequestPhysical, mm::kMmvmL2Cntl4_VmcTapPteRequestPhysical) &&
              same(gc::kGcvmL2Cntl5_L2CacheSmallkFragmentSize, mm::kMmvmL2Cntl5_L2CacheSmallkFragmentSize) &&
              same(gc::kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry,
                   mm::kMmvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry) &&
              same(gc::kGcvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt, mm::kMmvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt) &&
              same(gc::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault, mm::kMmvmL2ProtectionFaultCntl_CrashOnRetryFault) &&
              same(gc::kGcvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault,
                   mm::kMmvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault) &&
              same(gc::kGcvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault,
                   mm::kMmvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault) &&
              same(gc::kGcmcVmMxL1TlbCntl_Mtype, mm::kMmmcVmMxL1TlbCntl_Mtype) &&
              same(gc::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel, mm::kMmmcVmMxL1TlbCntl_EnableAdvancedDriverModel) &&
              same(gc::kGcmcVmMxL1TlbCntl_SystemAccessMode, mm::kMmmcVmMxL1TlbCntl_SystemAccessMode) &&
              same(gc::kGcvmContext1Cntl_PageTableDepth, mm::kMmvmContext1Cntl_PageTableDepth) &&
              same(gc::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, mm::kMmvmContext1Cntl_RetryPermissionOrInvalidPageFault) &&
              same(gc::kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault, mm::kMmvmContext1Cntl_ExecuteProtectionFaultEnableDefault) &&
              same(gc::kGcvmContext1Cntl_ExecuteProtectionFaultEnableInterrupt, mm::kMmvmContext1Cntl_ExecuteProtectionFaultEnableInterrupt));
// The per-index strides the code uses.
static_assert(gc::kGcvmContext1Cntl == gc::kGcvmContext0Cntl + 4 && mm::kMmvmContext1Cntl == mm::kMmvmContext0Cntl + 4);
static_assert(gc::kGcvmInvalidateEng1Req == gc::kGcvmInvalidateEng0Req + 4 && mm::kMmvmInvalidateEng1Req == mm::kMmvmInvalidateEng0Req + 4);
static_assert(gc::kGcvmInvalidateEng1AddrRangeLo32 == gc::kGcvmInvalidateEng0AddrRangeLo32 + 8 &&
              mm::kMmvmInvalidateEng1AddrRangeLo32 == mm::kMmvmInvalidateEng0AddrRangeLo32 + 8);
static_assert(gc::kGcvmContext1PageTableBaseAddrLo32 == gc::kGcvmContext0PageTableBaseAddrLo32 + 8 &&
              gc::kGcvmContext1PageTableStartAddrLo32 == gc::kGcvmContext0PageTableStartAddrLo32 + 8 &&
              gc::kGcvmContext1PageTableEndAddrLo32 == gc::kGcvmContext0PageTableEndAddrLo32 + 8);
static_assert(mm::kMmvmContext1PageTableBaseAddrLo32 == mm::kMmvmContext0PageTableBaseAddrLo32 + 8 &&
              mm::kMmvmContext1PageTableStartAddrLo32 == mm::kMmvmContext0PageTableStartAddrLo32 + 8 &&
              mm::kMmvmContext1PageTableEndAddrLo32 == mm::kMmvmContext0PageTableEndAddrLo32 + 8);

constexpr HubRegisters kGfxhub = {
    gc::kGcvmL2Cntl, gc::kGcvmL2Cntl2, gc::kGcvmL2Cntl3, gc::kGcvmL2Cntl4, gc::kGcvmL2Cntl5,
    gc::kGcvmL2ProtectionFaultCntl, gc::kGcvmL2ProtectionFaultCntl2, gc::kGcvmL2ProtectionFaultStatus,
    gc::kGcvmL2ProtectionFaultDefaultAddrLo32, gc::kGcvmL2ProtectionFaultDefaultAddrHi32,
    gc::kGcvmL2Context1IdentityApertureLowAddrLo32, gc::kGcvmL2Context1IdentityApertureLowAddrHi32,
    gc::kGcvmL2Context1IdentityApertureHighAddrLo32, gc::kGcvmL2Context1IdentityApertureHighAddrHi32,
    gc::kGcvmL2ContextIdentityPhysicalOffsetLo32, gc::kGcvmL2ContextIdentityPhysicalOffsetHi32,
    gc::kGcvmContext0Cntl,
    gc::kGcvmInvalidateEng0Sem, gc::kGcvmInvalidateEng0Req, gc::kGcvmInvalidateEng0Ack,
    gc::kGcvmInvalidateEng0AddrRangeLo32, gc::kGcvmInvalidateEng0AddrRangeHi32,
    gc::kGcvmContext0PageTableBaseAddrLo32, gc::kGcvmContext0PageTableBaseAddrHi32,
    gc::kGcvmContext0PageTableStartAddrLo32, gc::kGcvmContext0PageTableStartAddrHi32,
    gc::kGcvmContext0PageTableEndAddrLo32, gc::kGcvmContext0PageTableEndAddrHi32,
    gc::kGcmcVmSystemApertureDefaultAddrLsb, gc::kGcmcVmSystemApertureDefaultAddrMsb,
    gc::kGcmcVmAgpTop, gc::kGcmcVmAgpBot, gc::kGcmcVmAgpBase, gc::kGcmcVmSystemApertureLowAddr, gc::kGcmcVmSystemApertureHighAddr,
    gc::kGcmcVmMxL1TlbCntl,
    reg::osssys::kIhVmid0Lut,
};
constexpr HubRegisters kMmhub = {
    mm::kMmvmL2Cntl, mm::kMmvmL2Cntl2, mm::kMmvmL2Cntl3, mm::kMmvmL2Cntl4, mm::kMmvmL2Cntl5,
    mm::kMmvmL2ProtectionFaultCntl, mm::kMmvmL2ProtectionFaultCntl2, mm::kMmvmL2ProtectionFaultStatus,
    mm::kMmvmL2ProtectionFaultDefaultAddrLo32, mm::kMmvmL2ProtectionFaultDefaultAddrHi32,
    mm::kMmvmL2Context1IdentityApertureLowAddrLo32, mm::kMmvmL2Context1IdentityApertureLowAddrHi32,
    mm::kMmvmL2Context1IdentityApertureHighAddrLo32, mm::kMmvmL2Context1IdentityApertureHighAddrHi32,
    mm::kMmvmL2ContextIdentityPhysicalOffsetLo32, mm::kMmvmL2ContextIdentityPhysicalOffsetHi32,
    mm::kMmvmContext0Cntl,
    mm::kMmvmInvalidateEng0Sem, mm::kMmvmInvalidateEng0Req, mm::kMmvmInvalidateEng0Ack,
    mm::kMmvmInvalidateEng0AddrRangeLo32, mm::kMmvmInvalidateEng0AddrRangeHi32,
    mm::kMmvmContext0PageTableBaseAddrLo32, mm::kMmvmContext0PageTableBaseAddrHi32,
    mm::kMmvmContext0PageTableStartAddrLo32, mm::kMmvmContext0PageTableStartAddrHi32,
    mm::kMmvmContext0PageTableEndAddrLo32, mm::kMmvmContext0PageTableEndAddrHi32,
    mm::kMmmcVmSystemApertureDefaultAddrLsb, mm::kMmmcVmSystemApertureDefaultAddrMsb,
    mm::kMmmcVmAgpTop, mm::kMmmcVmAgpBot, mm::kMmmcVmAgpBase, mm::kMmmcVmSystemApertureLowAddr, mm::kMmmcVmSystemApertureHighAddr,
    mm::kMmmcVmMxL1TlbCntl,
    reg::osssys::kIhVmid0LutMm,
};

struct Bits {
  uint32_t mask = 0, value = 0;
  constexpr Bits& set(driver::RegisterField field, uint32_t v) {
    mask |= field.mask();
    value = (value & ~field.mask()) | field.place(v);
    return *this;
  }
};

// The seven *_PROTECTION_FAULT_ENABLE_DEFAULT bits of a CONTEXTn_CNTL (range, dummy page, PDE0, valid, read, write, execute).
constexpr uint32_t kContextFaultDefaults = (1u << 10) | (1u << 12) | (1u << 14) | (1u << 16) | (1u << 18) | (1u << 20) | (1u << 22);
// And the *_ENABLE_INTERRUPT bits (9, 11, ..., 21).
constexpr uint32_t kContextFaultInterrupts = (1u << 9) | (1u << 11) | (1u << 13) | (1u << 15) | (1u << 17) | (1u << 19) | (1u << 21);
static_assert(kContextFaultDefaults == (gc::kGcvmContext1Cntl_RangeProtectionFaultEnableDefault.mask() |
                                        gc::kGcvmContext1Cntl_DummyPageProtectionFaultEnableDefault.mask() |
                                        gc::kGcvmContext1Cntl_Pde0ProtectionFaultEnableDefault.mask() |
                                        gc::kGcvmContext1Cntl_ValidProtectionFaultEnableDefault.mask() |
                                        gc::kGcvmContext1Cntl_ReadProtectionFaultEnableDefault.mask() |
                                        gc::kGcvmContext1Cntl_WriteProtectionFaultEnableDefault.mask() |
                                        gc::kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault.mask()));
static_assert(kContextFaultInterrupts == (gc::kGcvmContext1Cntl_RangeProtectionFaultEnableInterrupt.mask() |
                                          gc::kGcvmContext1Cntl_DummyPageProtectionFaultEnableInterrupt.mask() |
                                          gc::kGcvmContext1Cntl_Pde0ProtectionFaultEnableInterrupt.mask() |
                                          gc::kGcvmContext1Cntl_ValidProtectionFaultEnableInterrupt.mask() |
                                          gc::kGcvmContext1Cntl_ReadProtectionFaultEnableInterrupt.mask() |
                                          gc::kGcvmContext1Cntl_WriteProtectionFaultEnableInterrupt.mask() |
                                          gc::kGcvmContext1Cntl_ExecuteProtectionFaultEnableInterrupt.mask()));

// 9.3 "Fault defaults": the eleven *_ENABLE_DEFAULT bits of L2_PROTECTION_FAULT_CNTL.
constexpr uint32_t kFaultDefaultBits = 0x1FFCu;   // bits 2-12
static_assert(kFaultDefaultBits == (gc::kGcvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_Pde0ProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_Pde1ProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_Pde2ProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_TranslateFurtherProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_NackProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_DummyPageProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_ValidProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_ReadProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_WriteProtectionFaultEnableDefault.mask() |
                                    gc::kGcvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault.mask()));
constexpr uint32_t kCrashBits = (1u << 30) | (1u << 31);

constexpr uint32_t kMtypeUc = 3;
constexpr uint32_t kSystemAccessMode = 3;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

}  // namespace

const HubRegisters& hub_registers(Hub hub) { return hub == Hub::kGfx ? kGfxhub : kMmhub; }

// --- 9.1 ------------------------------------------------------------------------------------------------------------------------------

McStatus read_mc_location(AmdNavi1xGc& gc, McLocation* out) {
  const uint32_t memsize = gc.read(reg::nbio::kRccDev0Epf0RccConfigMemsize);
  if (memsize == kAllOnes || memsize == 0) [[unlikely]] return McStatus::kNotReady;
  const uint32_t base = gc.read(gc::kGcmcVmFbLocationBase);
  const uint32_t offset = gc.read(gc::kGcmcVmFbOffset);
  if (base == kAllOnes || offset == kAllOnes) [[unlikely]] return McStatus::kDeviceLost;
  out->fb_base = uint64_t{gc::kGcmcVmFbLocationBase_FbBase.take(base)} << 24;
  out->fb_offset = uint64_t{gc::kGcmcVmFbOffset_FbOffset.take(offset)} << 24;
  out->vram_bytes = uint64_t{memsize} << 20;
  return McStatus::kOk;
}

amd_core::McLayoutError place_mc(const McLocation& location, bool virtual_function, uint64_t gart_bytes, amd_core::McLayout* out) {
  amd_core::McLayoutInput input;
  input.generation = amd_core::GmcGeneration::kGc10;
  input.gc = kGc10_1;
  input.fb_location_base = location.fb_base;
  input.vram_bytes = location.vram_bytes;
  input.gart_bytes = gart_bytes;
  input.virtual_function = virtual_function;
  return amd_core::place_mc_windows(input, out);
}

// --- 9.1, 9.2 -------------------------------------------------------------------------------------------------------------------------

bool page_geometry(amd_core::PageTableGeometry* out) {
  return amd_core::page_table_geometry(amd_core::GmcGeneration::kGc10, kGc10_1, 0, out);
}

bool addressing(amd_core::AddressingProfile* out) { return amd_core::addressing_profile(amd_core::GmcGeneration::kGc10, kGc10_1, out); }

bool gart_pte_flags(bool system_memory, bool snooped, uint64_t* flags) {
  return amd_core::kernel_pte_flags(amd_core::GmcGeneration::kGc10, system_memory, snooped, true, flags);
}

// --- 9.6 decoding ---------------------------------------------------------------------------------------------------------------------

bool decode_fault_iv(const amd_core::IvEntry& iv, VmFault* fault) {
  if (iv.client != ih_client::kVmc && iv.client != ih_client::kUtcl2) return false;
  fault->hub = iv.client == ih_client::kVmc ? Hub::kMm : Hub::kGfx;
  fault->address = uint64_t{iv.data[0]} << 12 | uint64_t{iv.data[1] & 0xFu} << 44;
  fault->retry = (iv.data[1] & 0x80u) != 0;
  fault->read = (iv.data[1] & 0x40u) != 0;
  fault->write_access = (iv.data[1] & 0x20u) != 0;
  fault->execute = (iv.data[1] & 0x10u) != 0;
  fault->vmid = iv.vmid;
  fault->pasid = iv.pasid;
  return true;
}

void decode_fault_status(uint32_t status, VmFault* fault) {
  fault->status = status;
  fault->more_faults = gc::kGcvmL2ProtectionFaultStatus_MoreFaults.take(status) != 0;
  fault->walker_error = static_cast<uint8_t>(gc::kGcvmL2ProtectionFaultStatus_WalkerError.take(status));
  fault->permission_faults = static_cast<uint8_t>(gc::kGcvmL2ProtectionFaultStatus_PermissionFaults.take(status));
  fault->mapping_error = gc::kGcvmL2ProtectionFaultStatus_MappingError.take(status) != 0;
  fault->cid = static_cast<uint16_t>(gc::kGcvmL2ProtectionFaultStatus_Cid.take(status));
  fault->rw = gc::kGcvmL2ProtectionFaultStatus_Rw.take(status) != 0;
  fault->atomic = gc::kGcvmL2ProtectionFaultStatus_Atomic.take(status) != 0;
  fault->status_vmid = static_cast<uint8_t>(gc::kGcvmL2ProtectionFaultStatus_Vmid.take(status));
}

// --- AmdNavi1xHub ---------------------------------------------------------------------------------------------------------------------

GmcStatus AmdNavi1xHub::init(const HubSetup& s) {
  const bool aligned = ((s.gart_table | s.gart_start | s.scratch_page | s.dummy_page) & 0xFFFu) == 0;
  if (!aligned || s.gart_end < s.gart_start || s.fb_end < s.fb_start || s.max_pfn == 0 || s.max_pfn > (uint64_t{1} << 36)) [[unlikely]] {
    return GmcStatus::kBadArgument;
  }
  // 1. GART aperture (context 0).
  const uint64_t base = s.gart_table | amd_core::pte::kValid;
  gc_.write(r_.context0_base_lo, lo32(base));
  gc_.write(r_.context0_base_hi, hi32(base));
  gc_.write(r_.context0_start_lo, lo32(s.gart_start >> 12));
  gc_.write(r_.context0_start_hi, lo32(s.gart_start >> 44));
  gc_.write(r_.context0_end_lo, lo32(s.gart_end >> 12));
  gc_.write(r_.context0_end_hi, lo32(s.gart_end >> 44));
  // 2. System aperture (the host programs the AGP and system-aperture registers of a VF).
  if (!s.virtual_function) {
    gc_.write(r_.agp_base, 0);
    gc_.write(r_.agp_bot, lo32(s.agp_start >> 24));
    gc_.write(r_.agp_top, lo32(s.agp_end >> 24));
    const uint64_t low = s.fb_start < s.agp_start ? s.fb_start : s.agp_start;
    const uint64_t high = s.fb_end > s.agp_end ? s.fb_end : s.agp_end;
    gc_.write(r_.aperture_low, lo32(low >> 18));
    gc_.write(r_.aperture_high, lo32(high >> 18));
    gc_.write(r_.default_addr_lsb, lo32(s.scratch_page >> 12));
    gc_.write(r_.default_addr_msb, lo32(s.scratch_page >> 44));
  }
  gc_.write(r_.fault_default_lo, lo32(s.dummy_page >> 12));
  gc_.write(r_.fault_default_hi, lo32(s.dummy_page >> 44));
  const Bits cntl2 = Bits{}.set(gc::kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry, 1)
                         .set(gc::kGcvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt, 1);
  (void)gc_.update(r_.fault_cntl2, cntl2.mask, cntl2.value);
  // 3. L1 TLB.
  const Bits l1 = Bits{}.set(gc::kGcmcVmMxL1TlbCntl_EnableL1Tlb, 1)
                      .set(gc::kGcmcVmMxL1TlbCntl_SystemAccessMode, kSystemAccessMode)
                      .set(gc::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel, 1)
                      .set(gc::kGcmcVmMxL1TlbCntl_SystemApertureUnmappedAccess, 0)
                      .set(gc::kGcmcVmMxL1TlbCntl_Mtype, kMtypeUc);
  (void)gc_.update(r_.l1_tlb_cntl, l1.mask, l1.value);
  // 4. L2 cache (the host's on a VF).
  if (!s.virtual_function) {
    const Bits l2 = Bits{}.set(gc::kGcvmL2Cntl_EnableL2Cache, 1)
                        .set(gc::kGcvmL2Cntl_EnableL2FragmentProcessing, 0)
                        .set(gc::kGcvmL2Cntl_EnableDefaultPageOutToSystemMemory, 1)
                        .set(gc::kGcvmL2Cntl_L2Pde0CacheTagGenerationMode, 0)
                        .set(gc::kGcvmL2Cntl_PdeFaultClassification, 0)
                        .set(gc::kGcvmL2Cntl_Context1IdentityAccessMode, 1)
                        .set(gc::kGcvmL2Cntl_IdentityModeFragmentSize, 0);
    (void)gc_.update(r_.l2_cntl, l2.mask, l2.value);
    const Bits l2b = Bits{}.set(gc::kGcvmL2Cntl2_InvalidateAllL1Tlbs, 1).set(gc::kGcvmL2Cntl2_InvalidateL2Cache, 1);
    (void)gc_.update(r_.l2_cntl2, l2b.mask, l2b.value);
    // L2_CNTL3 starts from its reset default. disable() writes 0, so the value seen at the first init is kept for later ones.
    if (!l2_cntl3_captured_) {
      l2_cntl3_default_ = gc_.read(r_.l2_cntl3);
      l2_cntl3_captured_ = true;
    }
    const Bits l3 = Bits{}.set(gc::kGcvmL2Cntl3_BankSelect, s.translate_further ? kL2Cntl3BankSelectTf : kL2Cntl3BankSelect)
                        .set(gc::kGcvmL2Cntl3_L2CacheBigkFragmentSize, s.translate_further ? kL2Cntl3BigkFragmentTf : kL2Cntl3BigkFragment);
    gc_.write(r_.l2_cntl3, (l2_cntl3_default_ & ~l3.mask) | l3.value);
    const Bits l4 = Bits{}.set(gc::kGcvmL2Cntl4_VmcTapPdeRequestPhysical, 0).set(gc::kGcvmL2Cntl4_VmcTapPteRequestPhysical, 0);
    (void)gc_.update(r_.l2_cntl4, l4.mask, l4.value);
    (void)gc_.update(r_.l2_cntl5, gc::kGcvmL2Cntl5_L2CacheSmallkFragmentSize.mask(), 0);
  }
  // 5. Context 0.
  const Bits c0 = Bits{}.set(gc::kGcvmContext1Cntl_EnableContext, 1)
                      .set(gc::kGcvmContext1Cntl_PageTableDepth, 0)
                      .set(gc::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, 0);
  (void)gc_.update(r_.context0_cntl, c0.mask, c0.value);
  // 6. Identity aperture off.
  gc_.write(r_.identity_low_lo, kAllOnes);
  gc_.write(r_.identity_low_hi, 0xF);
  gc_.write(r_.identity_high_lo, 0);
  gc_.write(r_.identity_high_hi, 0);
  gc_.write(r_.identity_offset_lo, 0);
  gc_.write(r_.identity_offset_hi, 0);
  // 7. Contexts 1-15: depth 3, block size 0, every fault default, the retry choice; the window [0, max_pfn - 1].
  Bits cn = Bits{}.set(gc::kGcvmContext1Cntl_EnableContext, 1)
                .set(gc::kGcvmContext1Cntl_PageTableDepth, 3)
                .set(gc::kGcvmContext1Cntl_PageTableBlockSize, 0)
                .set(gc::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, s.retry_faults ? 1 : 0);
  cn.mask |= kContextFaultDefaults;
  cn.value |= kContextFaultDefaults;
  const uint64_t last = s.max_pfn - 1;
  for (uint32_t n = 1; n < kVmids; ++n) {
    (void)gc_.update(r_.context0_cntl + 4 * n, cn.mask, cn.value);
    gc_.write(r_.context0_start_lo + 8 * n, 0);
    gc_.write(r_.context0_start_hi + 8 * n, 0);
    gc_.write(r_.context0_end_lo + 8 * n, lo32(last));
    gc_.write(r_.context0_end_hi + 8 * n, hi32(last));
  }
  // 8. Every invalidation engine covers the whole space.
  for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
    gc_.write(r_.eng0_range_lo + 8 * e, kAllOnes);
    gc_.write(r_.eng0_range_hi + 8 * e, 0x1F);
  }
  return GmcStatus::kOk;
}

void AmdNavi1xHub::disable(bool virtual_function) {
  for (uint32_t n = 0; n < kVmids; ++n) gc_.write(r_.context0_cntl + 4 * n, 0);
  (void)gc_.update(r_.l1_tlb_cntl, gc::kGcmcVmMxL1TlbCntl_EnableL1Tlb.mask() | gc::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel.mask(), 0);
  if (!virtual_function) {
    (void)gc_.update(r_.l2_cntl, gc::kGcvmL2Cntl_EnableL2Cache.mask(), 0);
    gc_.write(r_.l2_cntl3, 0);
  }
}

void AmdNavi1xHub::set_fault_defaults(bool redirect) {
  (void)gc_.update(r_.fault_cntl, kFaultDefaultBits | kCrashBits, redirect ? kFaultDefaultBits : kCrashBits);
}

void AmdNavi1xHub::set_fault_interrupts(bool enable) {
  for (uint32_t n = 0; n < kVmids; ++n) (void)gc_.update(r_.context0_cntl + 4 * n, kContextFaultInterrupts, enable ? kContextFaultInterrupts : 0);
}

GmcStatus AmdNavi1xHub::flush_direct(uint32_t vmid, uint32_t flush_type) {
  if (vmid >= kVmids || flush_type > 7) [[unlikely]] return GmcStatus::kBadArgument;
  driver::IRegisterSpace& space = gc_.space();
  driver::ITimeSource& time = gc_.time();
  const uint32_t sem = r_.eng0_sem + 4 * kKernelEngine, req = r_.eng0_req + 4 * kKernelEngine, ack = r_.eng0_ack + 4 * kKernelEngine;
  kernel::ScopedMutex guard(engine_lock_);
  uint32_t last = 0;
  // 1. MMHUB: reading the semaphore takes it; bit 0 reads 1 once it is ours.
  if (hub_ == Hub::kMm) {
    if (!space.poll32(sem, 1, 1, time, kFlushTimeoutUs, 1, &last)) [[unlikely]] return GmcStatus::kSemaphoreTimeout;
    if (last == kAllOnes) [[unlikely]] return GmcStatus::kDeviceLost;
  }
  // 2. The request; 3. the GFXHUB read-back of GC before 10.3 (every Navi 1x), value discarded.
  space.write32(req, invalidate_request(vmid, flush_type));
  if (hub_ == Hub::kGfx) (void)space.read32(req);
  // 4. The acknowledge bit of the VMID.
  GmcStatus status = GmcStatus::kOk;
  if (!space.poll32(ack, 1u << vmid, 1u << vmid, time, kFlushTimeoutUs, 1, &last)) [[unlikely]] {
    status = GmcStatus::kAckTimeout;
  } else if (last == kAllOnes) [[unlikely]] {
    status = GmcStatus::kDeviceLost;
  }
  // 5. MMHUB: release the semaphore whatever happened after it was taken.
  if (hub_ == Hub::kMm) space.write32(sem, 0);
  return status;
}

bool AmdNavi1xHub::set_context_base(uint32_t vmid, uint64_t pde) {
  if (vmid >= kVmids) [[unlikely]] return false;
  gc_.write(r_.context0_base_lo + 8 * vmid, lo32(pde));
  gc_.write(r_.context0_base_hi + 8 * vmid, hi32(pde));
  return true;
}

bool AmdNavi1xHub::set_ih_pasid(uint32_t vmid, uint16_t pasid) {
  if (vmid >= kVmids) [[unlikely]] return false;
  gc_.write(r_.ih_vmid_lut + 4 * vmid, pasid);
  return true;
}

void AmdNavi1xHub::read_and_ack_fault(VmFault* fault) {
  driver::IRegisterSpace& space = gc_.space();
  uint32_t status = space.read32(r_.fault_status);
  if (hub_ == Hub::kGfx) status = space.read32(r_.fault_status);   // the first read of the GFXHUB of GC 10.1 is stale
  // Acknowledge: bit 0 (CLEAR_PROTECTION_FAULT_STATUS_ADDR) by read, OR 1, write. Direct, without the RMW lock: this runs in the
  // interrupt routine, and the only other writer of the register (set_fault_defaults) runs during bring-up.
  space.write32(r_.fault_cntl, space.read32(r_.fault_cntl) | 1u);
  decode_fault_status(status, fault);
}

// --- ring packets ---------------------------------------------------------------------------------------------------------------------

uint32_t vm_flush_words(RingKind kind, Hub hub, const CpFirmware& firmware) {
  uint32_t words = 2 * 5 + write_then_wait_words(firmware);   // two WRITE_DATA, write-then-wait
  if (hub == Hub::kMm) words += 7 + 5;                          // semaphore wait, semaphore release
  if (kind == RingKind::kGfx) words += 2;                       // PFP_SYNC_ME
  return words;
}

void emit_vm_flush(amd_core::AmdCorePm4Writer& w, RingKind kind, Hub hub, const CpFirmware& firmware, uint32_t engine, uint32_t vmid, uint64_t pde,
                   uint32_t flush_type) {
  if (engine >= kRingEngines || vmid >= kVmids || flush_type > 7) [[unlikely]] {
    w.refuse();
    return;
  }
  const HubRegisters& r = hub_registers(hub);
  const uint32_t sem = (r.eng0_sem + 4 * engine) / 4, req = (r.eng0_req + 4 * engine) / 4, ack = (r.eng0_ack + 4 * engine) / 4;
  const amd_core::CpEngine cp = kind == RingKind::kGfx ? amd_core::CpEngine::kPfp : amd_core::CpEngine::kMe;
  // 1. MMHUB: wait on (and so take) the engine's semaphore.
  if (hub == Hub::kMm) w.wait_register(sem, 1, 1, amd_core::WaitFunction::kEqual, kSemaphoreWaitInterval, cp);
  // 2. The context base of the VMID.
  emit_register_write(w, kind, (r.context0_base_lo + 8 * vmid) / 4, lo32(pde));
  emit_register_write(w, kind, (r.context0_base_hi + 8 * vmid) / 4, hi32(pde));
  // 3. Request, then wait for the VMID's acknowledge bit.
  emit_write_then_wait(w, kind, firmware, req, ack, invalidate_request(vmid, flush_type), 1u << vmid);
  // 4. MMHUB: release the semaphore.
  if (hub == Hub::kMm) emit_register_write(w, kind, sem, 0);
  // 5. Graphics: keep the pre-fetcher from running ahead with stale translations.
  if (kind == RingKind::kGfx) w.pfp_sync_me();
}

uint32_t hdp_flush_ring_bit(RingKind kind, uint32_t pipe) {
  switch (kind) {
    case RingKind::kGfx:
      return pipe < 2 ? reg::nbio::kBifBxPfGpuHdpFlushReq_Cp0.mask() << pipe : 0;
    case RingKind::kCompute:
      return pipe < 4 ? reg::nbio::kBifBxPfGpuHdpFlushReq_Cp2.mask() << pipe : 0;
    case RingKind::kKiq:
      return reg::nbio::kBifBxPfGpuHdpFlushReq_Cp9.mask();
  }
  return 0;
}

void emit_hdp_flush(amd_core::AmdCorePm4Writer& w, RingKind kind, uint32_t pipe) {
  const uint32_t bit = hdp_flush_ring_bit(kind, pipe);
  if (bit == 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const amd_core::CpEngine cp = kind == RingKind::kGfx ? amd_core::CpEngine::kPfp : amd_core::CpEngine::kMe;
  w.write_then_wait(reg::nbio::kBifBxPfGpuHdpFlushReq / 4, reg::nbio::kBifBxPfGpuHdpFlushDone / 4, bit, bit, kWaitInterval, cp);
}

// --- AmdNavi1xEngineMap ---------------------------------------------------------------------------------------------------------------

bool AmdNavi1xEngineMap::take(Hub hub, uint32_t* engine) {
  uint32_t& used = used_[hub == Hub::kGfx ? 0 : 1];
  const uint32_t free = ~used & ((1u << kRingEngines) - 1);
  if (free == 0) [[unlikely]] return false;
  *engine = static_cast<uint32_t>(__builtin_ctz(free));
  used |= 1u << *engine;
  return true;
}

void AmdNavi1xEngineMap::give_back(Hub hub, uint32_t engine) {
  if (engine < kRingEngines) used_[hub == Hub::kGfx ? 0 : 1] &= ~(1u << engine);
}

// --- AmdNavi1xGmc ---------------------------------------------------------------------------------------------------------------------

GmcStatus AmdNavi1xGmc::enable(const GmcSetup& setup) {
  virtual_function_ = setup.gfx.virtual_function;
  GmcStatus status = gfx_.init(setup.gfx);
  if (status == GmcStatus::kOk) status = mm_.init(setup.mm);
  if (status != GmcStatus::kOk) [[unlikely]] {
    gfx_.disable(setup.gfx.virtual_function);
    return status;
  }
  // HDP init, then a flush.
  (void)gc_.update(reg::hdp::kHdpMiscCntl, reg::hdp::kHdpMiscCntl_FlushInvalidateCache.mask(),
                   reg::hdp::kHdpMiscCntl_FlushInvalidateCache.mask());
  hdp_flush();
  gfx_.set_fault_defaults(setup.fault_redirect);
  mm_.set_fault_defaults(setup.fault_redirect);
  // The VMID 0 flush of both hubs: the KIQ and the SDMA ring are not up yet, so this is the direct path.
  status = gfx_.flush_direct(0);
  if (status == GmcStatus::kOk) status = mm_.flush_direct(0);
  if (status != GmcStatus::kOk) [[unlikely]] {
    mm_.disable(setup.mm.virtual_function);
    gfx_.disable(setup.gfx.virtual_function);
    return status;
  }
  enabled_ = true;
  return GmcStatus::kOk;
}

void AmdNavi1xGmc::disable() {
  gfx_.disable(virtual_function_);
  mm_.disable(virtual_function_);
  enabled_ = false;
}

void AmdNavi1xGmc::hdp_flush() {
  if (virtual_function_) {
    gc_.write(reg::nbio::kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl, 0);
  } else {
    gc_.write(kHdpFlushHole, 0);
  }
}

void AmdNavi1xGmc::hdp_invalidate() {
  gc_.write(reg::hdp::kHdpReadCacheInvalidate, 1);
  (void)gc_.read(reg::hdp::kHdpReadCacheInvalidate);
}

GmcStatus AmdNavi1xGmc::flush_tlb(Hub hub, uint32_t vmid, uint32_t flush_type, bool can_sleep) {
  if (vmid >= kVmids || flush_type > 7) [[unlikely]] return GmcStatus::kBadArgument;
  // The GC 10.1 SDMA workaround: a GART flush on the GFXHUB runs on the SDMA kernel ring once that ring is up.
  if (hub == Hub::kGfx && vmid == 0 && sdma_ != nullptr && sdma_->gart_flush_ready()) {
    return sdma_->flush_gart() ? GmcStatus::kOk : GmcStatus::kSdmaFailed;
  }
  if (kiq_ != nullptr && kiq_ring_ != nullptr && kiq_ring_->ready()) {
    const HubRegisters& r = hub_registers(hub);
    const uint32_t req = (r.eng0_req + 4 * kKernelEngine) / 4, ack = (r.eng0_ack + 4 * kKernelEngine) / 4;
    const KiqStatus status = kiq_->write_then_wait(req, ack, invalidate_request(vmid, flush_type), 1u << vmid, can_sleep);
    return status == KiqStatus::kOk ? GmcStatus::kOk : GmcStatus::kKiqFailed;
  }
  return this->hub(hub).flush_direct(vmid, flush_type);
}

bool AmdNavi1xGmc::map_pasid(uint32_t vmid, uint16_t pasid) {
  if (vmid == 0 || vmid >= kVmids) [[unlikely]] return false;
  (void)gfx_.set_ih_pasid(vmid, pasid);
  (void)mm_.set_ih_pasid(vmid, pasid);
  const uint32_t entry = pasid == 0 ? 0 : reg::athub::kAtcVmid0PasidMapping_Valid.mask() | reg::athub::kAtcVmid0PasidMapping_Pasid.place(pasid);
  gc_.write(reg::athub::kAtcVmid0PasidMapping + 4 * vmid, entry);
  return true;
}

GmcStatus AmdNavi1xGmc::flush_pasid(uint16_t pasid, bool all_hubs, uint32_t flush_type) {
  if (pasid == 0 || flush_type > 7) [[unlikely]] return GmcStatus::kBadArgument;
  for (uint32_t vmid = 1; vmid < kVmids; ++vmid) {
    const uint32_t entry = gc_.read(reg::athub::kAtcVmid0PasidMapping + 4 * vmid);
    if (entry == kAllOnes) [[unlikely]] return GmcStatus::kDeviceLost;
    const bool match = reg::athub::kAtcVmid0PasidMapping_Valid.take(entry) != 0 && reg::athub::kAtcVmid0PasidMapping_Pasid.take(entry) == pasid;
    if (!match) continue;
    GmcStatus status = flush_tlb(Hub::kGfx, vmid, flush_type);
    if (status == GmcStatus::kOk && all_hubs) status = flush_tlb(Hub::kMm, vmid, flush_type);
    if (status != GmcStatus::kOk) [[unlikely]] return status;
  }
  return GmcStatus::kOk;
}

bool AmdNavi1xGmc::handle_fault(const amd_core::IvEntry& iv, VmFault* fault) {
  if (!decode_fault_iv(iv, fault)) return false;
  hub(fault->hub).read_and_ack_fault(fault);
  return true;
}

}  // namespace hardware::amd_navi1x
