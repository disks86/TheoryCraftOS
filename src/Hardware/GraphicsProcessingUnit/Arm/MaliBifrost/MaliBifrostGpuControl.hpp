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

// The GPU control block of a Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md sections 6, 7, 14 and 15): reset with the hard-reset fallback, the power
// domains (L2, shader cores, tiler), explicit cache maintenance, the cycle counter, and the "gpu" interrupt line.
//
//   MaliBifrostGpuControl gpu(registers, time);
//   if (gpu.reset(errata) != ResetResult::Soft) ...        // Hard: the soft reset did not complete; Failed: neither did
//   program_config(registers, values);                     // (MaliBifrostProperties.hpp)
//   const PowerResult power = gpu.power_on(l2, cores, tiler);
//   ... gpu.clean_caches(true) ...
//   gpu.power_off(l2, cores, tiler, errata);
//
// Who serializes what: every call except handle_interrupt() is made by the device's owner thread under the device lock (they wait, through the
// ITimeSource). handle_interrupt() is the fast routine of the "gpu" line: registers and atomics only, safe beside every other call. A waiter that has no
// interrupt (polled_ is set) calls it itself from its wait loop.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

namespace hardware::mali_bifrost {

// The interrupt masks and timeouts of sections 6, 7 and 14.
namespace gpu_control {
inline constexpr uint32_t kIrqAll = 0x30781;           // every defined GPU interrupt bit
inline constexpr uint32_t kIrqEnabled = 0x30081;       // FAULT, MULTIPLE_FAULT, PERFCNT_SAMPLE_COMPLETED, CLEAN_CACHES_COMPLETED
inline constexpr uint64_t kSoftResetIntervalUs = 10, kSoftResetTimeoutUs = 10'000;
inline constexpr uint64_t kHardResetIntervalUs = 100, kHardResetTimeoutUs = 10'000;
inline constexpr uint64_t kL2OnIntervalUs = 10, kL2OnTimeoutUs = 20'000;
inline constexpr uint64_t kShaderOnIntervalUs = 10, kShaderOnTimeoutUs = 20'000;
inline constexpr uint64_t kTilerOnIntervalUs = 10, kTilerOnTimeoutUs = 1'000;
inline constexpr uint64_t kShaderOffIntervalUs = 1, kShaderOffTimeoutUs = 2'000;
inline constexpr uint64_t kTilerOffIntervalUs = 1, kTilerOffTimeoutUs = 2'000;
inline constexpr uint64_t kL2OffIntervalUs = 1, kL2OffTimeoutUs = 2'000;   // "busy loop": the shortest wait the time source has
inline constexpr uint64_t kCleanIntervalUs = 10, kCleanTimeoutUs = 1'000'000;
// TMIX_8463: L2 must not be in a power transition when the GPU is reset; the busy wait is bounded by the cache-clean timeout.
inline constexpr uint64_t kL2TransitionIntervalUs = 10, kL2TransitionTimeoutUs = kCleanTimeoutUs;
}  // namespace gpu_control

enum class ResetResult : uint8_t {
  Soft,               // the soft reset completed
  Hard,               // the soft reset did not complete within 10 ms; the hard reset did
  Failed,             // neither completed: the GPU does not answer
  ProtectedModeStuck, // a reset completed but GPU_STATUS bit 7 (PROTECTED_MODE_ACTIVE) still reads 1
};
const char* reset_result_name(ResetResult result);

// Which power-on polls ran out (section 7 step 11: logged, not fatal).
struct PowerResult {
  bool l2_ready = true, shaders_ready = true, tiler_ready = true;
  uint32_t l2_seen = 0, shaders_seen = 0, tiler_seen = 0;   // the READY values read last
  bool ok() const { return l2_ready && shaders_ready && tiler_ready; }
};
struct PowerOffResult {
  bool clean_done = true;   // the L2 clean-and-invalidate before the shader cores went off (TTRX_921), where it was asked for
  bool shaders_off = true, tiler_off = true, l2_off = true;
  bool ok() const { return clean_done && shaders_off && tiler_off && l2_off; }
};

// What handle_interrupt() recorded about a GPU fault (GPU_FAULT_STATUS / GPU_FAULT_ADDRESS, section 14).
struct GpuFault {
  uint32_t status = 0;      // exception code [7:0], access type [9:8], source id [31:16]
  uint64_t address = 0;
  bool multiple = false;    // MULTIPLE_FAULT was set as well
  uint32_t count = 0;       // faults seen since construction
};

class MaliBifrostGpuControl {
 public:
  MaliBifrostGpuControl(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  MaliBifrostGpuControl(const MaliBifrostGpuControl&) = delete;
  MaliBifrostGpuControl& operator=(const MaliBifrostGpuControl&) = delete;

  driver::IRegisterSpace& registers() { return registers_; }

  // Whether the "gpu" line is attached. While it is not, the waits below call handle_interrupt() themselves.
  void set_interrupt_attached(bool attached) { __atomic_store_n(&polled_, !attached, __ATOMIC_RELEASE); }

  // Section 7 step 6, with TMIX_8463 (`issues` of the part, 0 before the part is known) and the GPU_STATUS check of kbase. On success the GPU
  // interrupts are cleared and the mask is kIrqEnabled; after a failure the mask is 0.
  [[nodiscard]] ResetResult reset(uint32_t issues);

  // Section 7 step 11 (3 to 5): L2, then the shader cores, then the tiler; each written as a LO bitmap and polled for READY == the value.
  PowerResult power_on(uint32_t l2, uint32_t shaders, uint32_t tiler);
  // Section 15: shader cores, tiler, then L2, each polled for PWRTRANS == 0. With TTRX_921 in `issues` the caches are cleaned and invalidated first.
  PowerOffResult power_off(uint32_t l2, uint32_t shaders, uint32_t tiler, uint32_t issues);
  // The READY bitmaps as they are now.
  uint32_t l2_ready() { return registers_.read32(reg::kL2ReadyLo); }
  uint32_t shader_ready() { return registers_.read32(reg::kShaderReadyLo); }
  uint32_t tiler_ready() { return registers_.read32(reg::kTilerReadyLo); }

  // GPU_CMD = CLEAN_CACHES (7) or CLEAN_INV_CACHES (8), then waits up to 1 s for CLEAN_CACHES_COMPLETED. False: it did not come (the GPU hung).
  [[nodiscard]] bool clean_caches(bool invalidate);

  // The cycle counter: GPU_CMD = CYCLE_COUNT_START with the first user, CYCLE_COUNT_STOP when the last one goes (section 15 "Performance counters").
  void cycle_counter_get();
  void cycle_counter_put();
  // A user goes while the GPU is off (nothing is written: the counter stopped with the GPU).
  void cycle_counter_drop();
  // After a reset, which stops the counter: CYCLE_COUNT_START again if it has users.
  void cycle_counter_restart();
  uint32_t cycle_counter_users() const { return __atomic_load_n(&cycle_users_, __ATOMIC_ACQUIRE); }
  // 64-bit live counters, read HI, LO, HI until the two HI reads agree (section 6).
  uint64_t cycle_count();
  uint64_t timestamp();
  uint32_t latest_flush_id() { return registers_.read32(reg::kLatestFlushId); }
  bool protected_mode_active();

  // --- The "gpu" interrupt line (section 14). True if the GPU had a cause pending (STAT != 0), which it then acknowledged.
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<MaliBifrostGpuControl*>(context)->handle_interrupt(); }
  // Ignore the line (it is shared) while the device is suspended or not yet reset.
  void set_quiet(bool quiet) { __atomic_store_n(&quiet_, quiet, __ATOMIC_RELEASE); }
  GpuFault last_fault() const;
  uint32_t clean_completions() const { return __atomic_load_n(&clean_done_, __ATOMIC_ACQUIRE); }
  uint32_t sample_completions() const { return __atomic_load_n(&sample_done_, __ATOMIC_ACQUIRE); }
  // A fault masked every GPU interrupt to stop a storm (section 14); this unmasks them again (after a reset, which does it anyway, or when the fault was
  // reported).
  void restore_interrupt_mask();

  // Waits until `done()` or `timeout_us`, calling handle_interrupt() itself when the line is not attached. For the counter unit and the device.
  template <class Done>
  [[nodiscard]] bool wait_for(uint64_t timeout_us, uint64_t interval_us, Done&& done) {
    return driver::IRegisterSpace::poll(time_, timeout_us, interval_us, [&] {
      if (__atomic_load_n(&polled_, __ATOMIC_ACQUIRE)) (void)handle_interrupt();
      return done();
    });
  }

 private:
  [[nodiscard]] bool reset_with(uint32_t command, uint64_t interval_us, uint64_t timeout_us);
  [[nodiscard]] bool wait_for_completion_bit(uint32_t bit, uint32_t* counter, uint32_t before, uint64_t timeout_us);
  uint64_t read_live(uint32_t low);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  bool polled_ = true;
  bool quiet_ = true;
  uint32_t cycle_users_ = 0;
  // Written by the interrupt routine, read by waiters.
  uint32_t clean_done_ = 0;
  uint32_t sample_done_ = 0;
  uint32_t fault_count_ = 0;
  // The last fault record, published with a sequence number (odd while it is written; a second writer that finds it odd skips the record, counting it).
  uint32_t fault_sequence_ = 0;
  uint32_t fault_status_ = 0;
  uint64_t fault_address_ = 0;
  bool fault_multiple_ = false;
};

}  // namespace hardware::mali_bifrost
