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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVce.hpp"

namespace hardware::amd_video {

namespace {

// Registers at the same dword on VCE 1.0, 2.0 and 3.x; the code names the 3.0 ones.
namespace c3 = reg::vce30;
constexpr bool same(reg::Reg a, reg::Reg b) { return a.dword == b.dword && a.segment == b.segment; }
static_assert(same(reg::vce10::kVceStatus, c3::kVceStatus) && same(reg::vce20::kVceStatus, c3::kVceStatus) &&
              same(reg::vce10::kVceVcpuCntl, c3::kVceVcpuCntl) && same(reg::vce20::kVceVcpuCntl, c3::kVceVcpuCntl) &&
              same(reg::vce10::kVceSoftReset, c3::kVceSoftReset) && same(reg::vce20::kVceSoftReset, c3::kVceSoftReset) &&
              same(reg::vce10::kVceVcpuCacheOffset0, c3::kVceVcpuCacheOffset0) &&
              same(reg::vce20::kVceVcpuCacheOffset0, c3::kVceVcpuCacheOffset0) &&
              same(reg::vce10::kVceVcpuCacheSize2, c3::kVceVcpuCacheSize2) && same(reg::vce10::kVceRbBaseLo, c3::kVceRbBaseLo) &&
              same(reg::vce20::kVceRbWptr2, c3::kVceRbWptr2) && same(reg::vce10::kVceRbSize2, c3::kVceRbSize2) &&
              same(reg::vce10::kVceClockGatingA, c3::kVceClockGatingA) && same(reg::vce20::kVceClockGatingB, c3::kVceClockGatingB));
static_assert(c3::kVceVcpuCacheSize0.dword == c3::kVceVcpuCacheOffset0.dword + 1 &&
              c3::kVceVcpuCacheOffset2.dword == c3::kVceVcpuCacheOffset0.dword + 4);

// The registers whose dword differs between the versions.
struct VceRegs {
  reg::Reg uenc_gating, uenc_reg_gating, lmi_ctrl, lmi_cache_ctrl, lmi_swap, lmi_swap1, lmi_vm_ctrl, lmi_ctrl2, lmi_status, sys_int_en, bar;
  bool has_lmi_status, has_bar;
};
constexpr VceRegs kVce10{reg::vce10::kVceUencClockGating, reg::vce10::kVceUencRegClockGating, reg::vce10::kVceLmiCtrl,
                         reg::vce10::kVceLmiCacheCtrl,    reg::vce10::kVceLmiSwapCntl,        reg::vce10::kVceLmiSwapCntl1,
                         reg::vce10::kVceLmiVmCtrl,       reg::vce10::kVceLmiCtrl2,           reg::vce10::kVceLmiStatus,
                         reg::vce10::kVceSysIntEn,        reg::Reg{},                         true,
                         false};
constexpr VceRegs kVce20{reg::vce20::kVceUencClockGating, reg::vce20::kVceUencRegClockGating, reg::vce20::kVceLmiCtrl,
                         reg::vce20::kVceLmiCacheCtrl,    reg::vce20::kVceLmiSwapCntl,        reg::vce20::kVceLmiSwapCntl1,
                         reg::vce20::kVceLmiVmCtrl,       reg::vce20::kVceLmiCtrl2,           reg::vce20::kVceLmiStatus,
                         reg::vce20::kVceSysIntEn,        reg::vce20::kVceLmiVcpuCache40bitBar, true,
                         true};
constexpr VceRegs kVce30{c3::kVceUencClockGating, c3::kVceUencRegClockGating, c3::kVceLmiCtrl,    c3::kVceLmiCacheCtrl,
                         c3::kVceLmiSwapCntl,     c3::kVceLmiSwapCntl1,       c3::kVceLmiVmCtrl,  c3::kVceLmiCtrl2,
                         reg::Reg{},              c3::kVceSysIntEn,           c3::kVceLmiVcpuCache40bitBar, false,
                         true};
const VceRegs& regs_of(VceModel model) {
  if (model == VceModel::Vce10) return kVce10;
  if (model == VceModel::Vce20) return kVce20;
  return kVce30;
}

constexpr reg::Reg window_offset(uint32_t i) { return reg::Reg{c3::kVceVcpuCacheOffset0.dword + 2 * i, 0, false}; }
constexpr reg::Reg window_size(uint32_t i) { return reg::Reg{c3::kVceVcpuCacheOffset0.dword + 2 * i + 1, 0, false}; }

constexpr uint32_t kClkEn = c3::kVceVcpuCntl_ClkEn.mask();
constexpr uint32_t kStoneyCntlBits = 0x200001u;             // CLK_EN and bit 21 (Stoney and later)
constexpr uint32_t kStallArbUmc = 0x100;                    // VCE_LMI_CTRL2.STALL_ARB_UMC
constexpr uint32_t kTrapEn = c3::kVceSysIntEn_VceSysIntTrapInterruptEn.mask();
constexpr uint32_t kFwDone = reg::vce10::kVceFwRegStatus_Done.mask(), kFwPass = reg::vce10::kVceFwRegStatus_Pass.mask(),
                   kFwBusy = reg::vce10::kVceFwRegStatus_Busy.mask();

constexpr uint32_t kFwAttempts = 10, kFwPolls = 100, kFwPollUs = 10'000, kEcpuPulseUs = 10'000, kEcpuResetUs = 100'000;
constexpr uint32_t kSignatureReads = 10, kSignatureReadUs = 10'000;
constexpr uint32_t kIdleReads = 1000, kIdleReadUs = 10'000;   // 10 x 100 polls 10 ms apart
constexpr uint32_t kLmiCleanReads = 100, kLmiCleanReadUs = 1000;

}  // namespace

EngineStatus AmdVideoVce::finish() {
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVce::check(const AmdVideoVceConfig& c) const {
  if (c.model != VceModel::Vce10 && c.model != VceModel::Vce20 && c.model != VceModel::Vce30) [[unlikely]] return EngineStatus::Unsupported;
  if (c.model == VceModel::Vce30 && vce_three_bars(c.chip)) [[unlikely]] return EngineStatus::Unsupported;
  if (c.layout.buffer_bytes == 0 || c.layout.bar != static_cast<uint32_t>(c.buffer >> 8)) [[unlikely]] return EngineStatus::BadConfig;
  const uint32_t max_rings = c.model == VceModel::Vce30 ? 3 : 2;
  if (c.rings < 2 || c.rings > max_rings) [[unlikely]] return EngineStatus::BadConfig;
  for (uint32_t i = 0; i < c.rings; ++i) {
    const AmdVideoVceConfig::Ring& r = c.ring[i];
    if (r.bytes < 64 || (r.bytes & 63) != 0 || (r.address & 63) != 0 || r.wptr >= r.bytes / 4) [[unlikely]] return EngineStatus::BadConfig;
  }
  if (c.model == VceModel::Vce30) {
    if ((c.harvest & (kVceHarvestPipe0 | kVceHarvestPipe1)) == (kVceHarvestPipe0 | kVceHarvestPipe1)) [[unlikely]] return EngineStatus::BadConfig;
    const uint32_t pipes_needed = (c.harvest & kVceHarvestPipe1) != 0 ? 1 : 2;
    if (c.layout.pipes < pipes_needed) [[unlikely]] return EngineStatus::BadConfig;
  } else if (c.harvest != 0 || c.layout.pipes != 1) [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  if (c.model == VceModel::Vce10 &&
      c.layout.window[0][0].offset_register != static_cast<uint32_t>(c.buffer + c.layout.window[0][0].offset)) [[unlikely]] {
    return EngineStatus::BadConfig;   // the absolute windows were computed for another buffer
  }
  return EngineStatus::Ok;
}

void AmdVideoVce::program_rings(const AmdVideoVceConfig& c) {
  const reg::Reg sets[3][5] = {
      {c3::kVceRbRptr, c3::kVceRbWptr, c3::kVceRbBaseLo, c3::kVceRbBaseHi, c3::kVceRbSize},
      {c3::kVceRbRptr2, c3::kVceRbWptr2, c3::kVceRbBaseLo2, c3::kVceRbBaseHi2, c3::kVceRbSize2},
      {c3::kVceRbRptr3, c3::kVceRbWptr3, c3::kVceRbBaseLo3, c3::kVceRbBaseHi3, c3::kVceRbSize3},
  };
  for (uint32_t i = 0; i < c.rings; ++i) {
    const AmdVideoVceConfig::Ring& r = c.ring[i];
    regs_.write(sets[i][0], r.wptr);
    regs_.write(sets[i][1], r.wptr);
    regs_.write(sets[i][2], static_cast<uint32_t>(r.address));
    regs_.write(sets[i][3], static_cast<uint32_t>(r.address >> 32));
    regs_.write(sets[i][4], r.bytes / 4);
  }
}

void AmdVideoVce::clock_gating_and_lmi(const AmdVideoVceConfig& c, uint32_t clock_gating_b) {
  const VceRegs& r = regs_of(c.model);
  regs_.clear_bits(c3::kVceClockGatingA, 1u << 16);
  (void)regs_.update(r.uenc_gating, kVceUencGatingMask, kVceUencGatingValue);
  regs_.set_bits(r.uenc_reg_gating, 0x3F);
  regs_.write(c3::kVceClockGatingB, clock_gating_b);
}

void AmdVideoVce::program_windows(const AmdVideoVceConfig& c, uint32_t pipe) {
  for (uint32_t i = 0; i < 3; ++i) {
    regs_.write(window_offset(i), c.layout.window[pipe][i].offset_register);
    regs_.write(window_size(i), c.layout.window[pipe][i].size_register);
  }
}

EngineStatus AmdVideoVce::validate_signature(uint32_t keyselect) {
  namespace v = reg::vce10;
  regs_.write(v::kVceLmiFwStartKeysel, keyselect);
  uint32_t value = 0;
  bool done = false;
  for (uint32_t i = 0; i < kSignatureReads && !done; ++i) {
    time_.delay_us(kSignatureReadUs);
    value = regs_.read(v::kVceFwRegStatus);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    done = (value & kFwDone) != 0;
  }
  if (!done) [[unlikely]] return EngineStatus::FirmwareTimeout;
  if ((value & kFwPass) == 0) [[unlikely]] return EngineStatus::FirmwareRejected;
  for (uint32_t i = 0; i < kSignatureReads; ++i) {
    time_.delay_us(kSignatureReadUs);
    value = regs_.read(v::kVceFwRegStatus);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if ((value & kFwBusy) == 0) return EngineStatus::Ok;
  }
  return EngineStatus::FirmwareTimeout;
}

bool AmdVideoVce::firmware_loaded() {
  for (uint32_t attempt = 0; attempt < kFwAttempts; ++attempt) {
    if (wait_any(regs_, time_, c3::kVceStatus, kVceStatusFwLoaded, kFwPolls, kFwPollUs)) return true;
    if (regs_.fault()) [[unlikely]] return false;
    regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu);
    time_.delay_us(kEcpuPulseUs);
    regs_.clear_bits(c3::kVceSoftReset, kVceSoftEcpu);
    time_.delay_us(kEcpuPulseUs);
  }
  return false;
}

EngineStatus AmdVideoVce::start(const AmdVideoVceConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  regs_.clear_fault();
  if (c.model == VceModel::Vce10) return start_10(c);
  if (c.model == VceModel::Vce20) return start_20(c);
  return start_30(c);
}

EngineStatus AmdVideoVce::start_10(const AmdVideoVceConfig& c) {
  namespace v = reg::vce10;
  const VceRegs& r = kVce10;
  regs_.set_bits(c3::kVceStatus, 1);                                         // 1
  const uint32_t keysel = regs_.read(v::kVceLmiFwStartKeysel);               // 2: mc_resume
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (keysel != 0) {
    regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);                             // validated before: a second validation fails
  } else {
    clock_gating_and_lmi(c, 0);
    regs_.set_bits(v::kVceLmiFwPeriodicCtrl, 4);
    regs_.write(r.lmi_ctrl, kVceLmiCtrl);
    regs_.clear_bits(r.lmi_cache_ctrl, 1);
    regs_.write(r.lmi_swap, 0);
    regs_.write(r.lmi_swap1, 0);
    regs_.write(r.lmi_vm_ctrl, 0);
    regs_.write(v::kVceVcpuScratch7, 16);                                    // sessions (AMDGPU_MAX_VCE_HANDLES)
    program_windows(c, 0);
    regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);
    const EngineStatus validated = validate_signature(c.keyselect);          // 3
    if (validated != EngineStatus::Ok) [[unlikely]] {
      regs_.write(c3::kVceStatus, 0);
      return validated;
    }
  }
  program_rings(c);                                                          // 4
  regs_.set_bits(c3::kVceVcpuCntl, kClkEn);                                  // 5
  regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu | kVceSoftFme);             // 6
  time_.delay_us(kEcpuResetUs);
  regs_.clear_bits(c3::kVceSoftReset, kVceSoftEcpu | kVceSoftFme);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!firmware_loaded()) [[unlikely]] {                                     // 7
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.clear_bits(c3::kVceVcpuCntl, kClkEn);
    regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu | kVceSoftFme);
    regs_.write(c3::kVceStatus, 0);
    return EngineStatus::BootTimeout;
  }
  regs_.write(c3::kVceStatus, 0);                                            // 8
  return finish();
}

EngineStatus AmdVideoVce::start_20(const AmdVideoVceConfig& c) {
  const VceRegs& r = kVce20;
  regs_.set_bits(c3::kVceStatus, 1);                                         // 1
  (void)regs_.update(c3::kVceClockGatingA, 0xFFF, 4u << 4);                  // 2
  regs_.set_bits(c3::kVceClockGatingA, 0x40000);
  (void)regs_.update(r.uenc_gating, 0xFFF, 4u << 4);
  regs_.set_bits(c3::kVceClockGatingB, 0x10);
  regs_.clear_bits(c3::kVceClockGatingB, 0x100000);
  regs_.write(reg::vce20::kVceCgttClkOverride, 7);                           // 3
  clock_gating_and_lmi(c, 0xF7);                                             // 4: mc_resume
  regs_.write(r.lmi_ctrl, kVceLmiCtrl);
  regs_.clear_bits(r.lmi_cache_ctrl, 1);
  regs_.write(r.lmi_swap, 0);
  regs_.write(r.lmi_swap1, 0);
  regs_.write(r.lmi_vm_ctrl, 0);
  regs_.set_bits(c3::kVceVcpuCntl, 0x00100000);
  regs_.write(r.bar, c.layout.bar);
  program_windows(c, 0);
  regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);
  regs_.set_bits(r.sys_int_en, kTrapEn);
  program_rings(c);                                                          // 5
  regs_.set_bits(c3::kVceVcpuCntl, kClkEn);                                  // 6
  regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu);                           // 7
  time_.delay_us(kEcpuResetUs);
  regs_.clear_bits(c3::kVceSoftReset, kVceSoftEcpu);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!firmware_loaded()) [[unlikely]] {                                     // 8
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.clear_bits(c3::kVceVcpuCntl, 0x80001);
    regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu);
    regs_.write(c3::kVceStatus, 0);
    return EngineStatus::BootTimeout;
  }
  regs_.clear_bits(c3::kVceStatus, 1);                                       // 9
  return finish();
}

EngineStatus AmdVideoVce::start_30(const AmdVideoVceConfig& c) {
  const VceRegs& r = kVce30;
  bool rings_done = false;
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    if ((c.harvest & (pipe == 0 ? kVceHarvestPipe0 : kVceHarvestPipe1)) != 0) continue;
    if (!platform_.select_vce_pipe(pipe)) [[unlikely]] return EngineStatus::RegisterFault;
    if (!rings_done) {                                                       // 1: the first running pipe programs the shared rings
      program_rings(c);
      rings_done = true;
    }
    clock_gating_and_lmi(c, 0x1FF);                                          // 2: mc_resume
    regs_.write(r.lmi_ctrl, kVceLmiCtrl);
    regs_.clear_bits(r.lmi_cache_ctrl, 1);
    regs_.write(r.lmi_swap, 0);
    regs_.write(r.lmi_swap1, 0);
    regs_.write(r.lmi_vm_ctrl, 0);
    regs_.set_bits(c3::kVceVcpuCntl, 0x00100000);
    regs_.write(r.bar, c.layout.bar);
    program_windows(c, pipe);
    regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);
    regs_.set_bits(r.sys_int_en, kTrapEn);
    regs_.set_bits(c3::kVceStatus, c3::kVceStatus_JobBusy.mask());           // 3
    regs_.set_bits(c3::kVceVcpuCntl, kClkEn);                                // 4
    regs_.clear_bits(c3::kVceSoftReset, kVceSoftEcpu);                       // 5
    time_.delay_us(kEcpuResetUs);
    const bool loaded = !regs_.fault() && firmware_loaded();                 // 6
    if (!loaded) [[unlikely]] {
      const bool fault = regs_.fault();
      stop_30_pipe(c.chip);
      platform_.restore_vce_pipe();
      // The pipe started before this one is stopped again too: a failed start leaves nothing running.
      if (pipe == 1 && (c.harvest & kVceHarvestPipe0) == 0 && platform_.select_vce_pipe(0)) {
        stop_30_pipe(c.chip);
        platform_.restore_vce_pipe();
      }
      return fault ? EngineStatus::RegisterFault : EngineStatus::BootTimeout;
    }
    regs_.clear_bits(c3::kVceStatus, c3::kVceStatus_JobBusy.mask());         // 7
    platform_.restore_vce_pipe();
  }
  return finish();
}

void AmdVideoVce::stop_30_pipe(Chip chip) {
  regs_.clear_bits(c3::kVceVcpuCntl, vce_three_bars(chip) ? kStoneyCntlBits : kClkEn);
  regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu);
  regs_.write(c3::kVceStatus, 0);
}

EngineStatus AmdVideoVce::stop_10_20(VceModel model) {
  const VceRegs& r = regs_of(model);
  if (!wait_any(regs_, time_, r.lmi_status, 0x337F, kIdleReads, kIdleReadUs)) [[unlikely]] {
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  }
  bool idle = false;
  for (uint32_t i = 0; i < kIdleReads && !idle; ++i) {
    idle = !platform_.vce_busy();
    if (!idle && i + 1 < kIdleReads) time_.delay_us(kIdleReadUs);
  }
  if (!idle) [[unlikely]] return EngineStatus::Busy;
  regs_.set_bits(r.lmi_ctrl2, kStallArbUmc);
  (void)wait_any(regs_, time_, r.lmi_status, 0x240, kLmiCleanReads, kLmiCleanReadUs);   // a timeout here is not an error (7.5)
  if (model == VceModel::Vce10) {
    regs_.clear_bits(c3::kVceVcpuCntl, kClkEn);
    regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu | kVceSoftFme);
  } else {
    regs_.clear_bits(c3::kVceVcpuCntl, 0x80001);
    regs_.set_bits(c3::kVceSoftReset, kVceSoftEcpu);
  }
  regs_.write(c3::kVceStatus, 0);
  return finish();
}

EngineStatus AmdVideoVce::stop(const AmdVideoVceConfig& c) {
  regs_.clear_fault();
  if (c.model == VceModel::Vce10 || c.model == VceModel::Vce20) return stop_10_20(c.model);
  if (c.model != VceModel::Vce30) [[unlikely]] return EngineStatus::Unsupported;
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    if ((c.harvest & (pipe == 0 ? kVceHarvestPipe0 : kVceHarvestPipe1)) != 0) continue;
    if (!platform_.select_vce_pipe(pipe)) [[unlikely]] return EngineStatus::RegisterFault;
    stop_30_pipe(c.chip);
    platform_.restore_vce_pipe();
  }
  return finish();
}

}  // namespace hardware::amd_video
