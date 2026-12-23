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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

constexpr uint32_t kCrtcSamples = 10;
constexpr uint64_t kCrtcSampleUs = 100;
constexpr uint64_t kSpllWaitUs = 100'000;

uint32_t bit(const Field& f) { return f.mask(); }

void halt_engines(AmdR600Mmio& mmio, bool stop_dma) {
  mmio.write(r6::kCpMeCntl, r6::kCpMeCntl_CpMeHalt.mask() | (mmio.chip().r7xx() ? r6::kCpMeCntl_CpPfpHalt.mask() : 0));
  mmio.write(r6::kRlcCntl, 0);
  if (stop_dma) mmio.clear_bits(r6::kDmaRbCntl, r6::kDmaRbCntl_DmaRbEnable.mask());
  mmio.time().delay_us(kResetHaltDelayUs);
}

// 15.2 steps 5 and 6: set, read back, wait, clear, read back.
void pulse(AmdR600Mmio& mmio, uint32_t reg, uint32_t bits) {
  if (bits == 0) return;
  mmio.write(reg, mmio.read(reg) | bits);
  mmio.posting_read(reg);
  mmio.time().delay_us(kResetPulseUs);
  mmio.write(reg, mmio.read(reg) & ~bits);
  mmio.posting_read(reg);
}

uint32_t thermal_int_register(const AmdR600Chip& chip) {
  if (chip.r7xx()) return r6::kRv770CgThermalInt;
  return chip.is(Family::R600) ? 0 : r6::kCgThermalInt;
}

}  // namespace

bool crtc_hung(AmdR600Mmio& mmio, uint32_t crtc) {
  if (crtc > 1) [[unlikely]] return false;
  const uint32_t offset = crtc * display_reg::kCrtc2Offset;
  if ((mmio.read(display_reg::kD1CrtcControl + offset) & display_reg::kCrtcEn) == 0) return false;
  const uint32_t first = mmio.read(kD1CrtcStatusHvCount + offset);
  for (uint32_t i = 0; i < kCrtcSamples; ++i) {
    mmio.time().delay_us(kCrtcSampleUs);
    if (mmio.read(kD1CrtcStatusHvCount + offset) != first) return false;
  }
  return true;
}

AmdR600ResetMask detect_hang(AmdR600Mmio& mmio) {
  const AmdR600EngineBusy busy = read_engine_busy(mmio);
  AmdR600ResetMask mask;
  mask.gfx = busy.gfx;
  mask.cp = busy.cp;
  mask.grbm = busy.grbm;
  mask.dma = busy.dma;
  // SRBM_STATUS & 0x3F00 (MC busy) is normal activity: 15.1 says it is not reset, so it is not reported here either.
  mask.display = crtc_hung(mmio, 0) || crtc_hung(mmio, 1);
  return mask;
}

uint32_t grbm_reset_bits(const AmdR600Chip& chip, const AmdR600ResetMask& mask) {
  uint32_t bits = 0;
  if (mask.gfx) {
    bits |= bit(r6::kGrbmSoftReset_SoftResetDb) | bit(r6::kGrbmSoftReset_SoftResetCb) | bit(r6::kGrbmSoftReset_SoftResetPa) |
            bit(r6::kGrbmSoftReset_SoftResetSc) | bit(r6::kGrbmSoftReset_SoftResetSpi) | bit(r6::kGrbmSoftReset_SoftResetSx) |
            bit(r6::kGrbmSoftReset_SoftResetSh) | bit(r6::kGrbmSoftReset_SoftResetTc) | bit(r6::kGrbmSoftReset_SoftResetTa) |
            bit(r6::kGrbmSoftReset_SoftResetVc) | bit(r6::kGrbmSoftReset_SoftResetVgt);
    if (!chip.r7xx()) bits |= bit(r6::kGrbmSoftReset_SoftResetCr) | bit(r6::kGrbmSoftReset_SoftResetSmx);
  }
  if (mask.cp) bits |= bit(r6::kGrbmSoftReset_SoftResetCp) | bit(r6::kGrbmSoftReset_SoftResetVgt);
  return bits;
}

uint32_t srbm_reset_bits(const AmdR600Chip& chip, const AmdR600ResetMask& mask) {
  uint32_t bits = 0;
  if (mask.cp || mask.grbm) bits |= bit(r6::kSrbmSoftReset_SoftResetGrbm);
  if (mask.dma) bits |= chip.r7xx() ? bit(r6::kSrbmSoftReset_Rv770SoftResetDma) : bit(r6::kSrbmSoftReset_SoftResetDma);
  if (mask.rlc) bits |= bit(r6::kSrbmSoftReset_SoftResetRlc);
  if (mask.sem) bits |= bit(r6::kSrbmSoftReset_SoftResetSem);
  if (mask.ih) bits |= bit(r6::kSrbmSoftReset_SoftResetIh);
  if (mask.vmc) bits |= bit(r6::kSrbmSoftReset_SoftResetVmc);
  if (mask.mc && !chip.igp()) bits |= bit(r6::kSrbmSoftReset_SoftResetMc);
  return bits;
}

void set_hang_flag(AmdR600Mmio& mmio, bool hung) {
  (void)mmio.update(kBiosScratch3, kAtomS3AsicGuiEngineHung, hung ? kAtomS3AsicGuiEngineHung : 0);
}

AmdR600ResetResult soft_reset(AmdR600Mmio& mmio, const AmdR600ResetMask& mask, uint64_t vram_start) {
  AmdR600ResetResult result;
  set_hang_flag(mmio, true);                                   // step 1
  halt_engines(mmio, mask.dma);                                // step 2
  AmdR600McSave save;                                          // step 3
  mc_stop(mmio, &save);
  result.mc_idle = mmio.wait_mc_idle();
  const AmdR600Chip& chip = mmio.chip();
  result.grbm_bits = grbm_reset_bits(chip, mask);              // step 4
  result.srbm_bits = srbm_reset_bits(chip, mask);
  pulse(mmio, r6::kGrbmSoftReset, result.grbm_bits);           // step 5
  pulse(mmio, r6::kSrbmSoftReset, result.srbm_bits);           // step 6
  mmio.time().delay_us(kResetSettleUs);                        // step 7
  mc_resume(mmio, &save, vram_start);
  mmio.time().delay_us(kResetPulseUs);
  result.mc_timeouts = save.timeouts;
  return result;
}

const char* pci_reset_status_name(AmdR600PciResetStatus status) {
  switch (status) {
    case AmdR600PciResetStatus::Ok: return "ok";
    case AmdR600PciResetStatus::ConfigWriteFailed: return "configuration write failed";
    case AmdR600PciResetStatus::NoReturn: return "the chip did not come back from the reset";
  }
  return "unknown";
}

AmdR600PciResetStatus pci_config_reset(AmdR600Mmio& mmio, IAmdR600PciControl& pci, uint64_t timeout_us) {
  const AmdR600Chip& chip = mmio.chip();
  halt_engines(mmio, true);                                                                     // step 1
  if (chip.r7xx()) {                                                                            // step 2
    const uint32_t sel = r7::kCgSpllFuncCntl_2_SclkMuxSel.mask();
    uint32_t v = mmio.read(r7::kCgSpllFuncCntl_2);
    v = (v & ~sel) | r7::kCgSpllFuncCntl_2_SclkMuxSel.place(1);
    mmio.write(r7::kCgSpllFuncCntl_2, v);
    mmio.write(r7::kCgSpllFuncCntl_2, v | r7::kCgSpllFuncCntl_2_SclkMuxUpdate.mask());
    const uint64_t start = mmio.time().now_us();
    while ((mmio.read(r7::kCgSpllStatus) & r7::kCgSpllStatus_SpllChgStatus.mask()) == 0) {
      if (mmio.time().now_us() - start >= kSpllWaitUs) [[unlikely]] break;   // the reference goes on after its loop as well
      mmio.time().delay_us(1);
    }
    mmio.clear_bits(r7::kCgSpllFuncCntl_2, r7::kCgSpllFuncCntl_2_SclkMuxUpdate.mask());
    const bool rv7x0 = chip.is(Family::RV710) || chip.is(Family::RV730);
    mmio.clear_bits(r7::kMpllCntlMode, rv7x0 ? r7::kMpllCntlMode_Rv730MpllMclkSel.mask() : r7::kMpllCntlMode_MpllMclkSel.mask());
  }
  pci.set_bus_master(false);                                                                    // step 3
  AmdR600McSave save;
  mc_stop(mmio, &save);
  (void)mmio.wait_mc_idle();
  mmio.set_bits(r6::kBusCntl, r6::kBusCntl_VgaCoheSpecTimerDis.mask());                         // step 4
  mmio.posting_read(r6::kBifScratch0);
  if (!pci.config_write32(kPciResetOffset, kPciResetValue)) [[unlikely]] return AmdR600PciResetStatus::ConfigWriteFailed;   // step 5
  mmio.time().delay_us(kResetSettleUs);
  mmio.write(r6::kSrbmSoftReset, r6::kSrbmSoftReset_SoftResetBif.mask());                       // step 6
  mmio.time().delay_us(kResetSettleUs);
  mmio.write(r6::kSrbmSoftReset, 0);
  const uint64_t start = mmio.time().now_us();                                                  // step 7
  while (mmio.read(r6::kConfigMemsize) == 0xFFFFFFFFu) {
    if (mmio.time().now_us() - start >= timeout_us) [[unlikely]] return AmdR600PciResetStatus::NoReturn;
    mmio.time().delay_us(1);
  }
  return AmdR600PciResetStatus::Ok;
}

int32_t decode_rv6xx_temperature(uint32_t asic_t) {
  const int32_t t = static_cast<int32_t>(asic_t & 0x1FF);
  return ((asic_t & 0x100) != 0 ? t - 512 : t) * 1000;
}

int32_t decode_r7xx_temperature(uint32_t asic_t) {
  const uint32_t t = asic_t & 0x3FF;
  int32_t half;
  if (t & 0x200) {
    half = 255;
  } else if (t & 0x100) {
    half = static_cast<int32_t>(t & 0x1FF) - 512;
  } else {
    half = static_cast<int32_t>(t & 0xFF);
  }
  return half * 1000 / 2;
}

bool read_temperature(AmdR600Mmio& mmio, int32_t* millicelsius) {
  const AmdR600Chip& chip = mmio.chip();
  if (chip.r7xx()) {
    *millicelsius = decode_r7xx_temperature(r7::kCgMultThermalStatus_AsicT.take(mmio.read(r7::kCgMultThermalStatus)));
    return true;
  }
  if (chip.is(Family::R600)) [[unlikely]] return false;
  *millicelsius = decode_rv6xx_temperature(r6::kCgThermalStatus_AsicT.take(mmio.read(r6::kCgThermalStatus)));
  return true;
}

bool set_thermal_limits(AmdR600Mmio& mmio, int32_t low_celsius, int32_t high_celsius) {
  const uint32_t reg = thermal_int_register(mmio.chip());
  if (reg == 0) [[unlikely]] return false;
  auto clamp = [](int32_t v) { return static_cast<uint32_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); };
  const uint32_t fields = 0xFFu << 8 | 0xFFu << 16;
  (void)mmio.update(reg, fields, clamp(high_celsius) << 8 | clamp(low_celsius) << 16);
  return true;
}

}  // namespace hardware::amd_r600
