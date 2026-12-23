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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace egd = reg::egd;
namespace ni = reg::ni;
using namespace reset;

constexpr uint32_t kDma1Stride = 0x800;   // 10.8: DMA1 at 0xD800

template <typename... Fields>
constexpr uint32_t bits_of(Fields... fields) {
  return (fields.mask() | ...);
}

// 15.1: the GRBM_STATUS busy bits that mean "GFX".
constexpr uint32_t kEgGfxBusy = bits_of(eg::kGrbmStatus_PaBusy, eg::kGrbmStatus_ScBusy, eg::kGrbmStatus_ShBusy, eg::kGrbmStatus_SxBusy,
                                         eg::kGrbmStatus_TaBusy, eg::kGrbmStatus_VgtBusy, eg::kGrbmStatus_DbBusy, eg::kGrbmStatus_CbBusy,
                                         eg::kGrbmStatus_SpiBusy, eg::kGrbmStatus_VgtBusyNoDma);
constexpr uint32_t kNiGfxBusy = bits_of(ni::kGrbmStatus_PaBusy, ni::kGrbmStatus_ScBusy, ni::kGrbmStatus_ShBusy, ni::kGrbmStatus_SxBusy,
                                         ni::kGrbmStatus_TaBusy, ni::kGrbmStatus_VgtBusy, ni::kGrbmStatus_DbBusy, ni::kGrbmStatus_CbBusy,
                                         ni::kGrbmStatus_GdsBusy, ni::kGrbmStatus_SpiBusy, ni::kGrbmStatus_IaBusy,
                                         ni::kGrbmStatus_IaBusyNoDma);
constexpr uint32_t kCpBusy = bits_of(eg::kGrbmStatus_CfRqPending, eg::kGrbmStatus_PfRqPending, eg::kGrbmStatus_CpBusy,
                                      eg::kGrbmStatus_CpCoherencyBusy);
constexpr uint32_t kMcBusy = bits_of(eg::kSrbmStatus_McbBusy, eg::kSrbmStatus_McbNonDisplayBusy, eg::kSrbmStatus_MccBusy,
                                      eg::kSrbmStatus_McdBusy);

// 15.2 step 3: the GRBM soft-reset bits of the GFX blocks.
constexpr uint32_t kEgGfxReset = bits_of(eg::kGrbmSoftReset_SoftResetDb, eg::kGrbmSoftReset_SoftResetCb, eg::kGrbmSoftReset_SoftResetPa,
                                          eg::kGrbmSoftReset_SoftResetSc, eg::kGrbmSoftReset_SoftResetSpi, eg::kGrbmSoftReset_SoftResetSx,
                                          eg::kGrbmSoftReset_SoftResetSh, eg::kGrbmSoftReset_SoftResetTc, eg::kGrbmSoftReset_SoftResetTa,
                                          eg::kGrbmSoftReset_SoftResetVc, eg::kGrbmSoftReset_SoftResetVgt);
constexpr uint32_t kNiGfxReset = bits_of(ni::kGrbmSoftReset_SoftResetCb, ni::kGrbmSoftReset_SoftResetDb, ni::kGrbmSoftReset_SoftResetGds,
                                          ni::kGrbmSoftReset_SoftResetPa, ni::kGrbmSoftReset_SoftResetSc, ni::kGrbmSoftReset_SoftResetSpi,
                                          ni::kGrbmSoftReset_SoftResetSh, ni::kGrbmSoftReset_SoftResetSx, ni::kGrbmSoftReset_SoftResetTc,
                                          ni::kGrbmSoftReset_SoftResetTa, ni::kGrbmSoftReset_SoftResetVgt, ni::kGrbmSoftReset_SoftResetIa);

constexpr uint32_t kCpHalt = eg::kCpMeCntl_CpMeHalt.mask() | eg::kCpMeCntl_CpPfpHalt.mask();

void halt_cp(AmdEvergreenHardware& hw) { hw.mmio.write32(eg::kCpMeCntl, kCpHalt); }

void disable_dma(AmdEvergreenHardware& hw, uint32_t engine) {
  const uint32_t reg = eg::kDmaRbCntl + engine * kDma1Stride;
  hw.mmio.write32(reg, hw.mmio.read32(reg) & ~eg::kDmaRbCntl_DmaRbEnable.mask());
}

// 15.2 step 5: set the bits, read back, wait, clear them, read back.
void pulse(AmdEvergreenHardware& hw, uint32_t reg, uint32_t bits) {
  if (bits == 0) return;
  driver::IRegisterSpace& mmio = hw.mmio;
  uint32_t value = mmio.read32(reg) | bits;
  mmio.write32(reg, value);
  (void)mmio.read32(reg);   // 6.2: posted before the wait
  hw.time.delay_us(kSettleUs);
  value &= ~bits;
  mmio.write32(reg, value);
  (void)mmio.read32(reg);
}

}  // namespace

bool display_hung(AmdEvergreenHardware& hw) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t crtcs = hw.chip.crtc_count() < McSave::kMaxCrtcs ? hw.chip.crtc_count() : McSave::kMaxCrtcs;
  uint32_t candidates = 0;
  uint32_t count[McSave::kMaxCrtcs] = {};
  for (uint32_t i = 0; i < crtcs; ++i) {
    if (egd::kEvergreenCrtcControl_EvergreenCrtcMasterEn.take(mmio.read32(egd::kEvergreenCrtcControl + crtc_offset(i)))) {
      candidates |= 1u << i;
      count[i] = mmio.read32(egd::kEvergreenCrtcStatusHvCount + crtc_offset(i));
    }
  }
  for (uint32_t round = 0; round < kDisplayRounds && candidates != 0; ++round) {
    hw.time.delay_us(kDisplayRoundUs);
    for (uint32_t i = 0; i < crtcs; ++i) {
      if ((candidates & (1u << i)) == 0) continue;
      if (mmio.read32(egd::kEvergreenCrtcStatusHvCount + crtc_offset(i)) != count[i]) candidates &= ~(1u << i);
    }
  }
  return candidates != 0;
}

uint32_t check_soft_reset(AmdEvergreenHardware& hw) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const bool cayman = hw.chip.cayman_path();
  uint32_t mask = 0;
  const uint32_t grbm = mmio.read32(eg::kGrbmStatus);
  if (grbm & (cayman ? kNiGfxBusy : kEgGfxBusy)) mask |= kGfx;
  if (grbm & kCpBusy) mask |= kCp;
  if (eg::kGrbmStatus_GrbmEeBusy.take(grbm)) mask |= kGrbm | kGfx | kCp;

  const uint32_t srbm2 = mmio.read32(eg::kSrbmStatus2);
  if (!eg::kDmaStatusReg_DmaIdle.take(mmio.read32(eg::kDmaStatusReg)) || ni::kSrbmStatus2_DmaBusy.take(srbm2)) mask |= kDma;
  if (cayman && (!eg::kDmaStatusReg_DmaIdle.take(mmio.read32(eg::kDmaStatusReg + kDma1Stride)) || ni::kSrbmStatus2_Dma1Busy.take(srbm2))) {
    mask |= kDma1;
  }

  const uint32_t srbm = mmio.read32(eg::kSrbmStatus);
  if (srbm & (eg::kSrbmStatus_RlcRqPending.mask() | eg::kSrbmStatus_RlcBusy.mask())) mask |= kRlc;
  if (eg::kSrbmStatus_IhBusy.take(srbm)) mask |= kIh;
  if (eg::kSrbmStatus_SemBusy.take(srbm)) mask |= kSem;
  if (eg::kSrbmStatus_GrbmRqPending.take(srbm)) mask |= kGrbm;
  if (eg::kSrbmStatus_VmcBusy.take(srbm)) mask |= kVmc;
  if (srbm & kMcBusy) mask |= kMc;
  if (eg::kVmL2Status_L2Busy.take(mmio.read32(eg::kVmL2Status))) mask |= kVmc;
  if (display_hung(hw)) mask |= kDisplay;
  // A busy MC is taken to be busy, not hung.
  return mask & ~kMc;
}

bool reset_mask_covers_ring(uint32_t mask, amd_radeon::RingIndex ring) {
  switch (ring) {
    case amd_radeon::RingIndex::Gfx:
    case amd_radeon::RingIndex::Cp1:
    case amd_radeon::RingIndex::Cp2: return (mask & (kGfx | kCompute | kCp)) != 0;
    case amd_radeon::RingIndex::Dma0: return (mask & kDma) != 0;
    case amd_radeon::RingIndex::Dma1: return (mask & kDma1) != 0;
    default: return false;
  }
}

void soft_reset(AmdEvergreenHardware& hw, uint32_t mask, uint64_t vram_start, SoftResetReport* report) {
  *report = SoftResetReport{};
  if (mask == 0) return;
  driver::IRegisterSpace& mmio = hw.mmio;
  const bool cayman = hw.chip.cayman_path();
  // Step 1.
  if (cayman) {
    report->fault_addr[0] = mmio.read32(defs::kVmContext0ProtectionFaultAddr);
    report->fault_status[0] = mmio.read32(defs::kVmContext0ProtectionFaultStatus);
    report->fault_addr[1] = mmio.read32(defs::kVmContext1ProtectionFaultAddr);
    report->fault_status[1] = mmio.read32(defs::kVmContext1ProtectionFaultStatus);
  }
  halt_cp(hw);
  if (mask & kDma) disable_dma(hw, 0);
  if (cayman && (mask & kDma1)) disable_dma(hw, 1);
  hw.time.delay_us(kSettleUs);
  // Step 2.
  McSave save;
  mc_stop(hw, &save);
  report->mc_idle = wait_for_mc_idle(hw);
  // Steps 3 and 4.
  uint32_t grbm = 0, srbm = 0;
  if (mask & (kGfx | kCompute)) grbm |= cayman ? kNiGfxReset : kEgGfxReset;
  if (mask & kCp) {
    grbm |= eg::kGrbmSoftReset_SoftResetCp.mask() | eg::kGrbmSoftReset_SoftResetVgt.mask();
    srbm |= eg::kSrbmSoftReset_SoftResetGrbm.mask();
  }
  if (mask & kDma) srbm |= eg::kSrbmSoftReset_SoftResetDma.mask();
  if (cayman && (mask & kDma1)) srbm |= ni::kSrbmSoftReset_SoftResetDma1.mask();
  if (mask & kDisplay) srbm |= eg::kSrbmSoftReset_SoftResetDc.mask();
  if (mask & kRlc) srbm |= eg::kSrbmSoftReset_SoftResetRlc.mask();
  if (mask & kSem) srbm |= eg::kSrbmSoftReset_SoftResetSem.mask();
  if (mask & kIh) srbm |= eg::kSrbmSoftReset_SoftResetIh.mask();
  if (mask & kGrbm) srbm |= eg::kSrbmSoftReset_SoftResetGrbm.mask();
  if (mask & kVmc) srbm |= eg::kSrbmSoftReset_SoftResetVmc.mask();
  if ((mask & kMc) && !hw.chip.igp()) srbm |= eg::kSrbmSoftReset_SoftResetMc.mask();
  report->grbm_bits = grbm;
  report->srbm_bits = srbm;
  // Step 5.
  pulse(hw, eg::kGrbmSoftReset, grbm);
  pulse(hw, eg::kSrbmSoftReset, srbm);
  hw.time.delay_us(kSettleUs);
  // Step 6.
  mc_resume(hw, save, vram_start);
  hw.time.delay_us(kSettleUs);
}

bool clock_bypass(AmdEvergreenHardware& hw) {
  if (hw.chip.igp()) return true;
  driver::IRegisterSpace& mmio = hw.mmio;
  // The engine clock: SCLK_MUX_SEL = 1 (bypass) with SCLK_MUX_UPDATE, wait for SPLL_CHG_STATUS, drop the update bit.
  uint32_t spll = mmio.read32(eg::kCgSpllFuncCntl2);
  spll = (spll & ~eg::kCgSpllFuncCntl2_SclkMuxSel.mask()) | eg::kCgSpllFuncCntl2_SclkMuxSel.place(1) |
         eg::kCgSpllFuncCntl2_SclkMuxUpdate.mask();
  mmio.write32(eg::kCgSpllFuncCntl2, spll);
  const bool changed = mmio.poll32(eg::kCgSpllStatus, eg::kCgSpllStatus_SpllChgStatus.mask(), eg::kCgSpllStatus_SpllChgStatus.mask(),
                                   hw.time, defs::kUsecTimeout, 1);
  mmio.write32(eg::kCgSpllFuncCntl2, spll & ~eg::kCgSpllFuncCntl2_SclkMuxUpdate.mask());
  // The memory clock: MPLL_MCLK_SEL cleared.
  mmio.write32(eg::kMpllCntlMode, mmio.read32(eg::kMpllCntlMode) & ~eg::kMpllCntlMode_MpllMclkSel.mask());
  return changed;
}

PciResetResult pci_config_reset(AmdEvergreenHardware& hw, IAmdEvergreenPciFunction& pci) {
  driver::IRegisterSpace& mmio = hw.mmio;
  // Step 1 (the second Cayman DMA engine is not touched).
  halt_cp(hw);
  hw.time.delay_us(kSettleUs);
  disable_dma(hw, 0);
  mmio.write32(eg::kRlcCntl, 0);
  hw.time.delay_us(kSettleUs);
  // Step 2.
  (void)clock_bypass(hw);
  // Step 3.
  const bool master_off = pci.clear_bus_master();
  McSave save;
  mc_stop(hw, &save);
  (void)wait_for_mc_idle(hw);
  // Step 4.
  if (!master_off || !pci.config_reset()) [[unlikely]] return PciResetResult::ConfigFailed;
  // Step 5.
  const bool back = driver::IRegisterSpace::poll(hw.time, defs::kUsecTimeout, 1,
                                                 [&] { return mmio.read32(eg::kConfigMemsize) != 0xFFFFFFFFu; });
  if (!back) [[unlikely]] return PciResetResult::Timeout;
  return PciResetResult::Ok;
}

bool asic_reset(AmdEvergreenHardware& hw, IAmdEvergreenPciFunction& pci, const ResetOptions& options, ResetReport* report) {
  *report = ResetReport{};
  driver::IRegisterSpace& mmio = hw.mmio;
  if (options.hard) {
    report->pci_reset = true;
    report->pci_result = pci_config_reset(hw, pci);
    return report->pci_result == PciResetResult::Ok;
  }
  const bool cayman = hw.chip.cayman_path();
  report->first_mask = check_soft_reset(hw);
  if (report->first_mask != 0) {
    mmio.write32(defs::kBiosScratch3, mmio.read32(defs::kBiosScratch3) | defs::kBiosS3AsicGuiEngineHung);
  }
  report->soft_reset = report->first_mask != 0;
  soft_reset(hw, report->first_mask, options.vram_start, &report->soft);
  report->after_soft = check_soft_reset(hw);
  bool ok = true;
  if (report->after_soft != 0 && (cayman || options.hard_reset_option)) {
    report->pci_reset = true;
    report->pci_result = pci_config_reset(hw, pci);
    ok = report->pci_result == PciResetResult::Ok;
  } else if (report->after_soft != 0) {
    ok = false;
  }
  bool clear = true;
  if (!cayman) {
    report->final_mask = check_soft_reset(hw);
    clear = report->final_mask == 0;
    ok = ok && clear;
  }
  if (clear) {
    mmio.write32(defs::kBiosScratch3, mmio.read32(defs::kBiosScratch3) & ~defs::kBiosS3AsicGuiEngineHung);
    report->bios_flag_cleared = true;
  }
  return ok;
}

}  // namespace hardware::amd_evergreen
