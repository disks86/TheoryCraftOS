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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_valhall_jm {

CoherencyChoice select_coherency(bool dma_coherent, Optional<uint32_t> system_coherency, uint32_t coherency_features) {
  // ACE-Lite is taken as supported whenever ACE is.
  const bool ace = (coherency_features & kCoherencyFeatureAce) != 0;
  const bool ace_lite = ace || (coherency_features & kCoherencyFeatureAceLite) != 0;
  CoherencyChoice choice;
  choice.protocol = dma_coherent && ace_lite ? kCoherencyAceLite : kCoherencyNone;
  if (!system_coherency.has_value()) return choice;
  const uint32_t wanted = *system_coherency;
  const bool known = wanted == kCoherencyAceLite || wanted == kCoherencyAce || wanted == kCoherencyNone;
  const bool offered = wanted == kCoherencyNone || (wanted == kCoherencyAce ? ace : ace_lite);
  if (!known || !offered || (dma_coherent && wanted != kCoherencyAceLite)) [[unlikely]] {
    choice.override_refused = true;
    return choice;
  }
  choice.protocol = wanted;
  return choice;
}

const char* power_result_name(PowerResult result) {
  static constexpr const char* kNames[] = {"ok", "the L2 did not power on", "the shader cores did not power on", "the tiler did not power on",
                                           "the GPU is not identified", "the core stacks did not power on"};
  const uint32_t index = static_cast<uint32_t>(result);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? ArrayView<const char* const>(kNames)[index] : "unknown";
}

ResetResult MaliValhallJmGpuControl::soft_reset() {
  registers_.write32(reg::kGpuIrqMask, 0);
  registers_.write32(reg::kGpuIrqClear, kGpuIrqResetCompleted);
  registers_.write32(reg::kGpuCommand, reg::kGpuCommandSoftReset);
  ResetResult result = ResetResult::Soft;
  if (!registers_.poll32(reg::kGpuIrqRawstat, kGpuIrqResetCompleted, kGpuIrqResetCompleted, time_, kResetTimeoutUs, kSoftResetPollUs)) [[unlikely]] {
    registers_.write32(reg::kGpuCommand, reg::kGpuCommandHardReset);
    if (!registers_.poll32(reg::kGpuIrqRawstat, kGpuIrqResetCompleted, kGpuIrqResetCompleted, time_, kResetTimeoutUs, kHardResetPollUs)) [[unlikely]] {
      return ResetResult::Timeout;
    }
    result = ResetResult::Hard;
  }
  registers_.write32(reg::kGpuIrqClear, 0xFFFFFFFFu);
  registers_.write32(reg::kGpuIrqMask, kGpuIrqNormalMask);
  core_mask_ = 0;   // everything is off after a reset
  if (shader_power_) shader_power_->gpu_was_reset();
  return result;
}

void MaliValhallJmGpuControl::read_features(RawFeatures& raw) {
  driver::IRegisterSpace& r = registers_;
  raw.gpu_id = r.read32(reg::kGpuId);
  raw.l2_features = r.read32(reg::kL2Features);
  raw.tiler_features = r.read32(reg::kTilerFeatures);
  raw.mem_features = r.read32(reg::kMemFeatures);
  raw.mmu_features = r.read32(reg::kMmuFeatures);
  raw.thread_features = r.read32(reg::kThreadFeatures);
  raw.afbc_features = r.read32(reg::kAfbcFeatures);
  raw.coherency_features = r.read32(reg::kCoherencyFeatures);
  raw.thread_max_threads = r.read32(reg::kThreadMaxThreads);
  raw.thread_max_workgroup_size = r.read32(reg::kThreadMaxWorkgroupSize);
  raw.thread_max_barrier_size = r.read32(reg::kThreadMaxBarrierSize);
  for (uint32_t i = 0; i < reg::kTextureFeaturesCount; ++i) raw.texture_features[i] = r.read32(reg::texture_features(i));
  for (uint32_t i = 0; i < reg::kJsFeaturesCount; ++i) raw.js_features[i] = r.read32(reg::js_features(i));
  raw.shader_present = r.read64_split(reg::kShaderPresent);
  raw.tiler_present = r.read64_split(reg::kTilerPresent);
  raw.l2_present = r.read64_split(reg::kL2Present);
  raw.stack_present = r.read64_split(reg::kStackPresent);
  raw.as_present = r.read32(reg::kAsPresent);
  raw.js_present = r.read32(reg::kJsPresent);
}

void MaliValhallJmGpuControl::set_identity(const Identity& identity, const RawFeatures& raw) {
  identity_ = identity;
  shader_present_ = raw.shader_present;
  tiler_present_ = raw.tiler_present;
  l2_present_ = raw.l2_present;
  stack_present_ = raw.stack_present;
  identified_ = identity.model != nullptr;
}

void MaliValhallJmGpuControl::configure(const GpuConfig& config) {
  driver::IRegisterSpace& r = registers_;
  // SHADER_CONFIG: written, not read-modified, and only when a bit is needed (every v9 part needs VAR_ALGORITHM).
  if (config.shader_config.has_value()) {
    r.write32(reg::kShaderConfig, *config.shader_config);
  } else if (identity_.has(Erratum::Ttrx2968Ttrx3162)) {
    r.write32(reg::kShaderConfig, kShaderConfigVarAlgorithm);
  }
  // TILER_CONFIG: read and written back with the quirk bits (none on v9).
  const uint32_t tiler = r.read32(reg::kTilerConfig);
  r.write32(reg::kTilerConfig, config.tiler_config.has_value() ? *config.tiler_config : tiler);
  // L2_MMU_CONFIG: the product's outstanding-read and -write limit fields cleared ("unrestricted"), ALLOW_SNOOP_DISPARITY with ACE.
  if (config.l2_mmu_config.has_value()) {
    r.write32(reg::kL2MmuConfig, *config.l2_mmu_config);
  } else if (identity_.model) {
    const ModelInfo& m = *identity_.model;
    const uint32_t limits = (((1u << m.read_limit_bits) - 1u) << m.read_limit_shift) | (((1u << m.write_limit_bits) - 1u) << m.write_limit_shift);
    uint32_t value = r.read32(reg::kL2MmuConfig) & ~limits;
    if (config.coherency.protocol == kCoherencyAce) value |= kL2MmuConfigAllowSnoopDisparity;
    r.write32(reg::kL2MmuConfig, value);
  }
  // JM_CONFIG: the IDVS group size; bit 8 (MANUAL_POWER_CONTROL) set for manual core-stack power; bits 2..7 and the others stay as read after reset.
  manual_stacks_ = config.manual_stack_power;
  if (config.jm_config.has_value()) {
    r.write32(reg::kJmConfig, *config.jm_config);
    manual_stacks_ = (*config.jm_config & kJmConfigManualPowerControl) != 0;
  } else if (identity_.has(Feature::IdvsGroupSize) || manual_stacks_) {
    uint32_t value = r.read32(reg::kJmConfig);
    if (identity_.has(Feature::IdvsGroupSize)) {
      const uint32_t size = config.idvs_group_size <= kIdvsGroupSizeMax ? config.idvs_group_size : kIdvsGroupSizeDefault;
      value = (value & ~kJmConfigIdvsGroupMask) | (size << kJmConfigIdvsGroupShift);
    }
    if (manual_stacks_) value |= kJmConfigManualPowerControl;
    r.write32(reg::kJmConfig, value);
  }
  coherency_ = config.coherency.protocol;
  if (identity_.has(Feature::CoherencyReg)) r.write32(reg::kCoherencyEnable, config.coherency.protocol);
}

void MaliValhallJmGpuControl::write_mask64(uint32_t offset, uint64_t value) {
  registers_.write32(offset, static_cast<uint32_t>(value));
  // Only the LO word on parts with fewer than 32 cores.
  if ((value >> 32) != 0) registers_.write32(offset + 4, static_cast<uint32_t>(value >> 32));
}

bool MaliValhallJmGpuControl::poll_mask64(uint32_t offset, uint64_t mask, uint64_t expected, uint64_t interval_us, uint64_t timeout_us) {
  const bool wide = (mask >> 32) != 0;
  return driver::IRegisterSpace::poll(time_, timeout_us, interval_us, [&] {
    uint64_t value = registers_.read32(offset);
    if (wide) value |= uint64_t{registers_.read32(offset + 4)} << 32;
    return (value & mask) == expected;
  });
}

PowerResult MaliValhallJmGpuControl::power_on() {
  if (!identified_) [[unlikely]] return PowerResult::NotIdentified;
  const uint64_t cores = core_group_mask(l2_present_, shader_present_);
  // With one L2 the mask covers everything; with several, the first group's L2 is the lowest L2 bit.
  const uint64_t l2 = (l2_present_ & (l2_present_ - 1)) == 0 ? l2_present_ : l2_present_ & (0 - l2_present_);
  write_mask64(reg::kL2Pwron, l2);
  if (!poll_mask64(reg::kL2Ready, l2, l2, kPowerOnPollUs, kL2PowerOnTimeoutUs)) [[unlikely]] return PowerResult::L2Timeout;
  if (manual_stacks_ && stack_present_ != 0) {
    write_mask64(reg::kStackPwron, stack_present_);   // all stacks, always
    if (!poll_mask64(reg::kStackPwrtrans, stack_present_, 0, kPowerOnPollUs, kStackPowerOnTimeoutUs) ||
        !poll_mask64(reg::kStackReady, stack_present_, stack_present_, kPowerOnPollUs, kStackPowerOnTimeoutUs)) [[unlikely]] {
      return PowerResult::StackTimeout;
    }
  }
  if (shader_power_) {
    if (!shader_power_->shaders_on(cores)) [[unlikely]] return PowerResult::ShaderTimeout;
  } else {
    write_mask64(reg::kShaderPwron, cores);
  }
  if (!poll_mask64(reg::kShaderReady, cores, cores, kPowerOnPollUs, kShaderPowerOnTimeoutUs)) [[unlikely]] return PowerResult::ShaderTimeout;
  core_mask_ = cores;
  write_mask64(reg::kTilerPwron, tiler_present_);
  if (!poll_mask64(reg::kTilerReady, tiler_present_, tiler_present_, kPowerOnPollUs, kTilerPowerOnTimeoutUs)) [[unlikely]] return PowerResult::TilerTimeout;
  return PowerResult::Ok;
}

PowerResult MaliValhallJmGpuControl::power_off() {
  if (!identified_) [[unlikely]] return PowerResult::NotIdentified;
  PowerResult result = PowerResult::Ok;
  // TTRX_921: the L2 is cleaned and invalidated before any shader core powers down. A timeout here is not fatal: the power-down goes on.
  if (identity_.has(Erratum::Ttrx921)) (void)clean_caches(true);
  write_mask64(reg::kShaderPwroff, shader_present_);
  if (!poll_mask64(reg::kShaderPwrtrans, shader_present_, 0, kPowerOffPollUs, kPowerOffTimeoutUs)) [[unlikely]] result = PowerResult::ShaderTimeout;
  core_mask_ = 0;
  if (manual_stacks_ && stack_present_ != 0) {
    write_mask64(reg::kStackPwroff, stack_present_);
    if (!poll_mask64(reg::kStackPwrtrans, stack_present_, 0, kPowerOffPollUs, kPowerOffTimeoutUs) && result == PowerResult::Ok) [[unlikely]] {
      result = PowerResult::StackTimeout;
    }
  }
  write_mask64(reg::kTilerPwroff, tiler_present_);
  if (!poll_mask64(reg::kTilerPwrtrans, tiler_present_, 0, kPowerOffPollUs, kPowerOffTimeoutUs) && result == PowerResult::Ok) [[unlikely]] result = PowerResult::TilerTimeout;
  write_mask64(reg::kL2Pwroff, l2_present_);
  if (!poll_mask64(reg::kL2Pwrtrans, l2_present_, 0, kPowerOffPollUs, kPowerOffTimeoutUs) && result == PowerResult::Ok) [[unlikely]] result = PowerResult::L2Timeout;
  return result;
}

const char* protected_result_name(ProtectedResult result) {
  switch (result) {
    case ProtectedResult::Ok: return "ok";
    case ProtectedResult::Unsupported: return "protected mode not supported";
    case ProtectedResult::PowerTimeout: return "power transition timed out";
    case ProtectedResult::NoAck: return "GPU_STATUS did not report protected mode";
  }
  return "unknown";
}

ProtectedResult MaliValhallJmGpuControl::enter_protected_mode() {
  if (!identified_ || !identity_.has(Feature::ProtectedMode)) [[unlikely]] return ProtectedResult::Unsupported;
  const bool ace = coherency_ == kCoherencyAce;
  if (ace && identity_.has(Erratum::Gpu2017_1336)) [[unlikely]] return ProtectedResult::Unsupported;
  // Step 3: cores, tiler and L2 down. power_off() polls PWRTRANS of each; with ACE the L2 must also read fully off before the protocol changes.
  if (power_off() != PowerResult::Ok) [[unlikely]] return ProtectedResult::PowerTimeout;
  if (ace) {
    if (!poll_mask64(reg::kL2Ready, l2_present_, 0, kPowerOffPollUs, kPowerOffTimeoutUs)) [[unlikely]] return ProtectedResult::PowerTimeout;
    registers_.write32(reg::kCoherencyEnable, kCoherencyAceLite);
  }
  // Step 4.
  registers_.write32(reg::kGpuCommand, reg::kGpuCommandSetProtectedMode);
  if (!registers_.poll32(reg::kGpuStatus, kGpuStatusProtectedMode, kGpuStatusProtectedMode, time_, kProtectedTimeoutUs, kProtectedPollUs)) [[unlikely]] {
    return ProtectedResult::NoAck;
  }
  // The protected chains need the GPU up: the normal power-on sequence.
  if (power_on() != PowerResult::Ok) [[unlikely]] return ProtectedResult::PowerTimeout;
  return ProtectedResult::Ok;
}

bool MaliValhallJmGpuControl::clean_caches(bool invalidate) {
  kernel::ScopedMutex guard(mutex_);
  registers_.write32(reg::kGpuIrqClear, kGpuIrqCleanCachesCompleted);
  registers_.write32(reg::kGpuCommand, invalidate ? reg::kGpuCommandCleanInvCaches : reg::kGpuCommandCleanCaches);
  // The bit is masked (see kGpuIrqNormalMask): polled in the raw status, then cleared, by this routine alone.
  const bool done =
      registers_.poll32(reg::kGpuIrqRawstat, kGpuIrqCleanCachesCompleted, kGpuIrqCleanCachesCompleted, time_, kCleanTimeoutUs, kCleanPollUs);
  if (done) registers_.write32(reg::kGpuIrqClear, kGpuIrqCleanCachesCompleted);
  return done;
}

bool MaliValhallJmGpuControl::sample_counters(uint64_t base, bool clean_after, bool poll_line, uint64_t timeout_us) {
  uint32_t before;
  {
    // Bit 17 is cleared under the mutex: no clean can be waiting on it meanwhile (clean_caches() holds the mutex while it waits).
    kernel::ScopedMutex guard(mutex_);
    registers_.write64_split(reg::kPrfcntBase, base);
    registers_.write32(reg::kGpuIrqClear, kGpuIrqPerfcntSampleCompleted | kGpuIrqCleanCachesCompleted);
    before = __atomic_load_n(&samples_, __ATOMIC_ACQUIRE);
    registers_.write32(reg::kGpuCommand, reg::kGpuCommandPerfcntSample);
  }
  const uint64_t start = time_.now_us();
  const bool sampled = driver::IRegisterSpace::poll(time_, timeout_us, kCleanPollUs, [&] {
    if (poll_line) (void)handle_interrupt();
    if (__atomic_load_n(&samples_, __ATOMIC_ACQUIRE) != before) return true;
    // With the line masked (a GPU fault masks every bit until the next reset) the routine never sees the bit: take it from the raw status.
    if ((registers_.read32(reg::kGpuIrqMask) & kGpuIrqPerfcntSampleCompleted) == 0 &&
        (registers_.read32(reg::kGpuIrqRawstat) & kGpuIrqPerfcntSampleCompleted) != 0) {
      registers_.write32(reg::kGpuIrqClear, kGpuIrqPerfcntSampleCompleted);
      return true;
    }
    return false;
  });
  if (!sampled) [[unlikely]] return false;
  if (!clean_after) return true;
  const uint64_t spent = time_.now_us() - start;
  if (spent >= timeout_us) [[unlikely]] return false;
  return clean_caches(false);   // (its own wait is shorter than the counter dump's)
}

void MaliValhallJmGpuControl::cycle_counter_get() {
  kernel::ScopedMutex guard(mutex_);
  if (cycle_users_++ == 0) registers_.write32(reg::kGpuCommand, reg::kGpuCommandCycleCountStart);
}

void MaliValhallJmGpuControl::cycle_counter_put() {
  kernel::ScopedMutex guard(mutex_);
  if (cycle_users_ == 0) [[unlikely]] return;
  if (--cycle_users_ == 0) registers_.write32(reg::kGpuCommand, reg::kGpuCommandCycleCountStop);
}

void MaliValhallJmGpuControl::restart_cycle_counter() {
  kernel::ScopedMutex guard(mutex_);
  if (cycle_users_ != 0) registers_.write32(reg::kGpuCommand, reg::kGpuCommandCycleCountStart);
}

uint32_t MaliValhallJmGpuControl::cycle_counter_users() const {
  kernel::ScopedMutex guard(mutex_);
  return cycle_users_;
}

uint64_t MaliValhallJmGpuControl::read_counter(uint32_t offset) {
  for (;;) {
    const uint32_t high = registers_.read32(offset + 4);
    const uint32_t low = registers_.read32(offset);
    if (registers_.read32(offset + 4) == high) return (uint64_t{high} << 32) | low;
  }
}

bool MaliValhallJmGpuControl::handle_interrupt() {
  if (!powered()) return false;
  const uint32_t fault_status = registers_.read32(reg::kGpuFaultStatus);
  const uint32_t status = registers_.read32(reg::kGpuIrqStatus);
  if (status == 0 || status == 0xFFFFFFFFu) return false;   // not this device's, or the GPU has no power
  if (status & (kGpuIrqFault | kGpuIrqMultipleFaults)) {
    const uint64_t address = registers_.read64_split(reg::kGpuFaultAddress);
    // 15.7 PROTECTED_DEBUG_MODE: in protected mode the address means something only with debug enabled.
    const uint32_t gpu_status = registers_.read32(reg::kGpuStatus);
    const bool in_protected = (gpu_status & kGpuStatusProtectedMode) != 0;
    const bool address_valid = !in_protected || (gpu_status & kGpuStatusDebugEnabled) != 0;
    // A sequence count around the record: odd while it is written (one writer: this routine, which the line does not run twice at once).
    __atomic_fetch_add(&faults_, 1u, __ATOMIC_ACQ_REL);
    // Release stores: none of them becomes visible before the count turns odd (a relaxed store could, on AArch64). The reader's
    // acquire loads of the fields keep its second read of the count after them.
    __atomic_store_n(&fault_status_, fault_status, __ATOMIC_RELEASE);
    __atomic_store_n(&fault_address_, address, __ATOMIC_RELEASE);
    __atomic_store_n(&fault_flags_, 1u | ((status & kGpuIrqMultipleFaults) ? 2u : 0u) | (in_protected ? 4u : 0u) | (address_valid ? 0u : 8u),
                     __ATOMIC_RELEASE);
    __atomic_fetch_add(&faults_, 1u, __ATOMIC_ACQ_REL);
    // Every GPU interrupt stays masked until the next soft reset restores the mask.
    registers_.write32(reg::kGpuIrqMask, 0);
  }
  if (status & kGpuIrqPerfcntSampleCompleted) __atomic_fetch_add(&samples_, 1u, __ATOMIC_ACQ_REL);
  // CLEAN_CACHES_COMPLETED is not in the mask, so it is not in `status`: clean_caches() owns it.
  registers_.write32(reg::kGpuIrqClear, status & ~kGpuIrqCleanCachesCompleted);
  return true;
}

GpuFault MaliValhallJmGpuControl::last_fault() const {
  GpuFault fault;
  for (;;) {
    const uint32_t before = __atomic_load_n(&faults_, __ATOMIC_ACQUIRE);
    if (before & 1u) continue;
    fault.status = __atomic_load_n(&fault_status_, __ATOMIC_ACQUIRE);
    fault.address = __atomic_load_n(&fault_address_, __ATOMIC_ACQUIRE);
    const uint32_t flags = __atomic_load_n(&fault_flags_, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&faults_, __ATOMIC_ACQUIRE) != before) continue;
    fault.valid = (flags & 1u) != 0;
    fault.multiple = (flags & 2u) != 0;
    fault.in_protected_mode = (flags & 4u) != 0;
    fault.address_valid = (flags & 8u) == 0;
    return fault;
  }
}

}  // namespace hardware::mali_valhall_jm
