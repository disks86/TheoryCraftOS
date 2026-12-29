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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

constexpr uint64_t kResetDelayUs = 50;          // 15.6
constexpr uint64_t kMemsizeSettleUs = 100;      // 15.6 PCI reset step 6
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// 5.2: GRBM_STATUS bits of the graphics pipeline (PA 25, SC 24, BCI 23, SX 20, TA 14, VGT 17, DB 26, CB 30, GDS 15, SPI 22, IA 19, IA no-DMA 18)
// and of the CP (CP 29, CP_COHERENCY 28, CF_RQ_PENDING 7, PF_RQ_PENDING 8). The same positions on both generations.
constexpr uint32_t kGrbmGfxBusy = 1u << 25 | 1u << 24 | 1u << 23 | 1u << 20 | 1u << 14 | 1u << 17 | 1u << 26 | 1u << 30 | 1u << 15 |
                                  1u << 22 | 1u << 19 | 1u << 18;
constexpr uint32_t kGrbmCpBusy = 1u << 29 | 1u << 28 | 1u << 7 | 1u << 8;
static_assert(kGrbmGfxBusy == (g6::kGrbmStatus_PaBusy.mask() | g6::kGrbmStatus_ScBusy.mask() | g6::kGrbmStatus_BciBusy.mask() |
                               g6::kGrbmStatus_SxBusy.mask() | g6::kGrbmStatus_TaBusy.mask() | g6::kGrbmStatus_VgtBusy.mask() |
                               g6::kGrbmStatus_DbBusy.mask() | g6::kGrbmStatus_CbBusy.mask() | g6::kGrbmStatus_GdsBusy.mask() |
                               g6::kGrbmStatus_SpiBusy.mask() | g6::kGrbmStatus_IaBusy.mask() | g6::kGrbmStatus_IaBusyNoDma.mask()));
static_assert(kGrbmCpBusy == (g7::kGrbmStatus_CpBusy.mask() | g7::kGrbmStatus_CpCoherencyBusy.mask() |
                              g7::kGrbmStatus_Me0pipe0CfRqPending.mask() | g7::kGrbmStatus_Me0pipe0PfRqPending.mask()));
// SRBM_STATUS (5.2): GRBM request pending 5, VMC 8, MCB 9, MCB non-display 10, MCC 11, MCD 12, SEM 14, IH 17.
constexpr uint32_t kSrbmMcBusy = 1u << 9 | 1u << 10 | 1u << 11 | 1u << 12;

// 15.6 PCI reset step 7: GMCON_PGFSM_WRITE data and GMCON_PGFSM_CONFIG words.
struct PgfsmGroup {
  uint32_t data, config;
};
constexpr PgfsmGroup kGmconPgfsm[] = {
    {0x00000000, 0x200010FF}, {0x00000000, 0x300010FF}, {0x00210000, 0xA00010FF}, {0x00021003, 0xB00010FF},
    {0x00002B00, 0xC00010FF}, {0x00000000, 0xD00010FF}, {0x00420000, 0x100010FF}, {0x00120202, 0x500010FF},
    {0x003E3E36, 0x600010FF}, {0x00373F3E, 0x700010FF}, {0x003E1332, 0xE00010FF},
};
constexpr uint32_t kPgfsmTrailingZeros = 5;

bool gfx6(const ChipInfo& info) { return info.generation == Generation::Gfx6; }

void pulse(AmdSiRegisterAccess& access, uint32_t offset, uint32_t mask) {
  if (mask == 0) return;
  access.write(offset, access.read(offset) | mask);
  (void)access.read(offset);
  access.time().delay_us(kResetDelayUs);
  access.write(offset, access.read(offset) & ~mask);
  (void)access.read(offset);
}

// The halts of step 1 of both resets: CP (and MEC), the engines in `engines` (bit 0 / 1).
void halt_engines(AmdSiRegisterAccess& access, const ChipInfo& info, AmdSiCp& cp, uint32_t engines) {
  cp.halt_graphics(true);
  if (!gfx6(info)) cp.halt_compute(true);
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    if (engines & (1u << e)) stop_dma_engine(access, e);
  }
}

}  // namespace

HangStatus read_hang_status(AmdSiRegisterAccess& access) {
  HangStatus s;
  const bool six = access.generation() == Generation::Gfx6;
  s.grbm_status = access.read(g6::kGrbmStatus);
  s.grbm_status2 = access.read(g6::kGrbmStatus2);
  s.srbm_status = access.read(g6::kSrbmStatus);
  s.srbm_status2 = access.read(six ? g6::kSrbmStatus2 : g7::kSrbmStatus2);
  s.vm_l2_status = access.read(g6::kVmL2Status);
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    s.dma_status[e] = access.read((six ? g6::kDmaStatusReg : g7::kSdma0StatusReg) + kDmaEngineStride * e);
  }
  return s;
}
static_assert(g6::kGrbmStatus == g7::kGrbmStatus && g6::kGrbmStatus2 == g7::kGrbmStatus2 && g6::kSrbmStatus == g7::kSrbmStatus &&
              g6::kVmL2Status == g7::kVmL2Status);

uint32_t detect_hangs(Generation generation, const HangStatus& s) {
  const uint32_t rlc_busy = generation == Generation::Gfx6 ? g6::kGrbmStatus2_RlcBusy.mask() : g7::kGrbmStatus2_RlcBusy.mask();
  uint32_t hangs = 0;
  hangs |= (s.grbm_status & kGrbmGfxBusy) != 0 ? kHangGfx : 0;
  hangs |= (s.grbm_status & kGrbmCpBusy) != 0 ? kHangCp : 0;
  hangs |= (s.grbm_status2 & rlc_busy) != 0 ? kHangRlc : 0;
  hangs |= ((s.dma_status[0] & 1) == 0 || (s.srbm_status2 & (1u << 5)) != 0) ? kHangDma0 : 0;
  hangs |= ((s.dma_status[1] & 1) == 0 || (s.srbm_status2 & (1u << 6)) != 0) ? kHangDma1 : 0;
  hangs |= (s.srbm_status & g6::kSrbmStatus_IhBusy.mask()) != 0 ? kHangIh : 0;
  hangs |= (s.srbm_status & g6::kSrbmStatus_SemBusy.mask()) != 0 ? kHangSem : 0;
  hangs |= (s.srbm_status & g6::kSrbmStatus_GrbmRqPending.mask()) != 0 ? kHangGrbm : 0;
  hangs |= ((s.srbm_status & g6::kSrbmStatus_VmcBusy.mask()) != 0 || (s.vm_l2_status & g6::kVmL2Status_L2Busy.mask()) != 0) ? kHangVmc : 0;
  hangs |= (s.srbm_status & kSrbmMcBusy) != 0 ? kHangMc : 0;
  return hangs == kHangMc ? 0 : hangs;   // MC busy alone is not a hang
}

ResetMasks reset_masks(const ChipInfo& info, uint32_t hangs) {
  ResetMasks m;
  const bool pipeline = (hangs & (kHangGfx | kHangCompute | kHangCp)) != 0;
  if (gfx6(info)) {
    if (pipeline) {
      m.grbm |= g6::kGrbmSoftReset_SoftResetCb.mask() | g6::kGrbmSoftReset_SoftResetDb.mask() | g6::kGrbmSoftReset_SoftResetGds.mask() |
                g6::kGrbmSoftReset_SoftResetPa.mask() | g6::kGrbmSoftReset_SoftResetSc.mask() | g6::kGrbmSoftReset_SoftResetBci.mask() |
                g6::kGrbmSoftReset_SoftResetSpi.mask() | g6::kGrbmSoftReset_SoftResetSx.mask() | g6::kGrbmSoftReset_SoftResetTc.mask() |
                g6::kGrbmSoftReset_SoftResetTa.mask() | g6::kGrbmSoftReset_SoftResetVgt.mask() | g6::kGrbmSoftReset_SoftResetIa.mask();
    }
    if (hangs & kHangCp) m.grbm |= g6::kGrbmSoftReset_SoftResetCp.mask() | g6::kGrbmSoftReset_SoftResetVgt.mask();
    if (hangs & kHangRlc) m.grbm |= g6::kGrbmSoftReset_SoftResetRlc.mask();
  } else {
    if (pipeline) m.grbm |= g7::kGrbmSoftReset_SoftResetCp.mask() | g7::kGrbmSoftReset_SoftResetGfx.mask();
    if (hangs & kHangRlc) m.grbm |= g7::kGrbmSoftReset_SoftResetRlc.mask();
  }
  // SRBM_SOFT_RESET: the same positions on both generations (5.2).
  if (hangs & (kHangCp | kHangGrbm)) m.srbm |= g6::kSrbmSoftReset_SoftResetGrbm.mask();
  if (hangs & kHangDma0) m.srbm |= g6::kSrbmSoftReset_SoftResetDma.mask();
  if (hangs & kHangDma1) m.srbm |= g6::kSrbmSoftReset_SoftResetDma1.mask();
  if (hangs & kHangDisplay) m.srbm |= g6::kSrbmSoftReset_SoftResetDc.mask();
  if (hangs & kHangSem) m.srbm |= g6::kSrbmSoftReset_SoftResetSem.mask();
  if (hangs & kHangIh) m.srbm |= g6::kSrbmSoftReset_SoftResetIh.mask();
  if (hangs & kHangVmc) m.srbm |= g6::kSrbmSoftReset_SoftResetVmc.mask();
  if ((hangs & kHangMc) && (gfx6(info) || !info.apu)) m.srbm |= g6::kSrbmSoftReset_SoftResetMc.mask();
  return m;
}
static_assert(g6::kSrbmSoftReset_SoftResetDma.mask() == g7::kSrbmSoftReset_SoftResetSdma.mask() &&
              g6::kSrbmSoftReset_SoftResetDma1.mask() == g7::kSrbmSoftReset_SoftResetSdma1.mask() &&
              g6::kSrbmSoftReset_SoftResetGrbm.mask() == g7::kSrbmSoftReset_SoftResetGrbm.mask() &&
              g6::kSrbmSoftReset_SoftResetMc.mask() == g7::kSrbmSoftReset_SoftResetMc.mask() &&
              g6::kSrbmSoftReset_SoftResetVmc.mask() == g7::kSrbmSoftReset_SoftResetVmc.mask());
static_assert(g6::kGrbmSoftReset == g7::kGrbmSoftReset && g6::kSrbmSoftReset == g7::kSrbmSoftReset);

SoftResetResult soft_reset(AmdSiRegisterAccess& access, const ChipInfo& info, uint32_t hangs, AmdSiRlc& rlc, AmdSiCp& cp,
                           IAmdSiDisplayStop* display, IAmdSiResetHooks* hooks) {
  SoftResetResult result;
  result.hangs = (hangs & kHangAll) == kHangMc ? 0 : hangs & kHangAll;
  if (result.hangs == 0) return result;
  result.masks = reset_masks(info, result.hangs);
  // Step 1.
  if (hooks) hooks->disable_gating();
  (void)rlc.stop();
  const uint32_t engines = ((result.hangs & kHangDma0) ? 1u : 0u) | ((result.hangs & kHangDma1) ? 2u : 0u);
  halt_engines(access, info, cp, engines);
  access.time().delay_us(kResetDelayUs);
  // Step 2.
  result.mc_stop = mc_stop(access, info, display);
  if (result.mc_stop == McMapStatus::NoDisplayStop || result.mc_stop == McMapStatus::DisplayStopFailed) [[unlikely]] return result;
  // Step 4.
  pulse(access, g6::kGrbmSoftReset, result.masks.grbm);
  pulse(access, g6::kSrbmSoftReset, result.masks.srbm);
  // Step 5.
  access.time().delay_us(kResetDelayUs);
  mc_resume(access, info, display);
  access.time().delay_us(kResetDelayUs);
  result.reset_done = true;
  return result;
}

const char* pci_reset_status_name(PciResetStatus status) {
  switch (status) {
    case PciResetStatus::Done: return "done";
    case PciResetStatus::DisplayStopFailed: return "display stop failed";
    case PciResetStatus::MemsizeTimeout: return "CONFIG_MEMSIZE time-out";
  }
  return "?";
}

PciResetResult pci_config_reset(AmdSiRegisterAccess& access, const ChipInfo& info, const IPciBus& pci, PciAddress address, AmdSiRlc& rlc,
                                AmdSiCp& cp, IAmdSiDisplayStop* display, IAmdSiResetHooks* hooks) {
  PciResetResult result;
  // Step 1.
  if (hooks) hooks->disable_gating();
  halt_engines(access, info, cp, (1u << kDmaEngineCount) - 1);
  (void)rlc.stop();
  access.time().delay_us(kResetDelayUs);
  const McMapStatus stopped = mc_stop(access, info, display);
  if (stopped == McMapStatus::NoDisplayStop || stopped == McMapStatus::DisplayStopFailed) [[unlikely]] {
    result.status = PciResetStatus::DisplayStopFailed;
    return result;
  }
  result.mc_idle = stopped == McMapStatus::Ok;

  // Step 2 (GFX6): engine clock to bypass, then the SPLL powered down.
  if (gfx6(info)) {
    access.update(g6::kCgSpllFuncCntl, g6::kCgSpllFuncCntl_SpllBypassEn.mask(), g6::kCgSpllFuncCntl_SpllBypassEn.mask());
    access.update(g6::kCgSpllFuncCntl2, g6::kCgSpllFuncCntl2_SpllCtlreqChg.mask(), g6::kCgSpllFuncCntl2_SpllCtlreqChg.mask());
    result.spll_changed = access.wait(g6::kSpllStatus, g6::kSpllStatus_SpllChgStatus.mask(), g6::kSpllStatus_SpllChgStatus.mask());
    access.update(g6::kCgSpllFuncCntl2, g6::kCgSpllFuncCntl2_SpllCtlreqChg.mask() | g6::kCgSpllFuncCntl2_SclkMuxUpdate.mask(), 0);
    access.update(g6::kMpllCntlMode, g6::kMpllCntlMode_MpllMclkSel.mask(), 0);
    access.update(g6::kSpllCntlMode, g6::kSpllCntlMode_SpllSwDirControl.mask(), g6::kSpllCntlMode_SpllSwDirControl.mask());
    access.update(g6::kCgSpllFuncCntl, g6::kCgSpllFuncCntl_SpllReset.mask(), g6::kCgSpllFuncCntl_SpllReset.mask());
    access.update(g6::kCgSpllFuncCntl, g6::kCgSpllFuncCntl_SpllSleep.mask(), g6::kCgSpllFuncCntl_SpllSleep.mask());
    access.update(g6::kSpllCntlMode, g6::kSpllCntlMode_SpllSwDirControl.mask(), 0);
  }
  // Step 3 (GFX7 APUs).
  const bool apu7 = !gfx6(info) && info.apu;
  uint32_t reng_execute = 0, misc = 0, misc3 = 0;
  if (apu7) {
    reng_execute = access.read(g7::kGmconRengExecute);
    misc = access.read(g7::kGmconMisc);
    misc3 = access.read(g7::kGmconMisc3);
    access.write(g7::kGmconRengExecute, reng_execute & ~g7::kGmconRengExecute_RengExecuteOnPwrUp.mask());
    access.write(g7::kGmconMisc, misc & ~(g7::kGmconMisc_RengExecuteOnRegUpdate.mask() | g7::kGmconMisc_StctrlStutterEn.mask()));
  }
  // Step 4: bus mastering off. Only the command half is written, so that no write-one-to-clear status bit is cleared by the way.
  const uint32_t command = pci.read32(address, kPciCommandOffset) & 0xFFFF;
  pci.write32(address, kPciCommandOffset, command & ~kPciCommandBusMaster);
  // Step 5.
  pci.write32(address, kPciConfigResetOffset, kPciConfigResetMagic);
  // Step 6 (GFX7).
  if (!gfx6(info)) {
    access.time().delay_us(kMemsizeSettleUs);
    bool back = false;
    for (uint32_t i = 0; i <= kRegisterTimeoutPolls; ++i) {
      if (access.read(g7::kConfigMemsize) != kAllOnes) {
        back = true;
        break;
      }
      access.time().delay_us(1);
    }
    if (!back) [[unlikely]] {
      result.status = PciResetStatus::MemsizeTimeout;
      return result;
    }
  }
  // Step 7 (GFX7 APUs).
  if (apu7) {
    constexpr uint32_t groups = sizeof(kGmconPgfsm) / sizeof(kGmconPgfsm[0]);
    for (uint32_t i = 0; i < groups; ++i) {
      access.write(g7::kGmconPgfsmWrite, kGmconPgfsm[i].data);
      access.write(g7::kGmconPgfsmConfig, kGmconPgfsm[i].config);
      if (i + 1 == groups) break;
      for (uint32_t z = 0; z < kPgfsmTrailingZeros; ++z) access.write(g7::kGmconPgfsmWrite, 0);
    }
    access.write(g7::kGmconMisc3, misc3);
    access.write(g7::kGmconMisc, misc);
    access.write(g7::kGmconRengExecute, reng_execute);
  }
  return result;
}


const char* full_reset_method_name(FullResetMethod method) {
  switch (method) {
    case FullResetMethod::None: return "none";
    case FullResetMethod::PciConfig: return "PCI configuration reset";
    case FullResetMethod::Baco: return "BACO";
  }
  return "unknown";
}

FullResetMethod full_reset_method(const ChipInfo& info, Chip chip, const FullResetFacts& facts) {
  if (info.apu) return FullResetMethod::None;
  if (info.generation == Generation::Gfx6) return FullResetMethod::PciConfig;
  const bool baco = facts.powerplay_active && !facts.virtual_function && !facts.entering_s3 &&
                    baco_supported(chip, facts.powerplay_baco_capability, facts.cc_bif_bx_fusestrap0);
  return baco ? FullResetMethod::Baco : FullResetMethod::PciConfig;
}

}  // namespace hardware::amd_si
