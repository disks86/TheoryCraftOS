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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanic.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicRegisters.hpp"

namespace hardware::pvr_rogue {
namespace {

using driver::IRegisterSpace;
using driver::ITimeSource;

constexpr uint64_t kResetDelayUs = 3;                          // "at least 32 GPU cycles (the DDK waits 3 us)"
constexpr uint64_t kVirtualisationRegSizePerOs = 0x10000;      // section 4
constexpr uint64_t kPhysicalLimit = 1ull << 40;                // MMU_CBASE_MAPPING.BASE_ADDR holds bits 39:12
constexpr uint64_t kGpuVirtualLimit = 1ull << 40;
constexpr uint64_t kFirmwareHeapBytes = 32ull << 20;           // both RISC-V boot windows cover the 32 MiB firmware heap
constexpr uint32_t kRiscvBootCodeRegion = 3, kRiscvBootDataRegion = 10;
constexpr uint32_t kRiscvResetVector = 0x30000000u, kRiscvNmiVector = 0x30001000u;
constexpr uint32_t kFwMmuContext = 0, kFwInterfaceMmuContext = 7;   // MMU_CONTEXT_MAPPING_FWPRIV and the separate interface context (catalogue step 4)
constexpr uint32_t kMetaCoreRegisterReads = 1000;
constexpr uint64_t kClockAllOn = 0x5555555555555555ull, kClockAllAuto = 0xAAAAAAAAAAAAAAAAull;

// One bit of each SPU's Mercer reset field: the Mercer0 bits are every third bit from 0 (21 SPUs, bits 0..62).
constexpr uint64_t mercer_bits(uint32_t domain) {
  uint64_t bits = 0;
  for (uint32_t spu = 0; spu < 21; ++spu) bits |= uint64_t{1} << (spu * 3 + domain);
  return bits;
}
constexpr uint64_t kMercer0 = mercer_bits(0), kMercer1 = mercer_bits(1), kMercerAll = vreg::kMercerSoftReset_MaskAll;
static_assert(kMercer0 == 0x1249249249249249ull && (kMercer0 | kMercer1) == 0x36DB6DB6DB6DB6DBull && (kMercer0 | kMercer1 | mercer_bits(2)) == kMercerAll);

constexpr uint64_t kJonesAll = vreg::kSoftReset_Pm.bit() | vreg::kSoftReset_Isp.bit() | vreg::kSoftReset_BifTexas.bit() | vreg::kSoftReset_BifJones.bit() |
                               vreg::kSoftReset_Slc.bit() | vreg::kSoftReset_Garten.bit();
constexpr uint64_t kResetExtra = vreg::kSoftReset_Pixel.bit() | vreg::kSoftReset_Vertex.bit() | vreg::kSoftReset_GeoVertex.bit() |
                                 vreg::kSoftReset_GeoShared.bit() | vreg::kSoftReset_Compute.bit() | vreg::kSoftReset_Tdm.bit();
constexpr uint64_t kGarten = vreg::kSoftReset_Garten.bit();
static_assert(kJonesAll == 0x386000000800ull && kResetExtra == 0x80F2ull && (kJonesAll | kResetExtra) == 0x3860000088F2ull);

constexpr uint32_t kAceCtrlValue = static_cast<uint32_t>(
    vreg::kAceCtrl_MmuAwcache.place(vreg::kAceCtrl_MmuAwcache_WriteBackWriteAllocate) |
    vreg::kAceCtrl_MmuArcache.place(vreg::kAceCtrl_MmuArcache_WriteBackReadAllocate) | vreg::kAceCtrl_PmMmuAxcache.place(0xF) |
    vreg::kAceCtrl_CohDomain.place(vreg::kAceCtrl_CohDomain_OuterShareable) | vreg::kAceCtrl_NonCohDomain.place(vreg::kAceCtrl_NonCohDomain_NonShareable));
static_assert(kAceCtrlValue == 0x78FF2u);

// SLC_IDLE without ACE_CONVERTERS, OWDB and FBCDC_ARB (stop step 4): bits 11:0.
constexpr uint32_t kSlcIdleMask = static_cast<uint32_t>(vreg::kSlcIdle_MaskAll & ~(vreg::kSlcIdle_AceConverters.mask() | vreg::kSlcIdle_Owdb.mask() |
                                                                                   vreg::kSlcIdle_FbcdcArb.mask()));
static_assert(kSlcIdleMask == 0xFFFu);
// The outstanding read and write counts of SLC_STATUS1 (buses 0, 1) and SLC_STATUS2 (buses 2, 3): bits 47:0.
constexpr uint64_t kSlcTrafficMask = (uint64_t{1} << 48) - 1;

bool poll32(IRegisterSpace& registers, ITimeSource& time, uint32_t offset, uint32_t mask, uint32_t expected) {
  return registers.poll32(offset, mask, expected, time, kPollTimeoutUs, kPollIntervalUs);
}

void write32_fenced(IRegisterSpace& registers, uint32_t offset, uint32_t value) {
  registers.write32(offset, value);
  (void)registers.read32(offset);
}
void write64_fenced(IRegisterSpace& registers, uint32_t offset, uint64_t value) {
  registers.write64(offset, value);
  (void)registers.read64(offset);
}

// SWIFT_SOFT_RESET is 64 bits wide in the Albiorix layout (three bits per SPU), 32 bits otherwise (step 4).
void write_swift(IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, bool reset) {
  if (info.has(VFeature::AlbiorixTopInfrastructure)) {
    write64_fenced(registers, vreg::kSwiftSoftReset, reset ? vreg::kSwiftSoftReset_MaskAxtIfGt0 : 0);
  } else {
    write32_fenced(registers, vreg::kSwiftSoftReset, reset ? static_cast<uint32_t>(vreg::kSwiftSoftReset_MaskAll) : 0u);
  }
}

void write_clocks(IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, uint64_t pattern) {
  const uint64_t ctrl0_mask = info.pipelined_dm_version() > 0 ? vreg::kClkCtrl0_MaskPipedmGt0 : vreg::kClkCtrl0_MaskAll;
  write64_fenced(registers, vreg::kClkCtrl0, pattern & ctrl0_mask);
  write64_fenced(registers, vreg::kClkCtrl1, pattern & vreg::kClkCtrl1_MaskAll);
  write32_fenced(registers, vreg::kClkCtrl2, static_cast<uint32_t>(pattern & vreg::kClkCtrl2_MaskAll));
}

// InitJonesECCRAM (start step 9).
VolcanicError init_ecc_rams(IRegisterSpace& registers, ITimeSource& time, const PvrRogueVolcanicInfo& info, PvrRogueVolcanicSlavePort& port) {
  const bool meta = info.processor() == FirmwareProcessor::Meta;
  if (meta) {
    // The META must be out of reset (and idle: no master boot) for its clock to be controlled.
    write32_fenced(registers, vreg::kMetaBoot, 0);
    write64_fenced(registers, vreg::kSoftReset, 0);
  }
  write_clocks(registers, info, kClockAllOn);
  if (meta) {
    const VolcanicError error = port.write(kMetaTxClkCtrl, kMetaTxClkCtrlAllOn);
    if (error != VolcanicError::None) [[unlikely]] return error;
  }
  uint32_t kick = static_cast<uint32_t>(vreg::kJonesRamInitKick_MaskAll & ~vreg::kJonesRamInitKick_SlcChest.bit());
  if (!meta) kick &= static_cast<uint32_t>(~vreg::kJonesRamInitKick_Garten.bit());
  if (info.value(VValue::PowerIslandVersion) >= 4) kick &= static_cast<uint32_t>(~vreg::kJonesRamInitKick_Fbcdc.bit());
  write32_fenced(registers, vreg::kJonesRamInitKick, kick);
  if (!poll32(registers, time, vreg::kJonesRamStatus, kick, kick)) [[unlikely]] return VolcanicError::RamInitTimeout;
  write_clocks(registers, info, kClockAllAuto);
  if (meta) {
    const VolcanicError error = port.write(kMetaTxClkCtrl, kMetaTxClkCtrlAllAuto);
    if (error != VolcanicError::None) [[unlikely]] return error;
    write64_fenced(registers, vreg::kSoftReset, kGarten);
  }
  return VolcanicError::None;
}

VolcanicError check_start_config(const VolcanicStartConfig& config) {
  if (!config.info) [[unlikely]] return VolcanicError::BadConfig;
  if (config.catalogue_physical == 0 || (config.catalogue_physical & 0xFFF) != 0 || config.catalogue_physical >= kPhysicalLimit) [[unlikely]] {
    return VolcanicError::BadConfig;
  }
  const bool riscv = config.info->processor() == FirmwareProcessor::RiscV;
  if (riscv && (config.code_gpu_address == 0 || (config.code_gpu_address & 0xFFF) != 0 || config.code_gpu_address >= kGpuVirtualLimit)) [[unlikely]] {
    return VolcanicError::BadConfig;
  }
  if (config.meta_slave_boot && riscv) [[unlikely]] return VolcanicError::BadConfig;
  if (config.info->value(VValue::MmuVersion) >= 4 && !volcanic_page_size_ranges(config.default_page_code, config.non4k_page_code)) [[unlikely]] {
    return VolcanicError::BadConfig;
  }
  return VolcanicError::None;
}

VolcanicError wait_jones_slc_idle(IRegisterSpace& registers, ITimeSource& time, uint32_t jones_mask) {
  if (!poll32(registers, time, vreg::kJonesIdle, jones_mask, jones_mask)) [[unlikely]] return VolcanicError::JonesBusy;
  if (!poll32(registers, time, vreg::kSlcIdle, kSlcIdleMask, kSlcIdleMask)) [[unlikely]] return VolcanicError::SlcBusy;
  return VolcanicError::None;
}

}  // namespace

const char* volcanic_error_name(VolcanicError error) {
  switch (error) {
    case VolcanicError::None: return "ok";
    case VolcanicError::NoCoreId: return "CORE_ID reads 0";
    case VolcanicError::UnknownCore: return "unknown Volcanic configuration";
    case VolcanicError::WindowTooSmall: return "register window too small";
    case VolcanicError::BadConfig: return "bad start configuration";
    case VolcanicError::SlavePortTimeout: return "META slave port timeout";
    case VolcanicError::SlaveRegisterTimeout: return "META core register timeout";
    case VolcanicError::RamInitTimeout: return "ECC RAM initialisation timeout";
    case VolcanicError::JonesBusy: return "Jones not idle";
    case VolcanicError::SlcBusy: return "SLC not idle";
    case VolcanicError::SlcTrafficPending: return "SLC bus traffic pending";
  }
  return "?";
}

bool PvrRogueVolcanicInfo::lookup(const Bvnc& bvnc, PvrRogueVolcanicInfo& out) {
  const VolcanicConfig* config = nullptr;
  for (const VolcanicConfig& candidate : kVolcanicConfigs) {
    if (candidate.b == bvnc.b && candidate.n == bvnc.n && candidate.c == bvnc.c) {
      config = &candidate;
      break;
    }
  }
  if (!config) [[unlikely]] return false;
  uint16_t exact = 0, merged = 0;
  bool found_exact = false;
  for (const VolcanicCoreRow& core : kVolcanicCores) {
    if (core.b != bvnc.b || core.n != bvnc.n || core.c != bvnc.c) continue;
    merged |= core.quirks;
    if (core.v == bvnc.v) {
      exact = core.quirks;
      found_exact = true;
    }
  }
  out.bvnc_ = bvnc;
  out.config_ = config;
  out.quirks_ = found_exact ? exact : merged;
  return true;
}

Bvnc read_volcanic_bvnc(IRegisterSpace& registers) {
  const uint64_t id = registers.read64(vreg::kCoreId);
  return Bvnc{static_cast<uint16_t>(vreg::kCoreId_BranchId.take(id)), static_cast<uint16_t>(vreg::kCoreId_VersionId.take(id)),
              static_cast<uint16_t>(vreg::kCoreId_NumberOfScalableUnits.take(id)), static_cast<uint16_t>(vreg::kCoreId_ConfigId.take(id))};
}

uint64_t volcanic_register_window_bytes(const PvrRogueVolcanicInfo& info) {
  if (info.host_security_version() <= 1) return 0x10000;
  return info.num_osids() > 8 ? 0x200000 : 0x100000;
}

VolcanicError identify_volcanic(IRegisterSpace& registers, PvrRogueVolcanicInfo& out) {
  if (registers.length() < 0x10000) [[unlikely]] return VolcanicError::WindowTooSmall;
  const Bvnc bvnc = read_volcanic_bvnc(registers);
  if (bvnc.packed() == 0) [[unlikely]] return VolcanicError::NoCoreId;
  PvrRogueVolcanicInfo info;
  if (!PvrRogueVolcanicInfo::lookup(bvnc, info)) [[unlikely]] return VolcanicError::UnknownCore;
  if (registers.length() < volcanic_register_window_bytes(info)) [[unlikely]] return VolcanicError::WindowTooSmall;
  out = info;
  return VolcanicError::None;
}

bool volcanic_firmware_names(const Bvnc& bvnc, bool virtualised, bool signed_firmware, VolcanicFirmwareNames& out) {
  VolcanicFirmwareNames names;
  for (uint32_t form = 0; form < 3; ++form) {
    FirmwareName& name = names.names[form];
    bool ok = name.append("rgx.fw");
    if (signed_firmware) ok &= name.append(".signed");
    if (form < 2) {
      ok &= name.push_back('.') && name.append_uint(bvnc.b) && name.push_back('.') && name.append_uint(bvnc.v);
      if (form == 1) ok &= name.push_back('p');
      ok &= name.push_back('.') && name.append_uint(bvnc.n) && name.push_back('.') && name.append_uint(bvnc.c);
    }
    if (virtualised) ok &= name.append(".vz");
    if (!ok) [[unlikely]] return false;
  }
  names.count = 3;
  out = names;
  return true;
}

VolcanicRegisterCopies volcanic_register_copies(const PvrRogueVolcanicInfo& info) {
  const uint32_t hsv = info.host_security_version();
  const bool sixteen = info.num_osids() > 8;
  VolcanicRegisterCopies copies{};
  // RGXWriteKernelCatBase: NUM_OSIDS > 8 first, then HSV > 1, else the main bank.
  if (sixteen) {
    copies.mmu_cbase_mapping_context = vreg::kMmuCbaseMappingContext_HostSecurityGt1AndMhpwEq6AndGvnoEq16;
    copies.mmu_cbase_mapping = vreg::kMmuCbaseMapping_HostSecurityGt1AndGvnoEq16;
  } else if (hsv > 1) {
    copies.mmu_cbase_mapping_context = vreg::kMmuCbaseMappingContext_HostSecurityGt1AndMhpwEq6AndGvnoLeq8;
    copies.mmu_cbase_mapping = vreg::kMmuCbaseMapping_HostSecurityGt1AndGvnoLeq8;
  } else {
    copies.mmu_cbase_mapping_context = vreg::kMmuCbaseMappingContext;
    copies.mmu_cbase_mapping = vreg::kMmuCbaseMapping;
  }
  if (hsv >= 4) {
    copies.fwcore_addr_remap_config0 = sixteen ? vreg::kFwcoreAddrRemapConfig0_HostSecurityGeq4AndGvnoEq16 : vreg::kFwcoreAddrRemapConfig0_HostSecurityGeq4AndGvnoLeq8;
    copies.fwcore_dmi_dmcontrol = sixteen ? vreg::kFwcoreDmiDmcontrol_GvnoEq16 : vreg::kFwcoreDmiDmcontrol_HostSecurityGeq4AndGvnoLeq8;
  } else {
    copies.fwcore_addr_remap_config0 = vreg::kFwcoreAddrRemapConfig0;
    copies.fwcore_dmi_dmcontrol = vreg::kFwcoreDmiDmcontrol;
  }
  if (hsv >= 5) {
    copies.mmu_page_size_range_one = sixteen ? vreg::kMmuPageSizeRangeOne_HostSecurityGeq5AndGvnoEq16 : vreg::kMmuPageSizeRangeOne_HostSecurityGeq5AndGvnoLeq8;
  } else {
    copies.mmu_page_size_range_one = vreg::kMmuPageSizeRangeOne;
  }
  if (info.mrua() && hsv == 1) {
    copies.meta_mslvdatax = vreg::kMetaSpMslvdatax_HostSecurityEq1AndMrua;
    copies.meta_mslvdatat = vreg::kMetaSpMslvdatat_HostSecurityEq1AndMrua;
    copies.meta_mslvctrl0 = vreg::kMetaSpMslvctrl0_HostSecurityEq1AndMrua;
    copies.meta_mslvctrl1 = vreg::kMetaSpMslvctrl1_HostSecurityEq1AndMrua;
  } else if (info.mrua()) {
    copies.meta_mslvdatax = vreg::kMetaSpMslvdatax_HostSecurityGt1AndMrua;
    copies.meta_mslvdatat = vreg::kMetaSpMslvdatat_HostSecurityGt1AndMrua;
    copies.meta_mslvctrl0 = vreg::kMetaSpMslvctrl0_HostSecurityGt1AndMrua;
    copies.meta_mslvctrl1 = vreg::kMetaSpMslvctrl1_HostSecurityGt1AndMrua;
  } else if (hsv > 1) {
    copies.meta_mslvdatax = vreg::kMetaSpMslvdatax_HostSecurityGt1AndNotMrua;
    copies.meta_mslvdatat = vreg::kMetaSpMslvdatat_HostSecurityGt1AndNotMrua;
    copies.meta_mslvctrl0 = vreg::kMetaSpMslvctrl0_HostSecurityGt1AndNotMrua;
    copies.meta_mslvctrl1 = vreg::kMetaSpMslvctrl1_HostSecurityGt1AndNotMrua;
  } else {
    copies.meta_mslvdatax = vreg::kMetaSpMslvdatax;
    copies.meta_mslvdatat = vreg::kMetaSpMslvdatat;
    copies.meta_mslvctrl0 = vreg::kMetaSpMslvctrl0;
    copies.meta_mslvctrl1 = vreg::kMetaSpMslvctrl1;
  }
  return copies;
}

bool PvrRogueVolcanicSlavePort::wait_ready() {
  const uint32_t ready = static_cast<uint32_t>(vreg::kMetaSpMslvctrl1_Ready.bit() | vreg::kMetaSpMslvctrl1_GblportIdle.bit());
  return registers_.poll32(copies_.meta_mslvctrl1, ready, ready, time_, kPollTimeoutUs, kPollIntervalUs);
}

VolcanicError PvrRogueVolcanicSlavePort::read(uint32_t meta_address, uint32_t* value) {
  if (!wait_ready()) [[unlikely]] return VolcanicError::SlavePortTimeout;
  // ADDR is bits 31:2; AUTOINCR (bit 1) stays clear, RD (bit 0) asks for a read.
  registers_.write32(copies_.meta_mslvctrl0, (meta_address & ~uint32_t{3}) | static_cast<uint32_t>(vreg::kMetaSpMslvctrl0_Rd.bit()));
  (void)registers_.read32(copies_.meta_mslvctrl0);
  if (!wait_ready()) [[unlikely]] return VolcanicError::SlavePortTimeout;
  *value = registers_.read32(copies_.meta_mslvdatax);
  return VolcanicError::None;
}

VolcanicError PvrRogueVolcanicSlavePort::write(uint32_t meta_address, uint32_t value) {
  if (!wait_ready()) [[unlikely]] return VolcanicError::SlavePortTimeout;
  registers_.write32(copies_.meta_mslvctrl0, meta_address & ~uint32_t{3});
  (void)registers_.read32(copies_.meta_mslvctrl0);
  registers_.write32(copies_.meta_mslvdatat, value);
  (void)registers_.read32(copies_.meta_mslvdatat);
  return VolcanicError::None;
}

VolcanicError PvrRogueVolcanicSlavePort::write_core_register(uint32_t thread, uint32_t unit, uint32_t reg, uint32_t value) {
  VolcanicError error = write(kMetaTxuxxrxdt, value);
  if (error != VolcanicError::None) [[unlikely]] return error;
  error = write(kMetaTxuxxrxrq, (thread << 12) | (reg << 4) | unit);   // RDnWR (bit 16) clear: a write
  if (error != VolcanicError::None) [[unlikely]] return error;
  for (uint32_t i = 0; i < kMetaCoreRegisterReads; ++i) {
    uint32_t status = 0;
    error = read(kMetaTxuxxrxrq, &status);
    if (error != VolcanicError::None) [[unlikely]] return error;
    if (status & kMetaRxrqDready) return VolcanicError::None;
  }
  return VolcanicError::SlaveRegisterTimeout;
}

uint64_t volcanic_page_size_range(uint64_t base, uint64_t end_inclusive, uint32_t page_code) {
  return vreg::kMmuPageSizeRangeOne_PageSize.place(page_code) |
         vreg::kMmuPageSizeRangeOne_EndAddr.place(end_inclusive >> vreg::kMmuPageSizeRangeOne_EndAddr_AddressShift) |
         vreg::kMmuPageSizeRangeOne_BaseAddr.place(base >> vreg::kMmuPageSizeRangeOne_BaseAddr_AddressShift);
}

Optional<VolcanicPageSizeRanges> volcanic_page_size_ranges(uint32_t default_page_code, uint32_t non4k_page_code) {
  if (default_page_code > 5 || non4k_page_code > 5) [[unlikely]] return {};
  VolcanicPageSizeRanges ranges{};
  // ONE: the GENERAL_NON4K heap when its page size differs, else an unused 2 MiB range at 0. TWO, THREE: unused. FOUR: the whole 1 TiB.
  ranges.values[0] = non4k_page_code != default_page_code
                         ? volcanic_page_size_range(kVolcanicNon4kHeapBase, kVolcanicNon4kHeapBase + kVolcanicNon4kHeapSize - 1, non4k_page_code)
                         : volcanic_page_size_range(0, 0, default_page_code);
  ranges.values[1] = volcanic_page_size_range(0, 0, default_page_code);
  ranges.values[2] = volcanic_page_size_range(0, 0, default_page_code);
  ranges.values[3] = volcanic_page_size_range(0, kGpuVirtualLimit - 1, default_page_code);
  return ranges;
}

VolcanicError start_volcanic(IRegisterSpace& registers, ITimeSource& time, const VolcanicStartConfig& config) {
  const VolcanicError invalid = check_start_config(config);
  if (invalid != VolcanicError::None) [[unlikely]] return invalid;
  const PvrRogueVolcanicInfo& info = *config.info;
  const bool riscv = info.processor() == FirmwareProcessor::RiscV;
  const VolcanicRegisterCopies copies = volcanic_register_copies(info);
  PvrRogueVolcanicSlavePort port(registers, time, copies);
  auto fail = [&](VolcanicError error) {
    write64_fenced(registers, vreg::kSoftReset, vreg::kSoftReset_MaskAll);
    return error;
  };

  // 1-3.
  if (info.has(VFeature::SysBusSecureReset)) write32_fenced(registers, vreg::kSysBusSecure, 0);
  if (info.has(VFeature::RiscvDualLockstep)) write32_fenced(registers, vreg::kFirmwareProcessorLs, static_cast<uint32_t>(vreg::kFirmwareProcessorLs_Enable_Rdl.place(3)));
  if (riscv) registers.write32(vreg::kFwcoreBoot, 0);

  // 4. SPU domains into reset: Mercer0, then Mercer0 and 1, then all three; Swift; Texas.
  write64_fenced(registers, vreg::kMercerSoftReset, kMercer0);
  write64_fenced(registers, vreg::kMercerSoftReset, kMercer0 | kMercer1);
  write64_fenced(registers, vreg::kMercerSoftReset, kMercerAll);
  write_swift(registers, info, true);
  write32_fenced(registers, vreg::kTexasSoftReset, static_cast<uint32_t>(vreg::kTexasSoftReset_MaskAll));

  // 5-7. Jones, then the extra units, then everything but the wrapper out of reset.
  write64_fenced(registers, vreg::kSoftReset, kJonesAll);
  write64_fenced(registers, vreg::kSoftReset, kJonesAll | kResetExtra);
  write64_fenced(registers, vreg::kSoftReset, kResetExtra | kGarten);
  write64_fenced(registers, vreg::kSoftReset, kGarten);

  // 8. SPU domains out of reset in reverse.
  write32_fenced(registers, vreg::kTexasSoftReset, 0);
  write_swift(registers, info, false);
  write64_fenced(registers, vreg::kMercerSoftReset, kMercer0 | kMercer1);
  write64_fenced(registers, vreg::kMercerSoftReset, kMercer0);
  write64_fenced(registers, vreg::kMercerSoftReset, 0);
  (void)registers.read64(vreg::kSoftReset);

  // 9. ECC RAMs and the firmware fault events.
  if (info.value(VValue::EccRams) > 0) {
    const VolcanicError error = init_ecc_rams(registers, time, info, port);
    if (error != VolcanicError::None) [[unlikely]] return fail(error);
    if (info.has(VFeature::GpuMulticoreSupport)) {
      registers.write32(vreg::kMulticoreEventReduce, static_cast<uint32_t>(vreg::kMulticoreEventReduce_FaultFw.bit() | vreg::kMulticoreEventReduce_FaultGpu.bit()));
    }
    registers.write32(vreg::kEventEnable, static_cast<uint32_t>(vreg::kEventEnable_FaultFw.bit()));
  }
  // 10.
  if (info.has(VFeature::MhParity)) registers.write64(vreg::kMmuPtParityEnable, ~uint64_t{0});
  // 11. META master boot (or slave boot: the META stays idle after reset).
  if (!riscv) registers.write32(vreg::kMetaBoot, config.meta_slave_boot ? 0u : static_cast<uint32_t>(vreg::kMetaBoot_Mode.bit()));

  // 12. Wrapper.
  if (riscv) {
    registers.write32(vreg::kFwcoreWrapperResetVector, kRiscvResetVector);
    registers.write32(vreg::kFwcoreWrapperNmiVector, kRiscvNmiVector);
    const uint64_t window = (config.code_gpu_address & vreg::kFwcoreAddrRemapConfig0_Devvaddr.mask()) |
                            vreg::kFwcoreAddrRemapConfig0_Size.place(kFirmwareHeapBytes >> 12) | vreg::kFwcoreAddrRemapConfig0_MmuContext.place(kFwMmuContext);
    registers.write64(copies.fwcore_addr_remap_config0 + 8 * kRiscvBootCodeRegion, window | vreg::kFwcoreAddrRemapConfig0_FetchEn.bit());
    registers.write64(copies.fwcore_addr_remap_config0 + 8 * kRiscvBootDataRegion, window | vreg::kFwcoreAddrRemapConfig0_LoadStoreEn.bit());
  }
  registers.write32(vreg::kMtsGartenWrapperConfig, static_cast<uint32_t>(vreg::kMtsGartenWrapperConfig_IdleCtrl.place(vreg::kMtsGartenWrapperConfig_IdleCtrl_Meta)));

  // 13. Page sizes by range (checked above).
  if (info.value(VValue::MmuVersion) >= 4) {
    const VolcanicPageSizeRanges ranges = *volcanic_page_size_ranges(config.default_page_code, config.non4k_page_code);
    for (uint32_t i = 0; i < 4; ++i) registers.write64(copies.mmu_page_size_range_one + 8 * i, ranges.values[i]);
  }

  // 14. Bus attributes. (15, the platform's cache-snooping set-up, has no register of the GPU.)
  registers.write32(vreg::kAceCtrl, kAceCtrlValue);

  // 16. Kernel page catalogue for the firmware's MMU context (and the interface context in builds that use one).
  const uint32_t catalogue = static_cast<uint32_t>(vreg::kMmuCbaseMapping_BaseAddr.place(config.catalogue_physical >> vreg::kMmuCbaseMapping_BaseAddr_AddressShift));
  write32_fenced(registers, copies.mmu_cbase_mapping_context, kFwMmuContext);
  registers.write32(copies.mmu_cbase_mapping, catalogue);
  if (config.separate_interface_context) {
    write32_fenced(registers, copies.mmu_cbase_mapping_context, kFwInterfaceMmuContext);
    registers.write32(copies.mmu_cbase_mapping, catalogue);
  }

  // 17. Release the wrapper.
  time.delay_us(kResetDelayUs);
  write64_fenced(registers, vreg::kSoftReset, 0);
  time.delay_us(kResetDelayUs);

  // 18. META slave boot: thread 0's PC = the boot loader (global range), MinIM encoding, thread 0 on.
  if (!riscv && config.meta_slave_boot) {
    VolcanicError error = port.write(kMetaSyscJtagThreadAddress, kMetaJtagPrivEn);
    if (error == VolcanicError::None) error = port.write_core_register(0, 5, 0, kMetaBootLoaderAddress | 0x80000000u);
    if (error == VolcanicError::None) error = port.write(kMetaTxPrivExt, kMetaMinimEnable);
    if (error == VolcanicError::None) error = port.write(kMetaT0Enable, 1);
    if (error != VolcanicError::None) [[unlikely]] return fail(error);
  }
  // 19. RISC-V: debug module active, then boot.
  if (riscv) {
    registers.write32(copies.fwcore_dmi_dmcontrol, static_cast<uint32_t>(vreg::kFwcoreDmiDmcontrol_Dmactive.bit()));
    registers.write32(vreg::kFwcoreBoot, static_cast<uint32_t>(vreg::kFwcoreBoot_Mode.bit()));
    time.delay_us(kResetDelayUs);
  }
  // 20.
  if (config.trusted_device && info.host_security_version() == 1) {
    write32_fenced(registers, vreg::kSysBusSecure, static_cast<uint32_t>(vreg::kSysBusSecure_Enable.bit()));
  }
  return VolcanicError::None;
}

uint32_t volcanic_jones_idle_mask(const PvrRogueVolcanicInfo& info) {
  uint64_t mask = vreg::kJonesIdle_MaskAll & ~(vreg::kJonesIdle_Axi2img.bit() | vreg::kJonesIdle_SiAxi2img.bit());
  if (info.value(VValue::RayTracingArch) < 2) mask &= ~(vreg::kJonesIdle_Rce.bit() | vreg::kJonesIdle_Asc.bit());
  if (info.has(VQuirk::Brn74812)) mask &= ~vreg::kJonesIdle_Ipp.bit();
  return static_cast<uint32_t>(mask);
}

VolcanicError stop_volcanic(IRegisterSpace& registers, ITimeSource& time, const PvrRogueVolcanicInfo& info) {
  // 1. Acknowledge a pending firmware interrupt of OS 0.
  const uint32_t source = static_cast<uint32_t>(vreg::kIrqOs0EventStatus_Source.take(registers.read32(vreg::kIrqOs0EventStatus)));
  if (source != 0) {
    registers.write32(vreg::kIrqOs0EventClear, static_cast<uint32_t>(vreg::kIrqOs0EventClear_Source.place(source)));
    (void)registers.read32(vreg::kIrqOs0EventStatus);
  }
  // 2-4.
  const uint32_t idle = volcanic_jones_idle_mask(info);
  const uint32_t without_processor = idle & static_cast<uint32_t>(~(vreg::kJonesIdle_Garten.bit() | vreg::kJonesIdle_Socif.bit()));
  VolcanicError error = wait_jones_slc_idle(registers, time, without_processor);
  if (error != VolcanicError::None) [[unlikely]] return error;
  // 5. No data master is associated with the firmware threads any more.
  const bool meta = info.processor() == FirmwareProcessor::Meta;
  registers.write32(vreg::kMtsIntctxThread0DmAssoc, 0);
  registers.write32(vreg::kMtsBgctxThread0DmAssoc, 0);
  if (meta) {
    registers.write32(vreg::kMtsIntctxThread1DmAssoc, 0);
    registers.write32(vreg::kMtsBgctxThread1DmAssoc, 0);
  }
  // 6. No bus traffic outstanding.
  if (!registers.poll64(vreg::kSlcStatus1, kSlcTrafficMask, 0, time, kPollTimeoutUs, kPollIntervalUs) ||
      !registers.poll64(vreg::kSlcStatus2, kSlcTrafficMask, 0, time, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] {
    return VolcanicError::SlcTrafficPending;
  }
  // 7.
  error = wait_jones_slc_idle(registers, time, without_processor);
  if (error != VolcanicError::None) [[unlikely]] return error;
  // 8. The firmware processor itself: on META only when its thread is not halted at its breakpoint.
  bool poll_processor = true;
  if (meta) {
    uint32_t halted = 0;
    PvrRogueVolcanicSlavePort port(registers, time, volcanic_register_copies(info));
    error = port.read(kMetaTxVecIntBhalt, &halted);
    if (error != VolcanicError::None) [[unlikely]] return error;
    poll_processor = halted == 0;
  }
  if (poll_processor) {
    const uint32_t with_processor = idle & static_cast<uint32_t>(~vreg::kJonesIdle_Socif.bit());
    if (!poll32(registers, time, vreg::kJonesIdle, with_processor, with_processor)) [[unlikely]] return VolcanicError::JonesBusy;
  }
  return VolcanicError::None;
}

uint32_t volcanic_safety_event_mask(const PvrRogueVolcanicInfo& info) {
  uint64_t mask = 0;
  if (info.has(VFeature::WatchdogTimer)) {
    mask |= info.pipelined_dm_version() == 0 ? vreg::kEventStatus_WdtTimeout_AxtIfEq2AndPipedmEq0.bit() : vreg::kEventStatus_WdtTimeout_AxtIfEq2AndPipedmGt0.bit();
  }
  if (info.value(VValue::EccRams) > 0 || info.has(VFeature::RiscvDualLockstep)) mask |= vreg::kEventStatus_FaultFw.bit();
  return static_cast<uint32_t>(mask);
}

bool volcanic_handles_safety_events(const PvrRogueVolcanicInfo& info) {
  return info.value(VValue::EccRams) > 0 || info.has(VFeature::WatchdogTimer) || info.has(VFeature::RiscvDualLockstep) ||
         info.value(VValue::FaultDecodeVersion) >= 2;
}

VolcanicInterrupt volcanic_interrupt(IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, uint32_t os) {
  VolcanicInterrupt result;
  if (os >= info.num_osids()) [[unlikely]] return result;
  const uint64_t bank = kVirtualisationRegSizePerOs * os;
  const uint32_t source = static_cast<uint32_t>(vreg::kIrqOs0EventStatus_Source.take(registers.read32(vreg::kIrqOs0EventStatus + bank)));
  if (source != 0) {
    registers.write32(vreg::kIrqOs0EventClear + bank, static_cast<uint32_t>(vreg::kIrqOs0EventClear_Source.place(source)));
    (void)registers.read32(vreg::kIrqOs0EventStatus + bank);
    result.firmware = true;
  }
  const uint32_t safety_mask = volcanic_safety_event_mask(info);
  if (safety_mask != 0) result.safety_events = registers.read32(vreg::kEventStatus) & safety_mask;
  result.ours = result.firmware || result.safety_events != 0;
  return result;
}

const char* volcanic_reset_reason_name(VolcanicResetReason reason) {
  switch (reason) {
    case VolcanicResetReason::None: return "none";
    case VolcanicResetReason::FwEccOk: return "firmware ECC error corrected";
    case VolcanicResetReason::FwEccErr: return "firmware ECC error";
    case VolcanicResetReason::FwWatchdog: return "firmware watchdog";
    case VolcanicResetReason::FwPteParityErr: return "page-table parity error";
    case VolcanicResetReason::FwParityErr: return "firmware parity error";
    case VolcanicResetReason::DclsErr: return "lockstep mismatch";
  }
  return "?";
}

VolcanicResetReason volcanic_handle_safety_events(IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, uint32_t pending, bool firmware_powered) {
  pending &= volcanic_safety_event_mask(info);
  if (pending == 0) return VolcanicResetReason::None;
  registers.write32(vreg::kEventClear, pending);
  VolcanicResetReason reason = VolcanicResetReason::None;
  if (pending & vreg::kEventStatus_FaultFw.bit()) {
    const uint32_t status = registers.read32(vreg::kFaultFwStatus);
    bool uncorrected = false;
    for (uint32_t position = 0; position < 16; ++position) {
      if ((status >> position) & 1) {
        uncorrected = true;
        switch (position) {
          case 5: {
            const uint64_t contexts = registers.read64(vreg::kMmuPtParityStatus);
            registers.write64(vreg::kMmuPtParityClear, contexts);
            reason = VolcanicResetReason::FwPteParityErr;
            break;
          }
          case 4: reason = VolcanicResetReason::FwParityErr; break;
          case 3: reason = VolcanicResetReason::DclsErr; break;
          default: reason = VolcanicResetReason::FwEccErr; break;
        }
      } else if (((status >> (position + 16)) & 1) && !uncorrected) {
        reason = VolcanicResetReason::FwEccOk;
      }
    }
    registers.write32(vreg::kFaultFwClear, status);
  }
  const uint32_t watchdog = static_cast<uint32_t>(info.pipelined_dm_version() == 0 ? vreg::kEventStatus_WdtTimeout_AxtIfEq2AndPipedmEq0.bit()
                                                                                    : vreg::kEventStatus_WdtTimeout_AxtIfEq2AndPipedmGt0.bit());
  if ((pending & watchdog) && firmware_powered && reason != VolcanicResetReason::FwEccErr && reason != VolcanicResetReason::FwPteParityErr) {
    reason = VolcanicResetReason::FwWatchdog;
  }
  return reason;
}

}  // namespace hardware::pvr_rogue
