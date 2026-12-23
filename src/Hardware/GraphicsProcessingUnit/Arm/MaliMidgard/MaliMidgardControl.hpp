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

// The GPU control block of a Midgard GPU (docs/Hardware/Arm/MaliMidgard.md sections 6, 7, 15.1, 15.2, 15.4 and 16): the soft reset with its
// hard-reset fallback, the feature registers, the quirk registers, the power controller (L2, shader cores, tiler), the interrupt masks of the
// three blocks, and the cycle counter and timestamp.
//
//   MaliMidgardControl control(registers, time);
//   MaliMidgardControl::Config config;              // from the devicetree: dma-coherent, the Meson GXM integration
//   if (control.initialize(config) != ControlStatus::kOk) ...   // section 7 steps 3 to 10
//   ... jobs run ...
//   control.shutdown();                             // interrupts masked (JOB, MMU, GPU), cores, tiler and L2 powered down
//   control.reinitialize();                         // resume and the hang reset: steps 3, 7, 8, 9 and 10 again
//
// Every wait goes through the ITimeSource with the limits of section 6. Not synchronized: the device that owns it serializes every call (its
// mutex); the interrupt routines only read the STATUS registers and write the masks, which a call here also writes, so they run with this
// object idle or are told to stand aside (MaliMidgardDevice). No call sleeps under a spin lock: there is none.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"

namespace hardware::mali_midgard {

enum class ControlStatus : uint8_t {
  kOk,
  kResetTimeout,      // neither the soft nor the hard reset raised RESET_COMPLETED within 10 ms each: the device is unusable
  kNotMidgard,        // GPU_ID is not a Midgard product: refuse to bind
  kNoCores,           // SHADER_PRESENT, TILER_PRESENT or L2_PRESENT read 0, or the core mask is empty
  kL2Timeout,         // L2_READY did not reach the requested mask within 20 ms
  kShaderTimeout,     // SHADER_READY did not reach the requested mask within 20 ms
  kTilerTimeout,      // TILER_READY did not reach TILER_PRESENT within 1 ms
  kPowerTransitionTimeout,   // (v4) a power-off was still in progress after 2 ms when power-up began
  kNotInitialized,    // reinitialize() before a successful initialize()
};
const char* control_status_name(ControlStatus status);

// How the last reset completed.
enum class ResetKind : uint8_t { kNone, kSoft, kHard };

// The interrupt-wiring check (section 7 step 3, kbase's reset by interrupt; B9).
enum class WiringStatus : uint8_t {
  kWired,            // RESET_COMPLETED arrived as an interrupt on the "gpu" line
  kNotReachingCpu,   // GPU_IRQ_RAWSTAT bit 8 set, but no interrupt arrived within 500 ms: the line is not wired (poll instead)
  kResetTimeout,     // neither reset completed within 500 ms each: the device is unusable
};
const char* wiring_status_name(WiringStatus status);

// Whether the "gpu" line delivered the interrupt. The device's fast routine, while the check runs, takes RESET_COMPLETED from GPU_IRQ_STATUS,
// masks GPU_IRQ_MASK = 0 (the line is level-triggered) and records it; fired() reports that record.
class IGpuInterruptWitness {
 public:
  virtual bool fired() = 0;

 protected:
  constexpr IGpuInterruptWitness() = default;
  ~IGpuInterruptWitness() = default;
};

// What a power-down saw (section 15.2: a timeout is only reported; the sequence goes on).
struct PowerDownResult {
  bool shader_timeout = false, tiler_timeout = false, l2_timeout = false;
  bool ok() const { return !shader_timeout && !tiler_timeout && !l2_timeout; }
};

class MaliMidgardControl {
 public:
  // Section 6's limits.
  static constexpr uint64_t kSoftResetStepUs = 10, kSoftResetLimitUs = 10'000;
  static constexpr uint64_t kHardResetStepUs = 100, kHardResetLimitUs = 10'000;
  static constexpr uint64_t kPowerUpStepUs = 10, kL2PowerUpLimitUs = 20'000, kShaderPowerUpLimitUs = 20'000, kTilerPowerUpLimitUs = 1'000;
  static constexpr uint64_t kPowerDownStepUs = 1, kPowerDownLimitUs = 2'000;
  // The interrupt masks of normal operation (14.1).
  static constexpr uint32_t kGpuIrqMaskRunning = 0x00030081;   // GPU_FAULT, MULTIPLE_GPU_FAULTS, PRFCNT_SAMPLE_COMPLETED, CLEAN_CACHES_COMPLETED
  static constexpr uint32_t kJobIrqAll = 0x00070007;           // DONE and FAILED of slots 0 to 2
  static constexpr uint32_t kMmuIrqAll = 0xFFFFFFFF;
  // The quirk values of section 7 step 7 and section 16.
  static constexpr uint32_t kJmConfigThrottle = 0x3Fu << 3;           // T860/T880 r2p0 and later
  static constexpr uint32_t kPwrKeyUnlock = 0x2968A819, kMesonGxmPwrOverride1 = 0x00200FFF;

  struct Config {
    bool dma_coherent = false;   // the devicetree marks the device `dma-coherent`: ACE-Lite, table walks snoop (4, 7 step 5)
    bool meson_gxm = false;      // the Amlogic Meson GXM integration (`amlogic,meson-gxm-mali`): PWR_KEY / PWR_OVERRIDE1 after every reset
  };

  MaliMidgardControl(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  MaliMidgardControl(const MaliMidgardControl&) = delete;
  MaliMidgardControl& operator=(const MaliMidgardControl&) = delete;

  // Section 7 steps 3 to 10: reset, the feature registers (identification included), the DMA width and coherency, the core mask, the quirks,
  // power-up, the MMU and job interrupts. On a failure nothing is left powered or unmasked (shutdown() ran), and status() repeats the cause.
  [[nodiscard]] ControlStatus initialize(const Config& config);
  // Steps 3 and 7 to 10 again, with what initialize() learnt (resume, the full reset of 15.5). `unmask_jobs` false leaves the job interrupts
  // cleared but masked (15.5 step 7: they are unmasked after the innocent chains were resubmitted).
  [[nodiscard]] ControlStatus reinitialize(bool unmask_jobs = true);
  // Masks the job, MMU and GPU interrupts in that order (15.3 step 2), then powers down shader cores, tiler and L2 (15.2).
  PowerDownResult shutdown();

  // --- The steps, for the sequences above and for tests.
  // Step 3. False: the device is unusable (kResetTimeout).
  [[nodiscard]] bool reset();
  // kbase's form of step 3, as a check of the interrupt wiring when the "gpu" line is attached: only RESET_COMPLETED unmasked, SOFT_RESET,
  // up to 500 ms for the interrupt; if RAWSTAT bit 8 is set without it, the line is not reaching the CPU; if bit 8 is clear, HARD_RESET and
  // 500 ms again. Ends with GPU_IRQ_MASK = 0 and every GPU interrupt cleared (initialize() resets again after it).
  static constexpr uint64_t kWiringLimitUs = 500'000, kWiringStepUs = 100;
  [[nodiscard]] WiringStatus check_interrupt_wiring(IGpuInterruptWitness& witness);
  ResetKind last_reset() const { return last_reset_; }
  // Step 4, in the documented order (COHERENCY_FEATURES is not read).
  void read_feature_registers(FeatureRegisters* out);
  // Step 7. The SHADER_CONFIG value the errata ask for (0: nothing to write).
  static uint32_t shader_config_for(const Identity& identity);
  void apply_quirks();
  // Step 8 with the masks of step 6. On a timeout what was powered stays powered (shutdown() takes it down).
  [[nodiscard]] ControlStatus power_up();
  // Section 15.2.
  PowerDownResult power_down();
  // Steps 9 and 10.
  void enable_mmu_interrupts(uint32_t mask = kMmuIrqAll);
  void enable_job_interrupts(bool unmask);
  void mask_all_interrupts();

  // --- Cycle counter and timestamp (15.4). Counted: the first get() starts the counter, the last put() stops it.
  void cycle_counter_get();
  void cycle_counter_put();
  uint32_t cycle_counter_users() const { return cycle_users_; }
  // HI, LO, HI again, repeated while the two HI reads differ (6).
  uint64_t read_cycle_count();
  uint64_t read_timestamp();

  // --- What initialize() found.
  bool initialized() const { return initialized_; }
  const Identity& identity() const { return identity_; }
  const Features& features() const { return features_; }
  const FeatureRegisters& feature_registers() const { return feature_registers_; }
  const Config& config() const { return config_; }
  uint64_t core_mask() const { return core_mask_; }   // the shader cores powered and given to jobs (15.1)
  uint64_t l2_mask() const { return l2_mask_; }       // the L2 slices powered
  bool powered() const { return powered_; }
  ControlStatus status() const { return status_; }
  // Physical address bits the GPU can master (MMU_FEATURES[15:8], the DMA mask of step 5); a bus range outside them must not be given to it.
  bool bus_range_ok(uint64_t address, uint64_t bytes) const;
  driver::IRegisterSpace& registers() { return registers_; }

 private:
  uint64_t read_split_stable(uint32_t lo_offset);
  ControlStatus fail(ControlStatus status);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  Config config_;
  Identity identity_;
  FeatureRegisters feature_registers_;
  Features features_;
  uint64_t core_mask_ = 0, l2_mask_ = 0;
  uint32_t cycle_users_ = 0;
  ResetKind last_reset_ = ResetKind::kNone;
  ControlStatus status_ = ControlStatus::kNotInitialized;
  bool initialized_ = false;
  bool powered_ = false;
  bool features_read_ = false;
};

}  // namespace hardware::mali_midgard
