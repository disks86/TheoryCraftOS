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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

namespace hardware::mali_midgard {

const char* control_status_name(ControlStatus status) {
  switch (status) {
    case ControlStatus::kOk: return "ok";
    case ControlStatus::kResetTimeout: return "the GPU did not complete a soft or hard reset";
    case ControlStatus::kNotMidgard: return "GPU_ID is not a Midgard product";
    case ControlStatus::kNoCores: return "no shader core, tiler or L2 present";
    case ControlStatus::kL2Timeout: return "the L2 did not power up";
    case ControlStatus::kShaderTimeout: return "the shader cores did not power up";
    case ControlStatus::kTilerTimeout: return "the tiler did not power up";
    case ControlStatus::kPowerTransitionTimeout: return "a power-off was still in progress";
    case ControlStatus::kNotInitialized: return "not initialized";
  }
  return "unknown";
}

bool MaliMidgardControl::reset() {
  powered_ = false;
  registers_.write32(reg::kGpuIrqMask, 0);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqResetCompleted);
  registers_.write32(reg::kGpuCommand, reg::kGpuCommandSoftReset);
  last_reset_ = ResetKind::kSoft;
  if (!registers_.poll32(reg::kGpuIrqRawstat, reg::kGpuIrqResetCompleted, reg::kGpuIrqResetCompleted, time_, kSoftResetLimitUs, kSoftResetStepUs)) {
    // (Section 7 step 3.5: the hard reset is the fallback; a soft reset that does not finish is not yet a failure.)
    registers_.write32(reg::kGpuCommand, reg::kGpuCommandHardReset);
    last_reset_ = ResetKind::kHard;
    if (!registers_.poll32(reg::kGpuIrqRawstat, reg::kGpuIrqResetCompleted, reg::kGpuIrqResetCompleted, time_, kHardResetLimitUs, kHardResetStepUs)) [[unlikely]] {
      last_reset_ = ResetKind::kNone;
      return false;
    }
  }
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqAll);
  registers_.write32(reg::kGpuIrqMask, kGpuIrqMaskRunning);
  return true;
}

const char* wiring_status_name(WiringStatus status) {
  switch (status) {
    case WiringStatus::kWired: return "gpu interrupt wired";
    case WiringStatus::kNotReachingCpu: return "gpu interrupt not reaching the CPU";
    case WiringStatus::kResetTimeout: return "reset did not complete";
  }
  return "unknown";
}

WiringStatus MaliMidgardControl::check_interrupt_wiring(IGpuInterruptWitness& witness) {
  powered_ = false;
  registers_.write32(reg::kGpuIrqMask, 0);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqResetCompleted);
  registers_.write32(reg::kGpuIrqMask, reg::kGpuIrqResetCompleted);
  WiringStatus result = WiringStatus::kResetTimeout;
  const uint32_t commands[2] = {reg::kGpuCommandSoftReset, reg::kGpuCommandHardReset};
  for (const uint32_t command : commands) {
    registers_.write32(reg::kGpuCommand, command);
    last_reset_ = command == reg::kGpuCommandSoftReset ? ResetKind::kSoft : ResetKind::kHard;
    const uint64_t start = time_.now_us();
    bool fired = false;
    for (;;) {
      fired = witness.fired();
      if (fired || time_.now_us() - start >= kWiringLimitUs) break;
      time_.delay_us(kWiringStepUs);
    }
    if (fired) {
      result = WiringStatus::kWired;
      break;
    }
    if ((registers_.read32(reg::kGpuIrqRawstat) & reg::kGpuIrqResetCompleted) != 0) {
      result = WiringStatus::kNotReachingCpu;   // the reset completed; the interrupt did not reach the CPU
      break;
    }
    // Bit 8 clear: the reset itself did not complete; the hard reset is the fallback.
  }
  if (result == WiringStatus::kResetTimeout) [[unlikely]] last_reset_ = ResetKind::kNone;
  registers_.write32(reg::kGpuIrqMask, 0);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqAll);
  return result;
}

void MaliMidgardControl::read_feature_registers(FeatureRegisters* out) {
  FeatureRegisters& r = *out;
  r.l2_features = registers_.read32(reg::kL2Features);
  r.core_features = registers_.read32(reg::kSuspendSize);   // (CORE_FEATURES in panfrost's naming; kbase's SUSPEND_SIZE)
  r.tiler_features = registers_.read32(reg::kTilerFeatures);
  r.mem_features = registers_.read32(reg::kMemFeatures);
  r.mmu_features = registers_.read32(reg::kMmuFeatures);
  r.thread_features = registers_.read32(reg::kThreadFeatures);
  r.thread_max_threads = registers_.read32(reg::kThreadMaxThreads);
  r.thread_max_workgroup_size = registers_.read32(reg::kThreadMaxWorkgroupSize);
  r.thread_max_barrier_size = registers_.read32(reg::kThreadMaxBarrierSize);
  static constexpr uint32_t kTexture[4] = {reg::kTextureFeatures0, reg::kTextureFeatures1, reg::kTextureFeatures2, reg::kTextureFeatures3};
  for (uint32_t i = 0; i < 4; ++i) r.texture_features[i] = registers_.read32(kTexture[i]);
  r.as_present = registers_.read32(reg::kAsPresent);
  r.js_present = registers_.read32(reg::kJsPresent);
  for (uint32_t slot = 0; slot < 16; ++slot) r.js_features[slot] = ((r.js_present >> slot) & 1) ? registers_.read32(reg::kJs0Features + 4 * slot) : 0;
  r.shader_present = registers_.read64_split(reg::kShaderPresentLo);
  r.tiler_present = registers_.read64_split(reg::kTilerPresentLo);
  r.l2_present = registers_.read64_split(reg::kL2PresentLo);
  r.gpu_id = registers_.read32(reg::kGpuId);
}

uint32_t MaliMidgardControl::shader_config_for(const Identity& identity) {
  uint32_t value = 0;
  if (identity.has(Issue::kI8443) || identity.has(Issue::kI11035)) value |= reg::kShaderConfig_LsPausebufferDisable.mask();
  if (identity.has(Issue::kI10327)) value |= reg::kShaderConfig_SdcDisableOqDiscard.mask();
  if (identity.has(Issue::kI10797)) value |= reg::kShaderConfig_EnableTexgrdFlags.mask();
  if (!identity.has(Issue::kGpucore1619)) {
    const uint16_t product = identity.product_id();
    if (product < 0x0750) value |= reg::kShaderConfig_LsAttrCheckDisable.mask();
    else if (product <= 0x0880) value |= reg::kShaderConfig_LsAllowAttrTypes.mask();
  }
  return value;
}

void MaliMidgardControl::apply_quirks() {
  const uint32_t shader_config = shader_config_for(identity_);
  if (shader_config != 0) registers_.write32(reg::kShaderConfig, shader_config);
  uint32_t tiler_config = registers_.read32(reg::kTilerConfig);
  if (identity_.has(Issue::kT76x3953)) tiler_config |= reg::kTilerConfig_TcClockGateOverride.mask();
  registers_.write32(reg::kTilerConfig, tiler_config);
  const uint16_t product = identity_.product_id();
  if ((product == 0x0860 || product == 0x0880) && identity_.fields.revision() >= 0x2000) registers_.write32(reg::kJmConfig, kJmConfigThrottle);
  if (config_.meson_gxm) {
    registers_.write32(reg::kPwrKey, kPwrKeyUnlock);
    registers_.write32(reg::kPwrOverride1, kMesonGxmPwrOverride1);
  }
}

ControlStatus MaliMidgardControl::power_up() {
  if (!identity_.has(Feature::kPwronDuringPwroffTrans)) {
    // v4 cannot take a power-on while a power-off is in progress (15.2): wait for every block to settle first.
    static constexpr uint32_t kTrans[3] = {reg::kShaderPwrtransLo, reg::kTilerPwrtransLo, reg::kL2PwrtransLo};
    for (uint32_t offset : kTrans)
      if (!registers_.poll32(offset, ~0u, 0, time_, kPowerDownLimitUs, kPowerDownStepUs)) [[unlikely]] return ControlStatus::kPowerTransitionTimeout;
  }
  const uint32_t l2 = static_cast<uint32_t>(features_.l2_present & l2_mask_);
  registers_.write32(reg::kL2PwronLo, l2);
  if (!registers_.poll32(reg::kL2ReadyLo, ~0u, l2, time_, kL2PowerUpLimitUs, kPowerUpStepUs)) [[unlikely]] return ControlStatus::kL2Timeout;
  const uint32_t shaders = static_cast<uint32_t>(features_.shader_present & core_mask_);
  registers_.write32(reg::kShaderPwronLo, shaders);
  if (!registers_.poll32(reg::kShaderReadyLo, ~0u, shaders, time_, kShaderPowerUpLimitUs, kPowerUpStepUs)) [[unlikely]] return ControlStatus::kShaderTimeout;
  const uint32_t tiler = static_cast<uint32_t>(features_.tiler_present);
  registers_.write32(reg::kTilerPwronLo, tiler);
  if (!registers_.poll32(reg::kTilerReadyLo, ~0u, tiler, time_, kTilerPowerUpLimitUs, kPowerUpStepUs)) [[unlikely]] return ControlStatus::kTilerTimeout;
  powered_ = true;
  return ControlStatus::kOk;
}

PowerDownResult MaliMidgardControl::power_down() {
  PowerDownResult result;
  // The full PRESENT bitmaps, not the core-group mask of power-up (15.2).
  const uint32_t shaders = static_cast<uint32_t>(features_read_ ? features_.shader_present : registers_.read32(reg::kShaderPresentLo));
  const uint32_t tiler = static_cast<uint32_t>(features_read_ ? features_.tiler_present : registers_.read32(reg::kTilerPresentLo));
  const uint32_t l2 = static_cast<uint32_t>(features_read_ ? features_.l2_present : registers_.read32(reg::kL2PresentLo));
  registers_.write32(reg::kShaderPwroffLo, shaders);
  result.shader_timeout = !registers_.poll32(reg::kShaderPwrtransLo, ~0u, 0, time_, kPowerDownLimitUs, kPowerDownStepUs);
  registers_.write32(reg::kTilerPwroffLo, tiler);
  result.tiler_timeout = !registers_.poll32(reg::kTilerPwrtransLo, ~0u, 0, time_, kPowerDownLimitUs, kPowerDownStepUs);
  registers_.write32(reg::kL2PwroffLo, l2);
  // ("Continuous polling without delay": the shortest step the time source takes, so that a test clock still advances.)
  result.l2_timeout = !registers_.poll32(reg::kL2PwrtransLo, ~0u, 0, time_, kPowerDownLimitUs, 0);
  powered_ = false;
  return result;
}

void MaliMidgardControl::enable_mmu_interrupts(uint32_t mask) {
  registers_.write32(reg::kMmuIrqClear, kMmuIrqAll);
  registers_.write32(reg::kMmuIrqMask, mask);
}

void MaliMidgardControl::enable_job_interrupts(bool unmask) {
  registers_.write32(reg::kJobIrqClear, kJobIrqAll);
  if (unmask) registers_.write32(reg::kJobIrqMask, kJobIrqAll);
}

void MaliMidgardControl::mask_all_interrupts() {
  registers_.write32(reg::kJobIrqMask, 0);
  registers_.write32(reg::kMmuIrqMask, 0);
  registers_.write32(reg::kGpuIrqMask, 0);
}

ControlStatus MaliMidgardControl::fail(ControlStatus status) {
  (void)shutdown();
  initialized_ = false;
  status_ = status;
  return status;
}

ControlStatus MaliMidgardControl::initialize(const Config& config) {
  config_ = config;
  initialized_ = false;
  features_read_ = false;
  if (!reset()) [[unlikely]] return fail(ControlStatus::kResetTimeout);
  read_feature_registers(&feature_registers_);
  features_ = decode_features(feature_registers_);
  features_read_ = true;
  if (!identify(feature_registers_.gpu_id, &identity_)) [[unlikely]] return fail(ControlStatus::kNotMidgard);
  if (features_.shader_present == 0 || features_.tiler_present == 0 || features_.l2_present == 0) [[unlikely]] return fail(ControlStatus::kNoCores);
  core_mask_ = usable_core_mask(features_.shader_present, features_.l2_present, &l2_mask_);
  if (core_mask_ == 0 || l2_mask_ == 0) [[unlikely]] return fail(ControlStatus::kNoCores);
  apply_quirks();
  const ControlStatus powered = power_up();
  if (powered != ControlStatus::kOk) [[unlikely]] return fail(powered);
  enable_mmu_interrupts();
  enable_job_interrupts(true);
  initialized_ = true;
  status_ = ControlStatus::kOk;
  return status_;
}

ControlStatus MaliMidgardControl::reinitialize(bool unmask_jobs) {
  if (!features_read_ || !identity_.product) [[unlikely]] return ControlStatus::kNotInitialized;
  if (!reset()) [[unlikely]] return fail(ControlStatus::kResetTimeout);
  apply_quirks();
  const ControlStatus powered = power_up();
  if (powered != ControlStatus::kOk) [[unlikely]] return fail(powered);
  enable_mmu_interrupts();
  enable_job_interrupts(unmask_jobs);
  // The reset stopped the cycle counter; its users still hold it.
  if (cycle_users_ != 0) registers_.write32(reg::kGpuCommand, reg::kGpuCommandCycleCountStart);
  initialized_ = true;
  status_ = ControlStatus::kOk;
  return status_;
}

PowerDownResult MaliMidgardControl::shutdown() {
  mask_all_interrupts();
  return power_down();
}

void MaliMidgardControl::cycle_counter_get() {
  if (cycle_users_++ == 0) registers_.write32(reg::kGpuCommand, reg::kGpuCommandCycleCountStart);
}

void MaliMidgardControl::cycle_counter_put() {
  if (cycle_users_ == 0) [[unlikely]] return;
  if (--cycle_users_ == 0) registers_.write32(reg::kGpuCommand, reg::kGpuCommandCycleCountStop);
}

uint64_t MaliMidgardControl::read_split_stable(uint32_t lo_offset) {
  uint32_t hi = registers_.read32(lo_offset + 4);
  for (uint32_t attempt = 0; attempt < 16; ++attempt) {
    const uint32_t lo = registers_.read32(lo_offset);
    const uint32_t again = registers_.read32(lo_offset + 4);
    if (again == hi) return (uint64_t{hi} << 32) | lo;
    hi = again;
  }
  // (A counter that keeps carrying for 16 reads: take the low half that belongs to the last high half.)
  return (uint64_t{hi} << 32) | registers_.read32(lo_offset);
}

uint64_t MaliMidgardControl::read_cycle_count() { return read_split_stable(reg::kCycleCountLo); }
uint64_t MaliMidgardControl::read_timestamp() { return read_split_stable(reg::kTimestampLo); }

bool MaliMidgardControl::bus_range_ok(uint64_t address, uint64_t bytes) const {
  const uint32_t bits = features_.pa_bits;
  if (bits == 0 || bytes == 0) [[unlikely]] return false;
  if (bits >= 64) return bytes - 1 <= ~uint64_t{0} - address;
  const uint64_t limit = uint64_t{1} << bits;
  return address < limit && bytes <= limit - address;
}

}  // namespace hardware::mali_midgard
