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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

using namespace reg::gmu;

constexpr uint32_t kInterFrameCtrl = 0x9c40400;          // MIN_PASS_LENGTH 10000, NUM_PASS_SKIPS 1
constexpr uint32_t kHysteresis = 0x000a1680;             // 300 us main hysteresis, then 10 XO cycles
constexpr uint32_t kIfpcEnable = 1u << 0, kHmPowerCollapse = 1u << 1, kSptpracPowerControl = 1u << 2;
constexpr uint32_t kRpmhVotes = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11);
constexpr uint32_t kGdscFollowsSptprac = 1u << 11;
constexpr uint32_t kCxBusyIgnoringAhb = 1u << 23;

// A 64-bit counter read high / low / high until the high word repeats (bounded: a counter that never settles returns the last pair read).
uint64_t read_split(AdrenoGmuRegisterMap& map, bool gmu, uint32_t low, uint32_t high) {
  const auto read = [&](uint32_t reg) { return gmu ? map.gmu_read(reg) : map.gpu_read(reg); };
  uint32_t hi = read(high), lo = 0;
  for (uint32_t attempt = 0; attempt < 4; ++attempt) {
    lo = read(low);
    const uint32_t again = read(high);
    if (again == hi) break;
    hi = again;
  }
  return (uint64_t{hi} << 32) | lo;
}

}  // namespace

IdleLevel default_idle_level(const ChipInfo& chip) { return (chip.flags & kFlagIfpc) ? IdleLevel::Ifpc : IdleLevel::Active; }

void power_config(AdrenoGmuRegisterMap& map, const ChipInfo& chip, IdleLevel idle) {
  map.gmu_write(kGmuSysBusConfig, 1);
  map.gmu_write(kGmuIcacheConfig, 1);
  map.gmu_write(kGmuDcacheConfig, 1);
  if (generation(chip) != Generation::A6xx) return;   // the firmware configures the rest from HFI
  map.gmu_write(kGmuPwrColInterFrameCtrl, kInterFrameCtrl);
  if (idle == IdleLevel::Ifpc) {
    map.gmu_write(kGmuPwrColInterFrameHyst, kHysteresis);
    (void)map.gmu_update(kGmuPwrColInterFrameCtrl, kIfpcEnable | kHmPowerCollapse, kIfpcEnable | kHmPowerCollapse);
  }
  if (idle == IdleLevel::Ifpc || idle == IdleLevel::Sptp) {
    map.gmu_write(kGmuPwrColSptpracHyst, kHysteresis);
    (void)map.gmu_update(kGmuPwrColInterFrameCtrl, kIfpcEnable | kSptpracPowerControl, kIfpcEnable | kSptpracPowerControl);
  }
  (void)map.gmu_update(kGmuRpmhCtrl, kRpmhVotes, kRpmhVotes);
}

OobStatus legacy_gx_rail_on(AdrenoGmuRegisterMap& map, AdrenoGmuOob& oob, uint32_t top_gx_vote) {
  map.gmu_write(kGmuBootSlumberOption, 0);
  map.gmu_write(kGmuGxVoteIdx, top_gx_vote & 0xff);
  map.gmu_write(kGmuMxVoteIdx, (top_gx_vote >> 8) & 0xff);
  return oob.set(OobRequest::BootSlumber);
}

bool sptprac_enable(AdrenoGmuRegisterMap& map, driver::ITimeSource& time) {
  map.gmu_write(kGmuGxSptpracPowerControl, kSptpracPowerOn);
  return map.gmu_poll(kGmuSptpracPwrClkStatusA6xx, 0x38, 0x28, time, 100, 1);
}

bool sptprac_disable(AdrenoGmuRegisterMap& map, driver::ITimeSource& time) {
  (void)map.gmu_update(kGpuCcGxGdscr, kGdscFollowsSptprac, kGdscFollowsSptprac);
  map.gmu_write(kGmuGxSptpracPowerControl, kSptpracPowerOff);
  return map.gmu_poll(kGmuSptpracPwrClkStatusA6xx, 1u << 2, 1u << 2, time, 10'000, 100);
}

bool sptprac_is_on(AdrenoGmuRegisterMap& map) { return (map.gmu_read(kGmuSptpracPwrClkStatusA6xx) & ((1u << 2) | (1u << 4))) == 0; }

bool gx_is_on(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power) {
  if (power == PowerControl::Wrapper) return true;
  if (power == PowerControl::Rgmu) return (map.gmu_read(kGmuSptpracPwrClkStatusA6xx) & 0xc0) == 0;
  if (is_a850_family(chip)) {
    if (!map.has_cx_misc()) [[unlikely]] return true;
    using reg::cx_misc::kCxMiscGfxPwrClkStatus_GxClkOff;
    using reg::cx_misc::kCxMiscGfxPwrClkStatus_GxGdscPowerOff;
    const uint32_t off = kCxMiscGfxPwrClkStatus_GxGdscPowerOff.mask() | kCxMiscGfxPwrClkStatus_GxClkOff.mask();
    return (map.cx_misc_read(reg::cx_misc::kCxMiscGfxPwrClkStatus) & off) == 0;
  }
  return (map.gmu_read(map.set().gx_status) & map.set().gx_off_mask) == 0;
}

bool gpu_idle(AdrenoGmuRegisterMap& map) { return (map.gmu_read(kGpuGmuAoGpuCxBusyStatus) & kCxBusyIgnoringAhb) == 0; }

bool idle_level_reached(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, IdleLevel idle) {
  const IdleLevel expected = idle == IdleLevel::Sptp ? IdleLevel::Ifpc : idle;
  if (map.gmu_read(map.set().rpmh_power_state) != static_cast<uint32_t>(expected)) return false;
  return expected != IdleLevel::Ifpc || !gx_is_on(map, chip, power);
}

ClockGatingResult set_clock_gating(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, bool enable) {
  const Generation g = generation(chip);
  if (g == Generation::A6xx && !chip.clock_gating) return ClockGatingResult::Skipped;
  if (g == Generation::A8xx && (chip.chip == Chip::X285Family || chip.chip == Chip::X285 || chip.chip == Chip::A830)) {
    map.gpu_write(map.set().rbbm_cgc_0_pc, enable ? 0x702u : 0u);
  }
  map.gmu_write(kGpuGmuAoGmuCgcModeCntl, enable ? chip.cgc.mode : 0);
  map.gmu_write(kGpuGmuAoGmuCgcDelayCntl, enable ? chip.cgc.delay : 0);
  map.gmu_write(kGpuGmuAoGmuCgcHystCntl, enable ? chip.cgc.hyst : 0);
  if (chip.flags & kFlagWfiConfig) map.gmu_write(kGmuCxGmuWfiConfig, enable ? 3u : 0u);

  if (!chip.clock_gating) {
    // The A750 and every A8xx: the global load. A8xx disabling clears the GBIF clock-gating mode (KGSL); the next GMU boot sets it again.
    const AdrenoGmuRegisterSet& set = map.set();
    map.gpu_write(set.rbbm_clock_cntl_global, 1);
    map.gpu_write(set.rbbm_cgc_global_load_cmd, enable ? 1u : 0u);
    if (!enable) {
      if (g == Generation::A8xx) {
        const uint32_t config = map.gpu_read(reg::gpu::kGbifCxConfig);
        map.gpu_write(reg::gpu::kGbifCxConfig, config & ~(0x7u << 16));
      }
      return ClockGatingResult::Done;
    }
    map.gpu_write(set.rbbm_cgc_p2s_trig_cmd, 1);
    const bool done = map.gpu_poll(set.rbbm_cgc_p2s_status, 1, 1, time, 10, 1);
    map.gpu_write(set.rbbm_clock_cntl_global, 0);
    return done ? ClockGatingResult::Done : ClockGatingResult::Timeout;
  }

  const uint32_t target = enable ? clock_control_target(chip) : 0;
  if (map.gpu_read(reg::gpu::kRbbmClockCntl) == target) return ClockGatingResult::Unchanged;
  const bool sp_clock = !is_a610_family(chip) && g != Generation::A7xx;
  if (sp_clock) (void)map.gmu_update(kGpuGmuGxSptpracClockControl, 1, 0);
  for (const tables::RegisterValue& entry : chip.clock_gating->entries) map.gpu_write(entry.offset, enable ? entry.value : 0);
  if (sp_clock) (void)map.gmu_update(kGpuGmuGxSptpracClockControl, 1, 1);
  map.gpu_write(reg::gpu::kRbbmClockCntl, target);
  return ClockGatingResult::Done;
}

HaltReport halt_bus(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time, bool include_gx) {
  using namespace reg::gpu;
  HaltReport report;
  const auto wait = [&](uint32_t reg, uint32_t mask, uint32_t expected) {
    uint32_t last = 0;
    if (map.gpu_poll(reg, mask, expected, time, kHaltTimeoutUs, kHaltPollUs, &last)) return true;
    report.result = HaltResult::Timeout;
    report.register_offset = reg;
    report.last_value = last;
    return false;
  };
  if (chip.chip == Chip::A619 && power == PowerControl::Wrapper) {
    map.gpu_write(kRbbmGpr0Cntl, 0x1e0);
    if (!wait(kRbbmVbifGxResetStatus, 0xf0, 0xf0)) [[unlikely]] return report;
  }
  if (!has_gbif(chip)) {
    map.gpu_write(kVbifXinHaltCtrl0, 0xf);
    if (!wait(kVbifXinHaltCtrl1, 0xf, 0xf)) [[unlikely]] return report;
    map.gpu_write(kVbifXinHaltCtrl0, 0);
    return report;
  }
  const AdrenoGmuRegisterSet& set = map.set();
  if (include_gx) {
    map.gpu_write(set.rbbm_gbif_halt, 1);
    if (!wait(set.rbbm_gbif_halt_ack, 1, 1)) [[unlikely]] return report;
  }
  map.gpu_write(kGbifHalt, 1);
  if (!wait(kGbifHaltAck, 1, 1)) [[unlikely]] return report;
  map.gpu_write(kGbifHalt, 2);
  if (!wait(kGbifHaltAck, 2, 2)) [[unlikely]] return report;
  map.gpu_write(kGbifHalt, 0);
  return report;
}

bool software_reset(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, bool assert_reset) {
  if (!has_software_reset(chip)) return false;
  const uint32_t reg = map.set().rbbm_sw_reset_cmd;
  map.gpu_write(reg, assert_reset ? 1u : 0u);
  (void)map.gpu_read(reg);   // the read-back pushes the posted write out before the wait
  time.delay_us(1);
  if (assert_reset) time.delay_us(100);
  return true;
}

uint64_t read_timestamp(AdrenoGmuRegisterMap& map, PowerControl power) {
  if (power == PowerControl::Wrapper) return read_split(map, false, kCpAlwaysOnCounter, kCpAlwaysOnCounter + 1);
  return read_split(map, true, map.set().always_on_low, map.set().always_on_high);
}

uint64_t read_busy_counter(AdrenoGmuRegisterMap& map) { return read_split(map, true, map.set().xoclk0_low, map.set().xoclk0_high); }

}  // namespace hardware::adreno_gmu
