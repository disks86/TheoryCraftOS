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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

// The RSCC inside the GPU block on A8xx, and inside the `gmu` mapping elsewhere (section 4.1).
constexpr uint64_t kRsccInGpuBlock = 0x50000;
constexpr uint64_t kRsccInGmuWindow = 0x23000;
// The RSCC must reach its highest register the unit uses: TCS9 status on chips with ten TCSs, else the sequencer memory and TCS3.
constexpr uint64_t rscc_bytes_needed(bool extended) {
  return extended ? (uint64_t{reg::rscc::kRsccTcs9Drv0Status} + 4 + 1) * 4 : (uint64_t{reg::rscc::kRsccTcs3Drv0Status} + 4 + 1) * 4;
}

}  // namespace

AdrenoGmuRegisterSet register_set(const ChipInfo& chip) {
  using namespace reg::gmu;
  using namespace reg::gpu;
  AdrenoGmuRegisterSet s{};
  const Generation g = generation(chip);
  if (g == Generation::A8xx) {
    s.keepalive = kGmuGmuPwrColKeepaliveA8xx;
    s.preempt_keepalive = kGmuPwrColPreemptKeepaliveA8xx;
    s.rpmh_power_state = kGpuGmuCxGmuRpmhPowerStateA8xx;
    s.cx_fal_intf = kGpuGmuCxGmuCxFalIntfA8xx;
    s.cx_falnext_intf = kGpuGmuCxGmuCxFalnextIntfA8xx;
    s.log_address = kGmuGeneral8A8xx;
    s.log_write_index = kGmuGeneral9A8xx;
    s.chip_id = kGmuGeneral10A8xx;
    s.power_counter_enable = kGmuCxGmuPowerCounterEnableA8xx;
    s.power_counter_select_0 = kGmuCxGmuPowerCounterSelectXoclk0;
    s.power_counter_select_1 = kGmuCxGmuPowerCounterSelectXoclk1;
    s.xoclk0_low = kGmuCxGmuPowerCounterXoclk0LA8xx;
    s.xoclk0_high = kGmuCxGmuPowerCounterXoclk0HA8xx;
    s.always_on_low = kGmuAlwaysOnCounterLA8xx;
    s.always_on_high = kGmuAlwaysOnCounterHA8xx;
    s.gx_status = kGmuPwrClkStatus;
    s.gx_off_mask = 0x3;
    s.cp_sqe_cntl = kCpSqeCntlA8xx;
    s.cp_sqe_instr_base = kCpSqeInstrBaseA8xx;
    s.cp_aqe_instr_base_0 = kCpAqeInstrBase0A8xx;
    s.cp_crash_dump_script_base = kCpCrashDumpScriptBaseA8xx;
    s.cp_crash_dump_cntl = kCpCrashDumpCntlA8xx;
    s.cp_crash_dump_status = kCpCrashDumpStatusA8xx;
    s.cp_context_switch_cntl = 0x8c0;
    s.rbbm_gbif_halt = kRbbmGbifHaltA8xx;
    s.rbbm_gbif_halt_ack = kRbbmGbifHaltAckA8xx;
    s.rbbm_sw_reset_cmd = kRbbmSwResetCmdA8xx;
    s.rbbm_int_0_status = kRbbmInt0StatusA8xx;
    s.rbbm_status = kRbbmStatusA8xx;
    s.rbbm_clock_cntl_global = kRbbmClockCntlGlobalA8xx;
    s.rbbm_cgc_global_load_cmd = kRbbmCgcGlobalLoadCmdA8xx;
    s.rbbm_cgc_p2s_trig_cmd = kRbbmCgcP2sTrigCmdA8xx;
    s.rbbm_cgc_p2s_status = kRbbmCgcP2sStatusA8xx;
    s.rbbm_cgc_0_pc = kRbbmCgc0PcA8xx;
    return s;
  }
  // A6xx and A7xx share most offsets.
  s.keepalive = kGmuGmuPwrColKeepaliveA6xxA7xx;
  s.preempt_keepalive = kGmuPwrColPreemptKeepaliveA6xxA7xx;
  s.rpmh_power_state = kGpuGmuCxGmuRpmhPowerStateA6xx;
  s.cx_fal_intf = kGpuGmuCxGmuCxFalIntfA6xx;
  s.cx_falnext_intf = kGpuGmuCxGmuCxFalnextIntfA6xx;
  s.power_counter_enable = kGmuCxGmuPowerCounterEnable;
  s.power_counter_select_0 = kGmuCxGmuPowerCounterSelect0;
  s.power_counter_select_1 = kGmuCxGmuPowerCounterSelect1;
  s.xoclk0_low = kGmuCxGmuPowerCounterXoclk0L;
  s.xoclk0_high = kGmuCxGmuPowerCounterXoclk0H;
  s.always_on_low = is_a750_family(chip) ? kGmuCxAoCounterL : kGmuAlwaysOnCounterLA6xxA7xx;
  s.always_on_high = is_a750_family(chip) ? kGmuCxAoCounterH : kGmuAlwaysOnCounterHA6xxA7xx;
  s.cp_sqe_cntl = kCpSqeCntlA6xxA7xx;
  s.cp_sqe_instr_base = kCpSqeInstrBaseA6xxA7xx;
  s.cp_crash_dump_script_base = kCpCrashDumpScriptBaseA6xxA7xx;
  s.cp_crash_dump_cntl = kCpCrashDumpCntlA6xxA7xx;
  s.cp_crash_dump_status = kCpCrashDumpStatusA6xxA7xx;
  s.cp_context_switch_cntl = 0x8a0;
  s.rbbm_gbif_halt = kRbbmGbifHaltA6xxA7xx;
  s.rbbm_gbif_halt_ack = kRbbmGbifHaltAckA6xxA7xx;
  s.rbbm_sw_reset_cmd = kRbbmSwResetCmdA6xxA7xx;
  s.rbbm_int_0_status = kRbbmInt0StatusA6xxA7xx;
  s.rbbm_status = kRbbmStatusA6xxA7xx;
  if (g == Generation::A7xx) {
    s.log_address = kGmuGeneral8A7xx;
    s.log_write_index = kGmuGeneral9A7xx;
    s.chip_id = kGmuGeneral10A7xx;
    s.gx_status = kGmuSptpracPwrClkStatusA7xx;
    s.gx_off_mask = 0x3;
    s.rbbm_clock_cntl_global = kRbbmClockCntlGlobalA7xx;
    s.rbbm_cgc_global_load_cmd = kRbbmCgcGlobalLoadCmdA7xx;
    s.rbbm_cgc_p2s_trig_cmd = kRbbmCgcP2sTrigCmdA7xx;
    s.rbbm_cgc_p2s_status = kRbbmCgcP2sStatusA7xx;
    s.rbbm_cgc_0_pc = kRbbmCgc0PcA7xx;
  } else {
    s.log_address = kGpuGmuCxGmuPwrColCpMsg;
    s.log_write_index = kGpuGmuCxGmuPwrColCpResp;
    s.chip_id = kGmuHfiSfrAddr;
    s.gx_status = kGmuSptpracPwrClkStatusA6xx;
    s.gx_off_mask = 0xc0;
  }
  return s;
}

bool AdrenoGmuSubWindow::bind(driver::IRegisterSpace* inner, uint64_t offset, uint64_t length) {
  inner_ = nullptr;
  offset_ = length_ = 0;
  if (!inner || offset > inner->length() || length > inner->length() - offset) [[unlikely]] return false;
  inner_ = inner;
  offset_ = offset;
  length_ = length;
  return true;
}

uint64_t AdrenoGmuSubWindow::read(uint64_t offset, uint8_t bytes) {
  if (!inner_ || !inside(offset, bytes)) [[unlikely]] {
    __atomic_add_fetch(&bad_accesses_, 1, __ATOMIC_RELAXED);
    return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (bytes * 8)) - 1;
  }
  return inner_->read(offset_ + offset, bytes);
}

void AdrenoGmuSubWindow::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!inner_ || !inside(offset, bytes)) [[unlikely]] {
    __atomic_add_fetch(&bad_accesses_, 1, __ATOMIC_RELAXED);
    return;
  }
  inner_->write(offset_ + offset, bytes, value);
}

AdrenoGmuRegisterMap::Status AdrenoGmuRegisterMap::bind(const ChipInfo& chip, PowerControl power, const Spaces& spaces) {
  spaces_ = Spaces{};
  set_ = register_set(chip);
  (void)gmu_.bind(nullptr, 0, 0);
  (void)rscc_.bind(nullptr, 0, 0);
  if (!spaces.gpu) [[unlikely]] return Status::NoGpu;
  if (!spaces.gmu) [[unlikely]] return Status::NoGmu;
  if (!gmu_.bind(spaces.gmu, 0, spaces.gmu->length())) [[unlikely]] return Status::NoGmu;
  spaces_ = spaces;
  // The GMU registers every arrangement touches: wrapper chips still write the AO clock-gating registers through the window (section 15.12);
  // GMU and RGMU chips need everything from the ITCM up to the AO block.
  const uint32_t first = power == PowerControl::Wrapper ? reg::gmu::kGpuGmuAoGmuCgcModeCntl : reg::gmu::kGmuCm3ItcmStart;
  const uint32_t last = power == PowerControl::Wrapper ? reg::gmu::kGpuGmuAoGmuCgcHystCntl : reg::gmu::kGmuAoSpareCntl;
  const uint64_t first_byte = gmu_byte(first), last_byte = gmu_byte(last);
  if (uint64_t{first} * 4 < spaces.gmu_offset || first_byte >= spaces.gmu->length() || last_byte + 4 > spaces.gmu->length()) [[unlikely]] {
    spaces_ = Spaces{};
    (void)gmu_.bind(nullptr, 0, 0);
    return Status::GmuWindowTooSmall;
  }
  if (power != PowerControl::LegacyGmu && power != PowerControl::Gmu) return Status::Ok;   // wrapper and RGMU: no RSCC
  const uint64_t needed = rscc_bytes_needed(has_extended_rscc_tcs(chip));
  bool bound = false;
  switch (rscc_location(chip)) {
    case RsccLocation::Resource:
      if (!spaces.rscc) [[unlikely]] {
        spaces_ = Spaces{};
        (void)gmu_.bind(nullptr, 0, 0);
        return Status::NoRscc;
      }
      bound = needed <= spaces.rscc->length() && rscc_.bind(spaces.rscc, 0, spaces.rscc->length());
      break;
    case RsccLocation::GpuBlock:
      bound = spaces.gpu->length() >= kRsccInGpuBlock + needed && rscc_.bind(spaces.gpu, kRsccInGpuBlock, spaces.gpu->length() - kRsccInGpuBlock);
      break;
    case RsccLocation::GmuWindow:
      bound = spaces.gmu->length() >= kRsccInGmuWindow + needed && rscc_.bind(spaces.gmu, kRsccInGmuWindow, spaces.gmu->length() - kRsccInGmuWindow);
      break;
  }
  if (!bound) [[unlikely]] {
    spaces_ = Spaces{};
    (void)gmu_.bind(nullptr, 0, 0);
    return Status::RsccOutside;
  }
  return Status::Ok;
}

}  // namespace hardware::adreno_gmu
