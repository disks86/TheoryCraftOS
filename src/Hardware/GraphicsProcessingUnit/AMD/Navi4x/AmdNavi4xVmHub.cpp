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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVmHub.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }

// The hub code uses the GFXHUB field constants for both hubs: the two layouts must agree on every field it touches.
static_assert(same(reg::kGcmcVmMxL1TlbCntl_EnableL1Tlb, reg::kMmmcVmMxL1TlbCntl_EnableL1Tlb) &&
                  same(reg::kGcmcVmMxL1TlbCntl_SystemAccessMode, reg::kMmmcVmMxL1TlbCntl_SystemAccessMode) &&
                  same(reg::kGcmcVmMxL1TlbCntl_SystemApertureUnmappedAccess, reg::kMmmcVmMxL1TlbCntl_SystemApertureUnmappedAccess) &&
                  same(reg::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel, reg::kMmmcVmMxL1TlbCntl_EnableAdvancedDriverModel) &&
                  same(reg::kGcmcVmMxL1TlbCntl_EcoBits, reg::kMmmcVmMxL1TlbCntl_EcoBits) &&
                  same(reg::kGcmcVmMxL1TlbCntl_Mtype, reg::kMmmcVmMxL1TlbCntl_Mtype),
              "L1 TLB fields");
static_assert(same(reg::kGcvmL2Cntl_EnableL2Cache, reg::kMmvmL2Cntl_EnableL2Cache) &&
                  same(reg::kGcvmL2Cntl_EnableL2FragmentProcessing, reg::kMmvmL2Cntl_EnableL2FragmentProcessing) &&
                  same(reg::kGcvmL2Cntl_EnableDefaultPageOutToSystemMemory, reg::kMmvmL2Cntl_EnableDefaultPageOutToSystemMemory) &&
                  same(reg::kGcvmL2Cntl_L2Pde0CacheTagGenerationMode, reg::kMmvmL2Cntl_L2Pde0CacheTagGenerationMode) &&
                  same(reg::kGcvmL2Cntl_PdeFaultClassification, reg::kMmvmL2Cntl_PdeFaultClassification) &&
                  same(reg::kGcvmL2Cntl_Context1IdentityAccessMode, reg::kMmvmL2Cntl_Context1IdentityAccessMode) &&
                  same(reg::kGcvmL2Cntl_IdentityModeFragmentSize, reg::kMmvmL2Cntl_IdentityModeFragmentSize) &&
                  same(reg::kGcvmL2Cntl2_InvalidateAllL1Tlbs, reg::kMmvmL2Cntl2_InvalidateAllL1Tlbs) &&
                  same(reg::kGcvmL2Cntl2_InvalidateL2Cache, reg::kMmvmL2Cntl2_InvalidateL2Cache) &&
                  same(reg::kGcvmL2Cntl3_BankSelect, reg::kMmvmL2Cntl3_BankSelect) &&
                  same(reg::kGcvmL2Cntl3_L2CacheBigkFragmentSize, reg::kMmvmL2Cntl3_L2CacheBigkFragmentSize) &&
                  same(reg::kGcvmL2Cntl4_VmcTapPdeRequestPhysical, reg::kMmvmL2Cntl4_VmcTapPdeRequestPhysical) &&
                  same(reg::kGcvmL2Cntl4_VmcTapPteRequestPhysical, reg::kMmvmL2Cntl4_VmcTapPteRequestPhysical) &&
                  same(reg::kGcvmL2Cntl5_L2CacheSmallkFragmentSize, reg::kMmvmL2Cntl5_L2CacheSmallkFragmentSize),
              "L2 fields");
static_assert(same(reg::kGcvmContext1Cntl_EnableContext, reg::kMmvmContext1Cntl_EnableContext) &&
                  same(reg::kGcvmContext1Cntl_PageTableDepth, reg::kMmvmContext1Cntl_PageTableDepth) &&
                  same(reg::kGcvmContext1Cntl_PageTableBlockSize, reg::kMmvmContext1Cntl_PageTableBlockSize) &&
                  same(reg::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, reg::kMmvmContext1Cntl_RetryPermissionOrInvalidPageFault) &&
                  same(reg::kGcvmContext1Cntl_RangeProtectionFaultEnableDefault, reg::kMmvmContext1Cntl_RangeProtectionFaultEnableDefault) &&
                  same(reg::kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault, reg::kMmvmContext1Cntl_ExecuteProtectionFaultEnableDefault) &&
                  same(reg::kGcvmContext1Cntl_EnableContext, reg::kGcvmContext0Cntl_EnableContext) &&
                  same(reg::kGcvmContext1Cntl_PageTableDepth, reg::kGcvmContext0Cntl_PageTableDepth) &&
                  same(reg::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, reg::kGcvmContext0Cntl_RetryPermissionOrInvalidPageFault),
              "context fields");
static_assert(same(reg::kGcvmL2ProtectionFaultCntl_ClearProtectionFaultStatusAddr, reg::kMmvmL2ProtectionFaultCntl_ClearProtectionFaultStatusAddr) &&
                  same(reg::kGcvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault, reg::kMmvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault) &&
                  same(reg::kGcvmL2ProtectionFaultCntl_CrashOnNoRetryFault, reg::kMmvmL2ProtectionFaultCntl_CrashOnNoRetryFault) &&
                  same(reg::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault, reg::kMmvmL2ProtectionFaultCntl_CrashOnRetryFault) &&
                  same(reg::kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry, reg::kMmvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry) &&
                  same(reg::kGcvmL2ProtectionFaultStatusLo32_Cid, reg::kMmvmL2ProtectionFaultStatusLo32_Cid) &&
                  same(reg::kGcvmL2ProtectionFaultStatusLo32_Rw, reg::kMmvmL2ProtectionFaultStatusLo32_Rw) &&
                  same(reg::kGcvmL2ProtectionFaultStatusLo32_Vmid, reg::kMmvmL2ProtectionFaultStatusLo32_Vmid) &&
                  same(reg::kGcvmInvalidateEng0Req_PerVmidInvalidateReq, reg::kMmvmInvalidateEng0Req_PerVmidInvalidateReq) &&
                  same(reg::kGcvmInvalidateEng0Req_FlushType, reg::kMmvmInvalidateEng0Req_FlushType) &&
                  same(reg::kGcvmInvalidateEng0Req_InvalidateL1Ptes, reg::kMmvmInvalidateEng0Req_InvalidateL1Ptes),
              "fault and invalidation fields");

constexpr HubRegisters kGfxhub = {
    reg::kGcmcVmFbLocationBase, reg::kGcmcVmFbOffset,
    reg::kGcmcVmAgpBase, reg::kGcmcVmAgpBot, reg::kGcmcVmAgpTop, reg::kGcmcVmSystemApertureLowAddr, reg::kGcmcVmSystemApertureHighAddr,
    reg::kGcmcVmSystemApertureDefaultAddrLsb, reg::kGcmcVmSystemApertureDefaultAddrMsb,
    reg::kGcmcVmMxL1TlbCntl, reg::kGcvmL2Cntl, reg::kGcvmL2Cntl2, reg::kGcvmL2Cntl3, reg::kGcvmL2Cntl4, reg::kGcvmL2Cntl5,
    reg::kGcvmL2ProtectionFaultCntl, reg::kGcvmL2ProtectionFaultCntl2, reg::kGcvmL2ProtectionFaultStatusLo32,
    reg::kGcvmL2ProtectionFaultDefaultAddrLo32, reg::kGcvmL2ProtectionFaultDefaultAddrHi32,
    reg::kGcvmL2Context1IdentityApertureLowAddrLo32, reg::kGcvmL2Context1IdentityApertureLowAddrHi32,
    reg::kGcvmL2Context1IdentityApertureHighAddrLo32, reg::kGcvmL2Context1IdentityApertureHighAddrHi32,
    reg::kGcvmL2ContextIdentityPhysicalOffsetLo32, reg::kGcvmL2ContextIdentityPhysicalOffsetHi32,
    reg::kGcvmContext0Cntl, reg::kGcvmContext1Cntl,
    reg::kGcvmContext0PageTableBaseAddrLo32, reg::kGcvmContext0PageTableBaseAddrHi32, reg::kGcvmContext1PageTableBaseAddrLo32,
    reg::kGcvmContext0PageTableStartAddrLo32, reg::kGcvmContext0PageTableStartAddrHi32, reg::kGcvmContext1PageTableStartAddrLo32,
    reg::kGcvmContext0PageTableEndAddrLo32, reg::kGcvmContext0PageTableEndAddrHi32, reg::kGcvmContext1PageTableEndAddrLo32,
    reg::kGcvmInvalidateEng0Sem, reg::kGcvmInvalidateEng0Req, reg::kGcvmInvalidateEng1Req, reg::kGcvmInvalidateEng0Ack,
    reg::kGcvmInvalidateEng0AddrRangeLo32, reg::kGcvmInvalidateEng0AddrRangeHi32, reg::kGcvmInvalidateEng1AddrRangeLo32,
    0x80120007u, false, reg::Reg{reg::Block::kGc, 0, 0},
};
constexpr HubRegisters kMmhub = {
    reg::kMmmcVmFbLocationBase, reg::kMmmcVmFbOffset,
    reg::kMmmcVmAgpBase, reg::kMmmcVmAgpBot, reg::kMmmcVmAgpTop, reg::kMmmcVmSystemApertureLowAddr, reg::kMmmcVmSystemApertureHighAddr,
    reg::kMmmcVmSystemApertureDefaultAddrLsb, reg::kMmmcVmSystemApertureDefaultAddrMsb,
    reg::kMmmcVmMxL1TlbCntl, reg::kMmvmL2Cntl, reg::kMmvmL2Cntl2, reg::kMmvmL2Cntl3, reg::kMmvmL2Cntl4, reg::kMmvmL2Cntl5,
    reg::kMmvmL2ProtectionFaultCntl, reg::kMmvmL2ProtectionFaultCntl2, reg::kMmvmL2ProtectionFaultStatusLo32,
    reg::kMmvmL2ProtectionFaultDefaultAddrLo32, reg::kMmvmL2ProtectionFaultDefaultAddrHi32,
    reg::kMmvmL2Context1IdentityApertureLowAddrLo32, reg::kMmvmL2Context1IdentityApertureLowAddrHi32,
    reg::kMmvmL2Context1IdentityApertureHighAddrLo32, reg::kMmvmL2Context1IdentityApertureHighAddrHi32,
    reg::kMmvmL2ContextIdentityPhysicalOffsetLo32, reg::kMmvmL2ContextIdentityPhysicalOffsetHi32,
    reg::kMmvmContext0Cntl, reg::kMmvmContext1Cntl,
    reg::kMmvmContext0PageTableBaseAddrLo32, reg::kMmvmContext0PageTableBaseAddrHi32, reg::kMmvmContext1PageTableBaseAddrLo32,
    reg::kMmvmContext0PageTableStartAddrLo32, reg::kMmvmContext0PageTableStartAddrHi32, reg::kMmvmContext1PageTableStartAddrLo32,
    reg::kMmvmContext0PageTableEndAddrLo32, reg::kMmvmContext0PageTableEndAddrHi32, reg::kMmvmContext1PageTableEndAddrLo32,
    reg::kMmvmInvalidateEng0Sem, reg::kMmvmInvalidateEng0Req, reg::kMmvmInvalidateEng1Req, reg::kMmvmInvalidateEng0Ack,
    reg::kMmvmInvalidateEng0AddrRangeLo32, reg::kMmvmInvalidateEng0AddrRangeHi32, reg::kMmvmInvalidateEng1AddrRangeLo32,
    0x80100007u, true, reg::kMmvmL2BankSelectReservedCid2,
};

reg::Reg derived(reg::Reg first, uint32_t stride, uint32_t n) { return reg::Reg{first.block, first.segment, first.index + stride * n}; }

struct Placed {
  uint32_t mask = 0, value = 0;
  Placed& set(reg::Field field, uint32_t v) {
    mask |= field.mask();
    value = (value & ~field.mask()) | field.place(v);
    return *this;
  }
};

struct ClientName {
  uint8_t id;
  const char* name;
};
constexpr ClientName kGfxClients[] = {{0, "CB"},   {1, "DB"},           {2, "GE1"},          {3, "GE2"},          {4, "CPF"},
                                      {5, "CPC"},  {6, "CPG"},          {7, "RLC"},          {8, "TCP"},          {9, "SQC (instructions)"},
                                      {10, "SQC (data)"}, {11, "SQG/PC/SC"}, {13, "SDMA0"}, {14, "SDMA1"},        {15, "GCR"},
                                      {18, "WGS"}, {19, "DSM"},         {20, "PA"}};
constexpr ClientName kMmReadClients[] = {{0, "VMC"},   {4, "DCEDMC"}, {6, "MP0"},   {7, "MP1"},  {8, "MPIO"}, {16, "LSDMA"},
                                         {17, "JPEG"}, {19, "VCNU"},  {22, "VSCH"}, {23, "HDP"}, {55, "VCNRD"}};
constexpr ClientName kMmWriteClients[] = {{3, "DCEDWB"},   {4, "DCEDMC"}, {6, "MP0"},     {7, "MP1"},   {8, "MPIO"},  {10, "DBGU0"},
                                          {11, "DBGU1"},   {12, "DBGUNBIO"}, {14, "XDP"}, {15, "OSSSYS"}, {16, "LSDMA"}, {17, "JPEG"},
                                          {18, "VCNWR"},   {19, "VCNU"},  {22, "VSCH"},   {23, "HDP"}};

template <uint64_t N>
const char* find_client(const ClientName (&table)[N], uint32_t cid) {
  for (const ClientName& c : table) {
    if (c.id == cid) return c.name;
  }
  return nullptr;
}

}  // namespace

const HubRegisters& hub_registers(Hub hub) { return hub == Hub::kGfx ? kGfxhub : kMmhub; }

reg::Reg context_register(reg::Reg context0, reg::Reg context0_of_kind, reg::Reg context1_of_kind, uint32_t vmid) {
  return derived(context0, context1_of_kind.index - context0_of_kind.index, vmid);
}

reg::Reg engine_register(const HubRegisters& h, reg::Reg engine0, uint32_t engine) {
  // The address range registers come in pairs (LO32, HI32); the other engine registers have one register per engine.
  const bool range = engine0.index == h.inv_range_lo0.index || engine0.index == h.inv_range_hi0.index;
  const uint32_t stride = range ? h.inv_range_lo1.index - h.inv_range_lo0.index : h.inv_req1.index - h.inv_req0.index;
  return derived(engine0, stride, engine);
}

const char* hub_status_name(HubStatus status) {
  switch (status) {
    case HubStatus::kOk: return "ok";
    case HubStatus::kBadConfig: return "bad hub configuration";
    case HubStatus::kSemaphoreTimeout: return "invalidation semaphore time-out";
    case HubStatus::kAckTimeout: return "invalidation acknowledge time-out";
    case HubStatus::kDeviceLost: return "device lost";
    case HubStatus::kPoweredOff: return "graphics core powered off";
    case HubStatus::kBadVmid: return "bad VMID";
    case HubStatus::kFirmware: return "the MES refused the flush";
    case HubStatus::kGfxOffBusy: return "GFXOFF could not be disallowed";
  }
  return "unknown";
}

const char* hub_client_name(Hub hub, uint32_t cid, bool write) {
  if (hub == Hub::kGfx) return find_client(kGfxClients, cid);
  return write ? find_client(kMmWriteClients, cid) : find_client(kMmReadClients, cid);
}

HubFault decode_hub_fault(Hub hub, uint32_t raw) {
  HubFault f;
  f.raw = raw;
  f.more_faults = reg::kGcvmL2ProtectionFaultStatusLo32_MoreFaults.take(raw) != 0;
  f.walker_error = static_cast<uint8_t>(reg::kGcvmL2ProtectionFaultStatusLo32_WalkerError.take(raw));
  f.permission_faults = static_cast<uint8_t>(reg::kGcvmL2ProtectionFaultStatusLo32_PermissionFaults.take(raw));
  f.mapping_error = reg::kGcvmL2ProtectionFaultStatusLo32_MappingError.take(raw) != 0;
  f.cid = static_cast<uint16_t>(reg::kGcvmL2ProtectionFaultStatusLo32_Cid.take(raw));
  f.write = reg::kGcvmL2ProtectionFaultStatusLo32_Rw.take(raw) != 0;
  f.vmid = static_cast<uint8_t>(reg::kGcvmL2ProtectionFaultStatusLo32_Vmid.take(raw));
  f.client = hub_client_name(hub, f.cid, f.write);
  return f;
}

// --- AmdNavi4xVmHub -----------------------------------------------------------------------------------------------------------------------

HubStatus AmdNavi4xVmHub::init(const HubConfig& c) {
  const HubRegisters& h = r_;
  const bool bad = c.vram_end < c.vram_start || c.gart_end < c.gart_start || (c.gart_table & 0xFFF) != 0 || (c.gart_start & 0xFFF) != 0 ||
                   c.max_pfn == 0 || c.page_table_depth > 3;
  if (bad) [[unlikely]] return HubStatus::kBadConfig;
  const reg::Reg required[] = {h.agp_base, h.l1_tlb_cntl, h.l2_cntl, h.fault_cntl, h.context0_cntl, h.context0_base_lo,
                               h.inv_range_lo0};
  for (const reg::Reg r : required) {
    if (!mmio_.has(r)) [[unlikely]] return HubStatus::kBadConfig;
  }
  AmdNavi4xMmio& m = mmio_;
  // 1. Context 0: the GART.
  const uint64_t pde = c.gart_table | 1;
  m.write(h.context0_base_lo, lo32(pde));
  m.write(h.context0_base_hi, hi32(pde));
  m.write(h.context0_start_lo, lo32(c.gart_start >> 12));
  m.write(h.context0_start_hi, lo32(c.gart_start >> 44));
  m.write(h.context0_end_lo, lo32(c.gart_end >> 12));
  m.write(h.context0_end_hi, lo32(c.gart_end >> 44));
  // 2. System aperture and the fault default page.
  m.write(h.agp_base, 0);
  m.write(h.agp_bot, lo32(c.agp_start >> 24));
  m.write(h.agp_top, lo32(c.agp_end >> 24));
  const uint64_t low = c.vram_start < c.agp_start ? c.vram_start : c.agp_start;
  const uint64_t high = c.vram_end > c.agp_end ? c.vram_end : c.agp_end;
  m.write(h.aperture_low, lo32(low >> 18));
  m.write(h.aperture_high, lo32(high >> 18));
  m.write(h.default_lsb, lo32(c.scratch_page >> 12));
  m.write(h.default_msb, lo32(c.scratch_page >> 44));
  m.write(h.fault_default_lo, lo32(c.dummy_page >> 12));
  m.write(h.fault_default_hi, lo32(c.dummy_page >> 44));
  Placed cntl2;
  cntl2.set(reg::kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry, 1);
  if (hub_ == Hub::kGfx) cntl2.set(reg::kGcvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt, 1);
  (void)m.update(h.fault_cntl2, cntl2.mask, cntl2.value);
  // 3. L1 TLB.
  Placed l1;
  l1.set(reg::kGcmcVmMxL1TlbCntl_EnableL1Tlb, 1)
      .set(reg::kGcmcVmMxL1TlbCntl_SystemAccessMode, kL1TlbSystemAccessMode)
      .set(reg::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel, 1)
      .set(reg::kGcmcVmMxL1TlbCntl_SystemApertureUnmappedAccess, 0)
      .set(reg::kGcmcVmMxL1TlbCntl_EcoBits, 0)
      .set(reg::kGcmcVmMxL1TlbCntl_Mtype, kMtypeUncached);
  (void)m.update(h.l1_tlb_cntl, l1.mask, l1.value);
  // 4. L2 cache.
  Placed l2;
  l2.set(reg::kGcvmL2Cntl_EnableL2Cache, 1)
      .set(reg::kGcvmL2Cntl_EnableL2FragmentProcessing, 0)
      .set(reg::kGcvmL2Cntl_EnableDefaultPageOutToSystemMemory, 1)
      .set(reg::kGcvmL2Cntl_L2Pde0CacheTagGenerationMode, 0)
      .set(reg::kGcvmL2Cntl_PdeFaultClassification, 0)
      .set(reg::kGcvmL2Cntl_Context1IdentityAccessMode, 1)
      .set(reg::kGcvmL2Cntl_IdentityModeFragmentSize, 0);
  (void)m.update(h.l2_cntl, l2.mask, l2.value);
  Placed l2b;
  l2b.set(reg::kGcvmL2Cntl2_InvalidateAllL1Tlbs, 1).set(reg::kGcvmL2Cntl2_InvalidateL2Cache, 1);
  (void)m.update(h.l2_cntl2, l2b.mask, l2b.value);
  Placed l3;
  l3.value = h.l2_cntl3_default;
  l3.set(reg::kGcvmL2Cntl3_BankSelect, c.bank_select).set(reg::kGcvmL2Cntl3_L2CacheBigkFragmentSize, c.bigk_fragment_size);
  m.write(h.l2_cntl3, l3.value);
  Placed l4;
  l4.value = kL2Cntl4Default;
  l4.set(reg::kGcvmL2Cntl4_VmcTapPdeRequestPhysical, 0).set(reg::kGcvmL2Cntl4_VmcTapPteRequestPhysical, 0);
  m.write(h.l2_cntl4, l4.value);
  Placed l5;
  l5.value = kL2Cntl5Default;
  l5.set(reg::kGcvmL2Cntl5_L2CacheSmallkFragmentSize, 0);
  m.write(h.l2_cntl5, l5.value);
  // 5. Context 0 control.
  Placed c0;
  c0.set(reg::kGcvmContext1Cntl_EnableContext, 1)
      .set(reg::kGcvmContext1Cntl_PageTableDepth, 0)
      .set(reg::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, 0);
  (void)m.update(h.context0_cntl, c0.mask, c0.value);
  // 6. The identity aperture off.
  m.write(h.identity_low_lo, 0xFFFFFFFFu);
  m.write(h.identity_low_hi, 0xF);
  m.write(h.identity_high_lo, 0);
  m.write(h.identity_high_hi, 0);
  m.write(h.identity_offset_lo, 0);
  m.write(h.identity_offset_hi, 0);
  // 7. Contexts 1 to 15.
  Placed cn;
  cn.set(reg::kGcvmContext1Cntl_EnableContext, 1)
      .set(reg::kGcvmContext1Cntl_PageTableDepth, c.page_table_depth)
      .set(reg::kGcvmContext1Cntl_PageTableBlockSize, c.page_table_block_size)
      .set(reg::kGcvmContext1Cntl_RangeProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_DummyPageProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_Pde0ProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_ValidProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_ReadProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_WriteProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault, 1)
      .set(reg::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, c.retry_faults ? 1 : 0);
  const uint64_t last_pfn = c.max_pfn - 1;
  for (uint32_t n = 1; n < kHubVmids; ++n) {
    (void)m.update(context_register(h.context0_cntl, h.context0_cntl, h.context1_cntl, n), cn.mask, cn.value);
    m.write(context_register(h.context0_start_lo, h.context0_start_lo, h.context1_start_lo, n), 0);
    m.write(context_register(h.context0_start_hi, h.context0_start_lo, h.context1_start_lo, n), 0);
    m.write(context_register(h.context0_end_lo, h.context0_end_lo, h.context1_end_lo, n), lo32(last_pfn));
    m.write(context_register(h.context0_end_hi, h.context0_end_lo, h.context1_end_lo, n), hi32(last_pfn));
  }
  // 8. Every invalidation engine covers the whole space.
  for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
    m.write(engine_register(h, h.inv_range_lo0, e), kRangeLoAll);
    m.write(engine_register(h, h.inv_range_hi0, e), kRangeHiAll);
  }
  // 9. Fault defaults.
  if (hub_ == Hub::kGfx) (void)m.update(reg::kCpDebug, reg::kCpDebug_CpgUtcl1ErrorHaltDisable.mask(), reg::kCpDebug_CpgUtcl1ErrorHaltDisable.place(1));
  const uint32_t on = c.stop_on_faults ? 1 : 0;
  Placed fc;
  fc.set(reg::kGcvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_Pde0ProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_Pde1ProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_Pde2ProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_TranslateFurtherProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_NackProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_DummyPageProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_ValidProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_ReadProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_WriteProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault, on)
      .set(reg::kGcvmL2ProtectionFaultCntl_CrashOnNoRetryFault, on ^ 1)
      .set(reg::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault, on ^ 1);
  (void)m.update(h.fault_cntl, fc.mask, fc.value);
  return HubStatus::kOk;
}

void AmdNavi4xVmHub::disable() {
  const HubRegisters& h = r_;
  for (uint32_t n = 0; n < kHubVmids; ++n) mmio_.write(context_register(h.context0_cntl, h.context0_cntl, h.context1_cntl, n), 0);
  (void)mmio_.update(h.l1_tlb_cntl, reg::kGcmcVmMxL1TlbCntl_EnableL1Tlb.mask() | reg::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel.mask(), 0);
  (void)mmio_.update(h.l2_cntl, reg::kGcvmL2Cntl_EnableL2Cache.mask(), 0);
  mmio_.write(h.l2_cntl3, 0);
}

bool AmdNavi4xVmHub::set_page_directory(uint32_t vmid, uint64_t address) {
  if (vmid >= kHubVmids || (address & 0xFFF) != 0) [[unlikely]] return false;
  const HubRegisters& h = r_;
  const uint64_t pde = address | 1;
  mmio_.write(context_register(h.context0_base_lo, h.context0_base_lo, h.context1_base_lo, vmid), lo32(pde));
  mmio_.write(context_register(h.context0_base_hi, h.context0_base_lo, h.context1_base_lo, vmid), hi32(pde));
  return true;
}

HubFault AmdNavi4xVmHub::read_and_clear_fault() {
  uint32_t raw = mmio_.read(r_.fault_status);
  if (hub_ == Hub::kGfx) raw = mmio_.read(r_.fault_status);   // the first GFXHUB read is not the valid one
  const reg::Field clear = reg::kGcvmL2ProtectionFaultCntl_ClearProtectionFaultStatusAddr;
  (void)mmio_.update(r_.fault_cntl, clear.mask(), clear.place(1));
  return decode_hub_fault(hub_, raw);
}

// --- AmdNavi4xTlb ---------------------------------------------------------------------------------------------------------------------------

uint32_t invalidate_request(uint32_t vmid, FlushType type) {
  return reg::kGcvmInvalidateEng0Req_PerVmidInvalidateReq.place(1u << (vmid & 15)) |
         reg::kGcvmInvalidateEng0Req_FlushType.place(static_cast<uint32_t>(type)) | reg::kGcvmInvalidateEng0Req_InvalidateL2Ptes.place(1) |
         reg::kGcvmInvalidateEng0Req_InvalidateL2Pde0.place(1) | reg::kGcvmInvalidateEng0Req_InvalidateL2Pde1.place(1) |
         reg::kGcvmInvalidateEng0Req_InvalidateL2Pde2.place(1) | reg::kGcvmInvalidateEng0Req_InvalidateL1Ptes.place(1);
}

HubStatus AmdNavi4xTlb::request_locked(AmdNavi4xMmio& m, const HubRegisters& h, Hub hub, uint32_t vmid, FlushType type) {
  const bool mmhub = hub == Hub::kMm;
  const reg::Reg req = engine_register(h, h.inv_req0, kCpuFlushEngine);
  const reg::Reg ack = engine_register(h, h.inv_ack0, kCpuFlushEngine);
  const uint32_t request = invalidate_request(vmid, mmhub ? FlushType::kLegacy : type);
  const uint32_t bit = 1u << vmid;
  if (misc_) {
    // 6.7: REQ written and the ACK bit awaited by the firmware, ordered with the queues it runs.
    amd_core::RingVmFlush flush;
    flush.req_reg = m.word(req);
    flush.ack_reg = m.word(ack);
    flush.request = request;
    flush.vmid = vmid;
    flush.engine = kCpuFlushEngine;
    __atomic_fetch_add(&firmware_flushes_, 1, __ATOMIC_RELAXED);
    if (misc_->flush_vmid(flush) != amd_core::MesStatus::kOk) [[unlikely]] return HubStatus::kFirmware;
    return HubStatus::kOk;
  }
  // 2, 3.
  m.write(req, request);
  uint32_t last = 0;
  if (!m.poll(ack, bit, bit, kDeviceTimeoutUs, &last)) [[unlikely]] return HubStatus::kAckTimeout;
  if (last == 0xFFFFFFFFu) [[unlikely]] return HubStatus::kDeviceLost;
  return HubStatus::kOk;
}

HubStatus AmdNavi4xTlb::flush_locked(Hub hub, uint32_t vmid, FlushType type) {
  if (vmid >= kHubVmids) [[unlikely]] return HubStatus::kBadVmid;
  AmdNavi4xVmHub& target = hub == Hub::kGfx ? gfx_ : mm_;
  AmdNavi4xMmio& m = target.mmio();
  hdp_flush(m, hdp_);
  if (hub == Hub::kGfx && !gfx_powered()) return HubStatus::kPoweredOff;
  // 15.2: a direct access to the graphics core's hub keeps the core on (the firmware route needs no hold: the MES runs the access).
  GfxOffHold hold(hub == Hub::kGfx && !misc_ ? __atomic_load_n(&gfxoff_, __ATOMIC_ACQUIRE) : nullptr);
  if (!hold.ok()) [[unlikely]] return HubStatus::kGfxOffBusy;
  const HubRegisters& h = target.registers();
  const reg::Reg sem = engine_register(h, h.inv_sem0, kCpuFlushEngine);
  const bool mmhub = hub == Hub::kMm;
  const bool semaphore = mmhub && !virtual_function_;
  // 1. A device that fell off the bus reads all-ones, which looks like an acquired semaphore and a set acknowledge bit.
  if (semaphore) {
    uint32_t last = 0;
    if (!m.poll(sem, 1, 1, kDeviceTimeoutUs, &last)) [[unlikely]] return HubStatus::kSemaphoreTimeout;
    if (last == 0xFFFFFFFFu) [[unlikely]] return HubStatus::kDeviceLost;
  }
  const HubStatus result = request_locked(m, h, hub, vmid, type);
  // 4. MMHUB: release the semaphore, then the private cache invalidation (read back so that it has taken effect).
  if (semaphore) m.write(sem, 0);
  if (mmhub && !virtual_function_ && h.has_cid2 && result == HubStatus::kOk) {
    (void)m.update(h.cid2, kPrivateCacheInvalidation, kPrivateCacheInvalidation);
    (void)m.read(h.cid2);
  }
  return result;
}

HubStatus AmdNavi4xTlb::flush(Hub hub, uint32_t vmid, FlushType type) {
  kernel::ScopedMutex guard(lock_);
  return flush_locked(hub, vmid, type);
}

HubStatus AmdNavi4xTlb::flush_all(uint32_t vmid, FlushType type) {
  kernel::ScopedMutex guard(lock_);
  HubStatus gfx = flush_locked(Hub::kGfx, vmid, type);
  if (gfx == HubStatus::kPoweredOff) gfx = HubStatus::kOk;
  const HubStatus mm = flush_locked(Hub::kMm, vmid, type);
  return gfx != HubStatus::kOk ? gfx : mm;
}

HubStatus AmdNavi4xTlb::bind(Hub hub, uint32_t vmid, uint64_t page_directory) {
  kernel::ScopedMutex guard(lock_);
  AmdNavi4xVmHub& target = hub == Hub::kGfx ? gfx_ : mm_;
  if (!target.set_page_directory(vmid, page_directory)) [[unlikely]] return vmid >= kHubVmids ? HubStatus::kBadVmid : HubStatus::kBadConfig;
  return flush_locked(hub, vmid, FlushType::kLegacy);
}

void AmdNavi4xTlb::set_firmware(amd_core::AmdCoreMes* misc, amd_core::AmdCoreMes* pasid) {
  kernel::ScopedMutex guard(lock_);
  misc_ = misc;
  pasid_ = pasid;
}

bool AmdNavi4xTlb::firmware_route() const {
  kernel::ScopedMutex guard(lock_);
  return misc_ != nullptr;
}

bool AmdNavi4xTlb::map_pasid(Hub hub, uint32_t vmid, uint16_t pasid) {
  kernel::ScopedMutex guard(lock_);
  AmdNavi4xMmio& m = (hub == Hub::kGfx ? gfx_ : mm_).mmio();
  if (!set_vmid_pasid(m, hub, vmid, pasid)) [[unlikely]] return false;
  pasids_[hub == Hub::kGfx ? 0 : 1][vmid] = pasid;
  return true;
}

void AmdNavi4xTlb::record_pasid(Hub hub, uint32_t vmid, uint16_t pasid) {
  kernel::ScopedMutex guard(lock_);
  if (vmid < kHubVmids) pasids_[hub == Hub::kGfx ? 0 : 1][vmid] = pasid;
}

uint16_t AmdNavi4xTlb::pasid_of(Hub hub, uint32_t vmid) const {
  kernel::ScopedMutex guard(lock_);
  return vmid < kHubVmids ? pasids_[hub == Hub::kGfx ? 0 : 1][vmid] : 0;
}

HubStatus AmdNavi4xTlb::flush_pasid(uint16_t pasid, bool all_hubs, FlushType type) {
  if (pasid == 0) [[unlikely]] return HubStatus::kBadVmid;
  kernel::ScopedMutex guard(lock_);
  if (pasid_) {
    // INV_TLBS: MES hub_id 0 GFXHUB, 1 MMHUB; inv_sel 0 with the PASID in inv_sel_id (amd_core).
    hdp_flush(gfx_.mmio(), hdp_);
    __atomic_fetch_add(&firmware_flushes_, 1, __ATOMIC_RELAXED);
    if (pasid_->invalidate_tlbs(pasid, static_cast<uint32_t>(type), amd_core::MesHub::kGfx) != amd_core::MesStatus::kOk) [[unlikely]] {
      return HubStatus::kFirmware;
    }
    if (!all_hubs) return HubStatus::kOk;
    __atomic_fetch_add(&firmware_flushes_, 1, __ATOMIC_RELAXED);
    if (pasid_->invalidate_tlbs(pasid, static_cast<uint32_t>(FlushType::kLegacy), amd_core::MesHub::kMm) != amd_core::MesStatus::kOk)
        [[unlikely]] {
      return HubStatus::kFirmware;
    }
    return HubStatus::kOk;
  }
  // The VMIDs that hold the PASID now: a VMID that does not hold it has no entries of that address space cached.
  HubStatus first = HubStatus::kOk;
  for (uint32_t hub_index = 0; hub_index < (all_hubs ? kHubCount : 1u); ++hub_index) {
    const Hub hub = hub_index == 0 ? Hub::kGfx : Hub::kMm;
    for (uint32_t vmid = 1; vmid < kHubVmids; ++vmid) {
      if (pasids_[hub_index][vmid] != pasid) continue;
      HubStatus status = flush_locked(hub, vmid, type);
      if (status == HubStatus::kPoweredOff) status = HubStatus::kOk;   // nothing cached while the core is off
      if (status != HubStatus::kOk && first == HubStatus::kOk) [[unlikely]] first = status;
    }
  }
  return first;
}

// --- clock gating, PASID ----------------------------------------------------------------------------------------------------------------------

void set_mmhub_clock_gating(AmdNavi4xMmio& mmio, bool gate) {
  static_assert(same(reg::kDagb0CntlMisc2_DisableRdretTapChainFgcg, reg::kDagb1CntlMisc2_DisableRdretTapChainFgcg) &&
                    same(reg::kDagb0CntlMisc2_DisableWrretTapChainFgcg, reg::kDagb1CntlMisc2_DisableWrretTapChainFgcg),
                "DAGB0 and DAGB1 share the layout");
  const uint32_t mask = reg::kDagb0CntlMisc2_DisableRdretTapChainFgcg.mask() | reg::kDagb0CntlMisc2_DisableWrretTapChainFgcg.mask();
  const uint32_t value = gate ? 0 : mask;
  mmio.update_if_changed(reg::kDagb0CntlMisc2, mask, value);
  mmio.update_if_changed(reg::kDagb1CntlMisc2, mask, value);
}

void set_athub_clock_gating(AmdNavi4xMmio& mmio, bool gate, bool light_sleep) {
  const uint32_t mask = reg::kAthubMiscCntl_CgEnable.mask() | reg::kAthubMiscCntl_CgMemLsEnable.mask();
  const uint32_t value = reg::kAthubMiscCntl_CgEnable.place(gate ? 1 : 0) | reg::kAthubMiscCntl_CgMemLsEnable.place(light_sleep ? 1 : 0);
  mmio.update_if_changed(reg::kAthubMiscCntl, mask, value);
}

bool set_vmid_pasid(AmdNavi4xMmio& mmio, Hub hub, uint32_t vmid, uint16_t pasid) {
  if (vmid >= kHubVmids || !mmio.has(kIhVmid0Lut)) [[unlikely]] return false;
  mmio.write(derived(hub == Hub::kGfx ? kIhVmid0Lut : kIhVmid0LutMm, 1, vmid), pasid);
  return true;
}

}  // namespace hardware::amd_navi4x
