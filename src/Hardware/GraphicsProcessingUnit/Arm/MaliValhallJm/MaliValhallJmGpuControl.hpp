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

// GPU control of a Mali Valhall JM GPU (docs/Hardware/Arm/MaliValhallJm.md sections 5.1, 7.2 to 7.5, 14 and 15.4/15.5): identification registers,
// soft reset with the hard-reset fallback, the configuration written after every reset, coherency, power on and off of the L2, shader cores and
// tiler, host cache maintenance, the cycle counter and timestamp, and the fast routine of the `gpu` interrupt line.
//
//   MaliValhallJmGpuControl gpu(registers, time);
//   if (gpu.soft_reset() == ResetResult::Timeout) [[unlikely]] return false;
//   RawFeatures raw;  gpu.read_features(raw);
//   const Optional<Identity> who = identify(raw.gpu_id, technology_from(raw.thread_features));
//   gpu.set_identity(*who, raw);
//   gpu.configure(config);                       // after every reset: the quirks of 7.4 step 1 and COHERENCY_ENABLE
//   if (gpu.power_on() != PowerResult::Ok) ...
//
// Who serializes what: reset, configure, power on/off and the feature reads are called by the device with its own lock held (they wait: polls of up
// to 20 ms). clean_caches() and the cycle counter take this object's mutex. handle_interrupt() is the fast routine: registers and atomics only, safe
// beside everything else here.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm {

// GPU_IRQ bits (section 14).
inline constexpr uint32_t kGpuIrqFault = 1u << 0, kGpuIrqMultipleFaults = 1u << 7, kGpuIrqResetCompleted = 1u << 8,
                          kGpuIrqPowerChangedSingle = 1u << 9, kGpuIrqPowerChangedAll = 1u << 10, kGpuIrqPerfcntSampleCompleted = 1u << 16,
                          kGpuIrqCleanCachesCompleted = 1u << 17;
// The mask after a reset. 7.3 step 5 gives 0x00030081 (FAULT | MULTIPLE_FAULT | PERFCNT_SAMPLE_COMPLETED | CLEAN_CACHES_COMPLETED); this driver
// leaves CLEAN_CACHES_COMPLETED out and polls that bit in GPU_IRQ_RAWSTAT instead. kbase serialises its interrupt routine and the clean command
// with one spinlock; without it, a routine that read GPU_IRQ_STATUS before one clean finished could clear the bit of the next clean with its stale
// value, and that clean would never see completion. Only clean_caches() touches the bit, so nothing can clear it behind the waiter's back.
inline constexpr uint32_t kGpuIrqDocumentedMask = 0x00030081;
inline constexpr uint32_t kGpuIrqNormalMask = kGpuIrqDocumentedMask & ~kGpuIrqCleanCachesCompleted;
// GPU_STATUS bits (5.1).
inline constexpr uint32_t kGpuStatusActive = 1u << 0, kGpuStatusPowerActive = 1u << 1, kGpuStatusPerfcntActive = 1u << 2,
                          kGpuStatusPageFaultActive = 1u << 4, kGpuStatusCycleCountActive = 1u << 6, kGpuStatusProtectedMode = 1u << 7,
                          kGpuStatusDebugEnabled = 1u << 8;
// SHADER_CONFIG bit 29 VAR_ALGORITHM (TTRX_2968/TTRX_3162), JM_CONFIG [21:16] IDVS group size, L2_MMU_CONFIG bit 23 ALLOW_SNOOP_DISPARITY.
inline constexpr uint32_t kShaderConfigVarAlgorithm = 1u << 29;
inline constexpr uint32_t kJmConfigIdvsGroupShift = 16, kJmConfigIdvsGroupMask = 0x3Fu << 16, kIdvsGroupSizeDefault = 0xF, kIdvsGroupSizeMax = 0x3F;
inline constexpr uint32_t kL2MmuConfigAllowSnoopDisparity = 1u << 23;
inline constexpr uint32_t kJmConfigManualPowerControl = 1u << 8;
// COHERENCY_ENABLE values and COHERENCY_FEATURES bits.
inline constexpr uint32_t kCoherencyAceLite = 0, kCoherencyAce = 1, kCoherencyNone = 31;
inline constexpr uint32_t kCoherencyFeatureAceLite = 1u << 0, kCoherencyFeatureAce = 1u << 1;

// The timeouts of the sequences (microseconds): 7.3, 7.4, 7.5.
inline constexpr uint64_t kSoftResetPollUs = 10, kHardResetPollUs = 100, kResetTimeoutUs = 10'000;
inline constexpr uint64_t kPowerOnPollUs = 10, kL2PowerOnTimeoutUs = 20'000, kShaderPowerOnTimeoutUs = 20'000, kTilerPowerOnTimeoutUs = 1'000;
inline constexpr uint64_t kPowerOffPollUs = 1, kPowerOffTimeoutUs = 2'000;
// The core stacks (7.4) have no timeout of their own in the document: the shader cores' (20 ms on, 2 ms off) are used.
inline constexpr uint64_t kStackPowerOnTimeoutUs = kShaderPowerOnTimeoutUs;
// The document gives no timeout for a host cache clean; the counter dump waits 1 s (15.5). 100 ms here (status file, open gaps).
inline constexpr uint64_t kCleanPollUs = 10, kCleanTimeoutUs = 100'000;

// The coherency choice of 7.2 step 5 (kbase's rules): none by default, `dma-coherent` means ACE-Lite, a `system-coherency` value (0, 1, 31)
// overrides it; it must be 0 when `dma-coherent` is given and must name a protocol COHERENCY_FEATURES offers (ACE-Lite counts as offered when ACE
// is). An override that breaks a rule is not used: `override_refused` says so, and the choice falls back to what `dma-coherent` gives.
struct CoherencyChoice {
  uint32_t protocol = kCoherencyNone;
  bool override_refused = false;
  bool coherent() const { return protocol != kCoherencyNone; }
};
CoherencyChoice select_coherency(bool dma_coherent, Optional<uint32_t> system_coherency, uint32_t coherency_features);

// What the configuration registers get after every reset (7.4 step 1, 5.1).
struct GpuConfig {
  CoherencyChoice coherency;
  uint32_t idvs_group_size = kIdvsGroupSizeDefault;   // the devicetree's `idvs-group-size`; above 0x3F the default is used
  // The devicetree's `quirks-gpu`, `quirks-sc`, `quirks-tiler`, `quirks-mmu`: written as given instead of the computed values (kbase).
  Optional<uint32_t> jm_config, shader_config, tiler_config, l2_mmu_config;
  // 7.4 "Core stacks": the driver powers the core stacks itself (JM_CONFIG bit 8 MANUAL_POWER_CONTROL; kbase `corestack_driver_control`), for a
  // platform whose power-domain controller integration is faulty. Off by default, as in kbase and Linux.
  bool manual_stack_power = false;
};

enum class ResetResult : uint8_t {
  Soft,      // the soft reset completed
  Hard,      // the soft reset timed out; the hard reset completed
  Timeout,   // neither completed
};
enum class PowerResult : uint8_t {
  Ok,
  L2Timeout,
  ShaderTimeout,
  TilerTimeout,
  NotIdentified,   // set_identity() was not called
  StackTimeout,    // manual core-stack power: STACK_READY / STACK_PWRTRANS did not settle
};
const char* power_result_name(PowerResult result);

// What the `gpu` routine last saw of a GPU fault (section 14).
struct GpuFault {
  uint32_t status = 0;      // GPU_FAULT_STATUS
  uint64_t address = 0;     // GPU_FAULT_ADDRESS (kbase: a physical address)
  bool multiple = false;    // MULTIPLE_GPU_FAULTS: further faults were lost
  bool valid = false;
  // 15.7 PROTECTED_DEBUG_MODE: a fault taken in protected mode carries a usable address only when GPU_STATUS bit 8 (debug enabled) is set.
  bool in_protected_mode = false;
  bool address_valid = true;
};

// 15.7: entering protected mode.
enum class ProtectedResult : uint8_t {
  Ok,
  Unsupported,    // no PROTECTED_MODE feature, or GPU2017_1336 with ACE coherency (kbase keeps the L2 up there, which rules protected mode out)
  PowerTimeout,   // the cores or the L2 did not power down, or did not come back up afterwards
  NoAck,          // GPU_STATUS bit 7 did not read 1 after SET_PROTECTED_MODE
};
const char* protected_result_name(ProtectedResult result);
// The document gives no time for GPU_STATUS bit 7 to follow SET_PROTECTED_MODE (kbase waits for no interrupt): polled for 1 ms (status file).
inline constexpr uint64_t kProtectedPollUs = 10, kProtectedTimeoutUs = 1'000;

// Who powers the shader cores on (section 8): the TTRX_3485 dummy job replaces the plain SHADER_PWRON write on the parts that need it.
class IShaderPowerOn {
 public:
  // Writes SHADER_PWRON for `cores` (by the dummy-job sequence or plainly). power_on() then polls SHADER_READY. False: the sequence failed.
  [[nodiscard]] virtual bool shaders_on(uint64_t cores) = 0;
  // A soft or hard reset completed (the LOGICAL_SHADER_POWER rule runs the dummy job once after each reset).
  virtual void gpu_was_reset() = 0;

 protected:
  ~IShaderPowerOn() = default;
};

class MaliValhallJmGpuControl {
 public:
  MaliValhallJmGpuControl(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  MaliValhallJmGpuControl(const MaliValhallJmGpuControl&) = delete;
  MaliValhallJmGpuControl& operator=(const MaliValhallJmGpuControl&) = delete;

  driver::IRegisterSpace& registers() { return registers_; }

  // 7.3. Afterwards every GPU interrupt bit is clear and GPU_IRQ_MASK is kGpuIrqNormalMask (also after a timeout: the mask is then left 0).
  [[nodiscard]] ResetResult soft_reset();
  // 7.2 step 2: every identification register.
  void read_features(RawFeatures& raw);
  // The model and the present masks the sequences below use.
  void set_identity(const Identity& identity, const RawFeatures& raw);
  const Identity& identity() const { return identity_; }
  // 7.4 step 1 and 7.2 step 5, in kbase's order: SHADER_CONFIG, TILER_CONFIG, L2_MMU_CONFIG, JM_CONFIG, then COHERENCY_ENABLE. After every reset.
  void configure(const GpuConfig& config);

  // Null: SHADER_PWRON is written plainly.
  void set_shader_power(IShaderPowerOn* hook) { shader_power_ = hook; }
  uint64_t shader_present() const { return shader_present_; }
  // 7.4: L2, the core stacks (manual_stack_power only: STACK_PWRON = STACK_PRESENT, STACK_PWRTRANS clear and STACK_READY = STACK_PRESENT), shader
  // cores (the first core group), tiler; each polled for READY. On a failure the parts already powered stay on: power_off() undoes.
  [[nodiscard]] PowerResult power_on();
  // 7.5, after the TTRX_921 L2 clean-and-invalidate; with manual_stack_power the stacks go off after the cores. Every step runs even when an earlier one timed out (the next resume resets the GPU anyway); the
  // result is the first timeout. The L2 goes off only here, with the whole GPU, which is what GPU2017_1336 asks for on G77 and G57.
  [[nodiscard]] PowerResult power_off();
  uint64_t powered_core_mask() const { return core_mask_; }

  // 15.7 entry steps 3 and 4; the caller has emptied every job slot (step 1) and switched the performance counters off (step 2). The shader cores,
  // tiler and L2 power down (power_off(), which with ACE waits until the L2 reads fully off: READY and PWRTRANS clear), ACE coherency is dropped to
  // ACE-Lite (COHERENCY_ENABLE = 0, so that nothing protected can be snooped out), GPU_COMMAND = SET_PROTECTED_MODE, GPU_STATUS bit 7 polled, and
  // the GPU powered on again through the normal sequence (7.4). Leaving protected mode takes a reset (the device's full reset: soft_reset() and
  // configure() restore coherency).
  [[nodiscard]] ProtectedResult enter_protected_mode();
  // GPU_STATUS bit 7.
  bool protected_mode_active() { return (registers_.read32(reg::kGpuStatus) & kGpuStatusProtectedMode) != 0; }

  // 15.4: CLEAN_CACHES or CLEAN_INV_CACHES and the wait for CLEAN_CACHES_COMPLETED, through the interrupt routine or the raw status. False: timeout.
  [[nodiscard]] bool clean_caches(bool invalidate);

  // 15.5 step 3: PRFCNT_BASE = `base`, GPU IRQ bits 16 and 17 cleared and PERFCNT_SAMPLE under this object's mutex (no clean is waiting on bit 17
  // then), the wait for PERFCNT_SAMPLE_COMPLETED within `timeout_us`, then with `clean_after` (coherency is not ACE) clean_caches(false). The
  // completion is seen through the interrupt routine (called here by hand when `poll_line`), or in GPU_IRQ_RAWSTAT while the routine has masked the
  // line after a fault. False: a timeout.
  [[nodiscard]] bool sample_counters(uint64_t base, bool clean_after, bool poll_line, uint64_t timeout_us);

  // 15.5: reference-counted CYCLE_COUNT_START / STOP.
  void cycle_counter_get();
  void cycle_counter_put();
  uint32_t cycle_counter_users() const;
  // After a reset (7.6), which stops the counter: CYCLE_COUNT_START again while it has users.
  void restart_cycle_counter();
  // 6: HI, LO, HI, retried while the two HI reads differ.
  uint64_t cycle_count() { return read_counter(reg::kCycleCount); }
  uint64_t timestamp() { return read_counter(reg::kTimestamp); }
  uint32_t latest_flush_id() { return registers_.read32(reg::kLatestFlushId); }

  // The fast routine of the `gpu` line (section 14). False, touching nothing, when GPU_IRQ_STATUS reads 0 (not this device's), all-ones (the GPU has
  // no power) or while the line is ignored (set_powered(false)).
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<MaliValhallJmGpuControl*>(context)->handle_interrupt(); }
  // While false the interrupt routine does not touch the registers (runtime suspend: the clocks may be off).
  void set_powered(bool powered) { __atomic_store_n(&powered_, powered, __ATOMIC_RELEASE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  GpuFault last_fault() const;
  uint32_t fault_count() const { return __atomic_load_n(&faults_, __ATOMIC_ACQUIRE) / 2; }
  uint32_t perfcnt_samples_completed() const { return __atomic_load_n(&samples_, __ATOMIC_ACQUIRE); }

 private:
  uint64_t read_counter(uint32_t offset);
  void write_mask64(uint32_t offset, uint64_t value);
  [[nodiscard]] bool poll_mask64(uint32_t offset, uint64_t mask, uint64_t expected, uint64_t interval_us, uint64_t timeout_us);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  Identity identity_;
  bool identified_ = false;
  uint64_t shader_present_ = 0, tiler_present_ = 0, l2_present_ = 0, stack_present_ = 0;
  bool manual_stacks_ = false;   // from the last configure()
  uint32_t coherency_ = kCoherencyNone;   // from the last configure()
  uint64_t core_mask_ = 0;
  IShaderPowerOn* shader_power_ = nullptr;
  mutable kernel::Mutex mutex_;      // clean_caches and the cycle counter
  uint32_t cycle_users_ = 0;
  // Written by the interrupt routine.
  uint32_t samples_ = 0;             // PERFCNT_SAMPLE_COMPLETED seen
  uint32_t faults_ = 0;              // two per fault: odd while the record below is written
  uint32_t fault_status_ = 0;
  uint64_t fault_address_ = 0;
  uint32_t fault_flags_ = 0;         // bit 0 valid, bit 1 multiple, bit 2 in protected mode, bit 3 address not usable
  bool powered_ = false;
};

}  // namespace hardware::mali_valhall_jm
