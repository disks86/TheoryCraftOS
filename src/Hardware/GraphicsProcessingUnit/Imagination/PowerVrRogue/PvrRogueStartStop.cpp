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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStartStop.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

namespace hardware::pvr_rogue {
namespace {

using driver::IRegisterSpace;
using driver::ITimeSource;

constexpr uint64_t kResetDelayUs = 3;
constexpr uint32_t kMipsBootCodeIn = 0x1FC00000u, kMipsBootDataIn = 0x1FC01000u, kMipsExceptionCodeIn = 0x1FC02000u;
constexpr uint64_t kMipsRemapSegmentLog2 = 12;   // 4 KiB windows
constexpr uint64_t kRiscvRemapBytes = 32u << 20;
constexpr uint32_t kRiscvRegionBootCode = 12, kRiscvRegionBootData = 5;
constexpr uint32_t kMetaDataMaster = 7;

bool aligned_4k(uint64_t address) { return address != 0 && (address & 0xFFF) == 0; }

bool poll32(IRegisterSpace& registers, ITimeSource& time, uint32_t offset, uint32_t mask, uint32_t expected) {
  return registers.poll32(offset, mask, expected, time, kPollTimeoutUs, kPollIntervalUs);
}

// SIDEKICK_IDLE without GARTEN, SOCIF and HOSTIF (stop steps 1 and 4).
constexpr uint32_t kSidekickIdleBusMask = static_cast<uint32_t>(reg::kSidekickIdle_MaskAll & ~(reg::kSidekickIdle_Garten.bit() | reg::kSidekickIdle_Socif.bit() |
                                                                                                   reg::kSidekickIdle_Hostif.bit()));

StartStopError wait_idle(IRegisterSpace& registers, ITimeSource& time, uint32_t slc_idle_mask) {
  if (!poll32(registers, time, reg::kSidekickIdle, kSidekickIdleBusMask, kSidekickIdleBusMask)) [[unlikely]] return StartStopError::SidekickBusy;
  if (!poll32(registers, time, reg::kSlcIdle, slc_idle_mask, slc_idle_mask)) [[unlikely]] return StartStopError::SlcBusy;
  return StartStopError::None;
}

StartStopError check_config(const StartConfig& config) {
  if (!config.info) [[unlikely]] return StartStopError::BadConfig;
  switch (config.processor) {
    case FirmwareProcessor::Meta:
      if (!aligned_4k(config.catalogue_physical)) [[unlikely]] return StartStopError::BadConfig;
      break;
    case FirmwareProcessor::RiscV:
      if (!aligned_4k(config.catalogue_physical) || !aligned_4k(config.code_gpu_address) || !aligned_4k(config.data_gpu_address) ||
          config.code_gpu_address >= kGpuAddressLimit || config.data_gpu_address >= kGpuAddressLimit) [[unlikely]] {
        return StartStopError::BadConfig;
      }
      break;
    case FirmwareProcessor::Mips:
      // Linux refuses MIPS cores on a 32-bit physical bus (the DDK's trampoline is not taken over: status file).
      if (config.info->value(Feature::PhysBusWidth) <= 32 || !aligned_4k(config.boot_code_physical) || !aligned_4k(config.boot_data_physical) ||
          !aligned_4k(config.exception_code_physical) || config.boot_code_physical >= kGpuAddressLimit || config.boot_data_physical >= kGpuAddressLimit ||
          config.exception_code_physical >= kGpuAddressLimit) [[unlikely]] {
        return StartStopError::BadConfig;
      }
      break;
    case FirmwareProcessor::None: return StartStopError::BadConfig;
  }
  if (config.meta_slave_boot && config.processor != FirmwareProcessor::Meta) [[unlikely]] return StartStopError::BadConfig;
  return StartStopError::None;
}

void mips_remap(IRegisterSpace& registers, uint32_t window, uint32_t input, uint64_t output) {
  // Windows 1..5 are 0x10 apart: CONFIG1 (32 bits) then CONFIG2 (64 bits).
  const uint32_t config1 = reg::kMipsAddrRemap1Config1 + (window - 1) * 0x10;
  const uint32_t config2 = reg::kMipsAddrRemap1Config2 + (window - 1) * 0x10;
  registers.write32(config1, static_cast<uint32_t>(reg::kMipsAddrRemap1Config1_BaseAddrIn.place(input >> 12) | reg::kMipsAddrRemap1Config1_ModeEnable.bit()));
  registers.write64(config2, reg::kMipsAddrRemap1Config2_AddrOut.place(output >> 12) | reg::kMipsAddrRemap1Config2_RegionSizePow2.place(kMipsRemapSegmentLog2));
}

}  // namespace

const char* start_stop_error_name(StartStopError error) {
  switch (error) {
    case StartStopError::None: return "ok";
    case StartStopError::BadConfig: return "bad start configuration";
    case StartStopError::SlavePortTimeout: return "META slave port timeout";
    case StartStopError::SlaveRegisterTimeout: return "META core register timeout";
    case StartStopError::SidekickBusy: return "sidekick not idle";
    case StartStopError::SlcBusy: return "SLC not idle";
    case StartStopError::MmuBusy: return "MMU busy";
    case StartStopError::ReadsPending: return "external reads pending";
    case StartStopError::ProcessorBusy: return "firmware processor not idle";
  }
  return "?";
}

uint64_t soft_reset_full_mask(const PvrRogueDeviceInfo& info) {
  return info.has(Feature::Pbe2InXe) ? reg::kSoftReset_MaskPbe2Xe : reg::kSoftReset_MaskAll;
}

uint64_t soft_reset_rascal_dusts() {
  // The RASCAL core and the eight dust cores (DUST_A .. DUST_H): the units step 4 lets out of reset first.
  return reg::kSoftReset_RascalCore.bit() | reg::kSoftReset_DustACore.bit() | reg::kSoftReset_DustBCore.bit() | reg::kSoftReset_DustCCore.bit() |
         reg::kSoftReset_DustDCore.bit() | reg::kSoftReset_DustECore.bit() | reg::kSoftReset_DustFCore.bit() | reg::kSoftReset_DustGCore.bit() |
         reg::kSoftReset_DustHCore.bit();
}

bool PvrRogueMetaSlavePort::wait_ready() {
  const uint32_t ready = static_cast<uint32_t>(reg::kMetaSpMslvctrl1_Ready.bit() | reg::kMetaSpMslvctrl1_GblportIdle.bit());
  return registers_.poll32(reg::kMetaSpMslvctrl1, ready, ready, time_, kPollTimeoutUs, kPollIntervalUs);
}

StartStopError PvrRogueMetaSlavePort::read(uint32_t meta_address, uint32_t* value) {
  if (!wait_ready()) [[unlikely]] return StartStopError::SlavePortTimeout;
  registers_.write32(reg::kMetaSpMslvctrl0, (meta_address & ~uint32_t{3}) | static_cast<uint32_t>(reg::kMetaSpMslvctrl0_Rd.bit()));
  (void)registers_.read32(reg::kMetaSpMslvctrl0);
  if (!wait_ready()) [[unlikely]] return StartStopError::SlavePortTimeout;
  *value = registers_.read32(reg::kMetaSpMslvdatax);
  return StartStopError::None;
}

StartStopError PvrRogueMetaSlavePort::write(uint32_t meta_address, uint32_t value) {
  if (!wait_ready()) [[unlikely]] return StartStopError::SlavePortTimeout;
  registers_.write32(reg::kMetaSpMslvctrl0, meta_address & ~uint32_t{3});
  (void)registers_.read32(reg::kMetaSpMslvctrl0);
  registers_.write32(reg::kMetaSpMslvdatat, value);
  (void)registers_.read32(reg::kMetaSpMslvdatat);
  return StartStopError::None;
}

StartStopError PvrRogueMetaSlavePort::write_core_register(uint32_t thread, uint32_t unit, uint32_t reg, uint32_t value) {
  StartStopError error = write(kMetaTxuxxrxdt, value);
  if (error != StartStopError::None) [[unlikely]] return error;
  error = write(kMetaTxuxxrxrq, (thread << 12) | (reg << 4) | unit);   // RDnWR (bit 16) clear: a write
  if (error != StartStopError::None) [[unlikely]] return error;
  for (uint32_t attempt = 0; attempt < 1000; ++attempt) {
    uint32_t status = 0;
    error = read(kMetaTxuxxrxrq, &status);
    if (error != StartStopError::None) [[unlikely]] return error;
    if (status & kMetaRxrqDready) return StartStopError::None;
  }
  return StartStopError::SlaveRegisterTimeout;
}

StartStopError start_firmware(IRegisterSpace& registers, ITimeSource& time, const StartConfig& config) {
  const StartStopError config_error = check_config(config);
  if (config_error != StartStopError::None) [[unlikely]] return config_error;
  const PvrRogueDeviceInfo& info = *config.info;
  const uint64_t full = soft_reset_full_mask(info);
  const bool tpu2 = info.has(Feature::XeTpu2);

  // 1. Bus security off before reset.
  if (info.has(Feature::SysBusSecureReset)) {
    registers.write32(reg::kSysBusSecure, 0);
    (void)registers.read32(reg::kSysBusSecure);
  }
  // 2.
  if (config.processor == FirmwareProcessor::RiscV) registers.write32(reg::kFwcoreBoot, 0);
  // 3. Everything into reset.
  registers.write64(reg::kSoftReset, full);
  if (tpu2) registers.write32(reg::kSoftReset2, static_cast<uint32_t>(reg::kSoftReset2_MaskAll));
  (void)registers.read64(reg::kSoftReset);
  if (tpu2) (void)registers.read32(reg::kSoftReset2);
  // 4. RASCAL and the dusts out.
  registers.write64(reg::kSoftReset, full ^ soft_reset_rascal_dusts());
  if (tpu2) registers.write32(reg::kSoftReset2, 0);
  (void)registers.read64(reg::kSoftReset);
  if (tpu2) (void)registers.read32(reg::kSoftReset2);
  // 5. Everything but the firmware processor's wrapper out.
  registers.write64(reg::kSoftReset, reg::kSoftReset_Garten.bit());
  if (tpu2) registers.write32(reg::kSoftReset2, 0);
  (void)registers.read64(reg::kSoftReset);
  if (tpu2) (void)registers.read32(reg::kSoftReset2);

  // 6. SLC (the low 32 bits of SLC_CTRL_MISC).
  const uint32_t misc = registers.read32(reg::kSlcCtrlMisc);
  uint32_t slc = (misc & static_cast<uint32_t>(reg::kSlcCtrlMisc_EnablePsgHazardCheck.bit())) |
                 static_cast<uint32_t>(reg::kSlcCtrlMisc_AddrDecodeMode.place(reg::kSlcCtrlMisc_AddrDecodeMode_PvrHash1));
  if (info.value(Feature::SlcCacheLineSizeBits) < 1024) slc |= static_cast<uint32_t>(reg::kSlcCtrlMisc_BypassBurstCombiner.bit());
  if (info.has(Quirk::Brn71242) && !info.has(Feature::GpuMulticoreSupport)) slc |= static_cast<uint32_t>(reg::kSlcCtrlMisc_LazywbOverride.bit());
  registers.write32(reg::kSlcCtrlMisc, slc);
  if (config.vendor_additions) {
    // DDK: IPF object and control-stream requests bypass an 8 KiB SLC.
    if (info.value(Feature::SlcSizeInKilobytes) == 8) {
      const uint64_t bypass = registers.read64(reg::kSlcCtrlBypass);
      registers.write64(reg::kSlcCtrlBypass, bypass | reg::kSlcCtrlBypass_ReqIpfObj.bit() | reg::kSlcCtrlBypass_ReqIpfCpf.bit());
    }
    // DDK: every safety event enabled on cores with ECC RAMs.
    if (info.value(Feature::EccRams) > 0) registers.write32(reg::kSafetyEventEnableRoguexe, 0xFF);
  }

  // 7. The processor's wrapper.
  switch (config.processor) {
    case FirmwareProcessor::Meta:
      registers.write32(reg::kMetaBoot, config.meta_slave_boot ? 0u : static_cast<uint32_t>(reg::kMetaBoot_Mode.bit()));
      registers.write64(reg::kMtsGartenWrapperConfig, reg::kMtsGartenWrapperConfig_IdleCtrl.place(reg::kMtsGartenWrapperConfig_IdleCtrl_Meta) |
                                                          reg::kMtsGartenWrapperConfig_FenceDm.place(kMetaDataMaster));
      break;
    case FirmwareProcessor::RiscV: {
      const uint64_t size = reg::kFwcoreAddrRemapConfig_Size.place(kRiscvRemapBytes >> 12) | reg::kFwcoreAddrRemapConfig_Cbase.place(0);
      registers.write64(reg::fwcore_addr_remap_config(kRiscvRegionBootCode),
                        (config.code_gpu_address & reg::kFwcoreAddrRemapConfig_Devvaddr.mask()) | size | reg::kFwcoreAddrRemapConfig_FetchEn.bit());
      registers.write64(reg::fwcore_addr_remap_config(kRiscvRegionBootData),
                        (config.data_gpu_address & reg::kFwcoreAddrRemapConfig_Devvaddr.mask()) | size | reg::kFwcoreAddrRemapConfig_LoadStoreEn.bit());
      registers.write64(reg::kMtsGartenWrapperConfig, reg::kMtsGartenWrapperConfig_IdleCtrl.place(reg::kMtsGartenWrapperConfig_IdleCtrl_Meta));
      break;
    }
    case FirmwareProcessor::Mips:
      registers.write64(reg::kMipsWrapperConfig, reg::kMipsWrapperConfig_RegbankBaseAddr.place(kMipsRegisterVirtual >> 16) |
                                                     reg::kMipsWrapperConfig_BootIsaMode.place(reg::kMipsWrapperConfig_BootIsaMode_Micromips));
      mips_remap(registers, 1, kMipsBootCodeIn, config.boot_code_physical);
      mips_remap(registers, 2, kMipsBootDataIn, config.boot_data_physical);
      mips_remap(registers, 3, kMipsExceptionCodeIn, config.exception_code_physical);
      if (info.has(Quirk::Brn63553)) mips_remap(registers, 5, 0, config.boot_code_physical);   // firmware address 0 lands in the boot page
      registers.write64(reg::kMtsGartenWrapperConfig, reg::kMtsGartenWrapperConfig_IdleCtrl.place(reg::kMtsGartenWrapperConfig_IdleCtrl_Meta));
      registers.write32(reg::kMipsDebugConfig, 0);
      break;
    case FirmwareProcessor::None: break;
  }

  // 8. Bus coherency attributes.
  registers.write64(reg::kAxiAceLiteConfiguration,
                    reg::kAxiAceLiteConfiguration_AwdomainNonSnooping.place(3) | reg::kAxiAceLiteConfiguration_ArdomainNonSnooping.place(3) |
                        reg::kAxiAceLiteConfiguration_ArdomainCacheMaintenance.place(2) | reg::kAxiAceLiteConfiguration_AwdomainCoherent.place(2) |
                        reg::kAxiAceLiteConfiguration_ArdomainCoherent.place(2) | reg::kAxiAceLiteConfiguration_AwcacheCoherent.place(2) |
                        reg::kAxiAceLiteConfiguration_ArcacheCoherent.place(2) | reg::kAxiAceLiteConfiguration_ArcacheCacheMaintenance.place(2));

  // 9. The firmware's page catalogue (MMU context 0).
  if (config.processor != FirmwareProcessor::Mips) {
    const uint64_t base = config.catalogue_physical & reg::kBifCatBase_Addr.mask();
    registers.write64(reg::bif_cat_base(0), base);
    if (config.processor == FirmwareProcessor::RiscV) registers.write64(reg::fwcore_mem_cat_base(0), base);
  }

  // 10. Release the reset.
  time.delay_us(kResetDelayUs);
  registers.write64(reg::kSoftReset, 0);
  (void)registers.read64(reg::kSoftReset);
  time.delay_us(kResetDelayUs);

  if (config.meta_slave_boot) {
    // DDK slave boot: thread 0's PC = the boot loader (global range), MinIM encoding, thread 0 on.
    PvrRogueMetaSlavePort port(registers, time);
    StartStopError error = port.write(kMetaSyscJtagThreadAddress, kMetaJtagPrivEn);
    if (error == StartStopError::None) error = port.write_core_register(0, 5, 0, kMetaBootLoaderAddress | 0x80000000u);
    if (error == StartStopError::None) error = port.write(kMetaTxPrivExt, kMetaMinimEnable);
    if (error == StartStopError::None) error = port.write(kMetaT0Enable, 1);
    if (error != StartStopError::None) [[unlikely]] {
      registers.write64(reg::kSoftReset, full);
      (void)registers.read64(reg::kSoftReset);
      return error;
    }
  }

  // 11.
  if (config.processor == FirmwareProcessor::RiscV) {
    registers.write32(reg::kFwcoreBoot, static_cast<uint32_t>(reg::kFwcoreBoot_Enable.bit()));
    time.delay_us(kResetDelayUs);
  }
  return StartStopError::None;
}

StartStopError stop_firmware(IRegisterSpace& registers, ITimeSource& time, const PvrRogueDeviceInfo& info, FirmwareProcessor processor, bool vendor_additions) {
  if (processor == FirmwareProcessor::None) [[unlikely]] return StartStopError::BadConfig;
  const bool mars = info.value(Feature::LayoutMars) != 0;
  const bool meta = processor == FirmwareProcessor::Meta;
  const uint32_t slc_idle = static_cast<uint32_t>(info.has(Feature::XeMemoryHierarchy) ? reg::kSlcIdle_MaskXeMem : reg::kSlcIdle_MaskAll);

  // 1.
  if (!mars) {
    const StartStopError error = wait_idle(registers, time, slc_idle);
    if (error != StartStopError::None) [[unlikely]] return error;
  }
  // 2. No data master is associated with the firmware threads any more.
  registers.write32(reg::kMtsIntctxThread0DmAssoc, 0);
  registers.write32(reg::kMtsBgctxThread0DmAssoc, 0);
  if (meta) {
    registers.write32(reg::kMtsIntctxThread1DmAssoc, 0);
    registers.write32(reg::kMtsBgctxThread1DmAssoc, 0);
  }
  // 3. Nothing in flight.
  if (!poll32(registers, time, reg::kBifStatusMmu, static_cast<uint32_t>(reg::kBifStatusMmu_MaskAll), 0)) [[unlikely]] return StartStopError::MmuBusy;
  if (!poll32(registers, time, reg::kBifpmStatusMmu, static_cast<uint32_t>(reg::kBifpmStatusMmu_MaskAll), 0)) [[unlikely]] return StartStopError::MmuBusy;
  if (!info.has(Feature::XtTopInfrastructure) &&
      !poll32(registers, time, reg::kBifReadsExtStatus, static_cast<uint32_t>(reg::kBifReadsExtStatus_MaskAll), 0)) [[unlikely]] {
    return StartStopError::ReadsPending;
  }
  if (!poll32(registers, time, reg::kBifpmReadsExtStatus, static_cast<uint32_t>(reg::kBifpmReadsExtStatus_MaskAll), 0)) [[unlikely]] {
    return StartStopError::ReadsPending;
  }
  if (!registers.poll64(reg::kSlcStatus1, reg::kSlcStatus1_MaskAll, 0, time, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] return StartStopError::SlcBusy;
  if (vendor_additions && info.value(Feature::SlcBanks) == 4 &&
      !registers.poll64(reg::kSlcStatus2, reg::kSlcStatus2_MaskAll, 0, time, kPollTimeoutUs, kPollIntervalUs)) [[unlikely]] {
    return StartStopError::SlcBusy;
  }
  // 4.
  if (!mars) {
    if (!poll32(registers, time, reg::kSlcIdle, slc_idle, slc_idle)) [[unlikely]] return StartStopError::SlcBusy;
    if (!poll32(registers, time, reg::kSidekickIdle, kSidekickIdleBusMask, kSidekickIdleBusMask)) [[unlikely]] return StartStopError::SidekickBusy;
  }
  // 5. A halted META thread skips the GARTEN wait.
  bool halted = false;
  if (meta) {
    uint32_t bhalt = 0;
    const StartStopError error = PvrRogueMetaSlavePort(registers, time).read(kMetaTxVecIntBhalt, &bhalt);
    if (error != StartStopError::None) [[unlikely]] return error;
    halted = bhalt != 0;
  }
  // 6.
  if (!halted) {
    if (meta || !mars) {
      const uint32_t garten = static_cast<uint32_t>(reg::kSidekickIdle_Garten.bit());
      if (!poll32(registers, time, reg::kSidekickIdle, garten, garten)) [[unlikely]] return StartStopError::ProcessorBusy;
    } else {
      const uint32_t idle = static_cast<uint32_t>(reg::kMarsIdle_Cpu.bit() | reg::kMarsIdle_MhSysarb0.bit());
      if (!poll32(registers, time, reg::kMarsIdle, idle, idle)) [[unlikely]] return StartStopError::ProcessorBusy;
    }
  }
  // 7.
  registers.write64(reg::kSoftReset, soft_reset_full_mask(info));
  return StartStopError::None;
}

}  // namespace hardware::pvr_rogue
