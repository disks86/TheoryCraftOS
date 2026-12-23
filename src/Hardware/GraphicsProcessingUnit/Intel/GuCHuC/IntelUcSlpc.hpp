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

// SLPC, GT frequency control by the GuC (docs/Hardware/Intel/GuCHuC.md 15.1), and GuC-owned RC6 (15.2).
//   - The 8 KiB shared buffer (header, task state, override parameters) in GGTT memory.
//   - HOST2GUC_PC_SLPC_REQUEST events: reset (start), shutdown, query task state (blocking), set and unset parameter.
//   - The xe start sequence (15.1 steps 1-8): wait for "running", Panther Lake task and IBC parameters, the soft limits clamped to RP0, the
//     Battlemage minimum, the user's limits re-applied, Wa_22019338487's caps (until finish_load()), the compute strategy and power profile.
//   - Minimum and maximum with the RPn..RP0 check and the IGNORE_EFFICIENT_FREQUENCY rule; Wa_22019338487's L2-flush cap.
//   - HOST2GUC_SETUP_PC_GUCRC: RC6 to the firmware or back to the host (none on PVC), and the RC mode parameter.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_uc {

// Shared buffer (15.1)
inline constexpr uint32_t kSlpcSharedBytes = 8192;
inline constexpr uint32_t kSlpcHeaderSize = 0, kSlpcHeaderGlobalState = 4, kSlpcHeaderDisplayData = 8;
inline constexpr uint32_t kSlpcTaskStatus = 128, kSlpcTaskFreq = 132;
inline constexpr uint32_t kSlpcOverrideBits = 192, kSlpcOverrideValues = 224;
// Waits (15.1).
inline constexpr uint64_t kSlpcStartFirstWaitUs = 5'000, kSlpcStartMoreWaitUs = 1'000'000, kSlpcStatePollUs = 20;
inline constexpr uint64_t kSlpcShutdownWaitUs = 5'000, kSlpcShutdownFirstPollUs = 10;
inline constexpr uint64_t kSlpcL2FlushWaitUs = 100'000;
inline constexpr uint32_t kSlpcBmgMinMhz = 1200, kSlpcL2FlushCapMhz = 2600;
inline constexpr uint32_t kSlpcPowerProfileBase = 0, kSlpcPowerProfileSaving = 1;

// The task-state `freq` word: 7:0 max unslice, 15:8 min unslice, 23:16 max slice, 31:24 min slice, each in 50/3 MHz.
struct UcSlpcLimits {
  uint32_t max_unslice_mhz = 0, min_unslice_mhz = 0, max_slice_mhz = 0, min_slice_mhz = 0;
};
UcSlpcLimits uc_slpc_decode_freq(uint32_t freq_word);

enum class UcSlpcStatus : uint8_t { Ok, OutOfMemory, Transport, NotRunning, StartTimeout, OutOfRange, ShutdownTimeout, FrequencyTimeout, NotSupported };
const char* uc_slpc_status_name(UcSlpcStatus status);

struct UcSlpcOptions {
  uint32_t user_min_mhz = 0, user_max_mhz = 0;   // limits the user set before (0: none), re-applied at every start
  uint32_t power_profile = kSlpcPowerProfileBase;
};

class UcSlpc {
 public:
  UcSlpc(UcCtChannel& ct, IUcGgtt& ggtt, driver::ITimeSource& time, const UcPlatform& platform, const UcVersion& guc_release, uint64_t ggtt_floor,
         uint64_t ggtt_top);

  // Allocates the shared buffer (first time) and runs the start sequence. `fused` are the GT's fused limits.
  [[nodiscard]] UcSlpcStatus start(const UcFusedFrequencies& fused, const UcSlpcOptions& options);
  // Wa_22019338487: puts back the limits remembered at start (end of driver load, after a GT reset). Ok without anything to do.
  [[nodiscard]] UcSlpcStatus finish_load();
  // The shutdown event and the wait for "not running" (5 ms, 10 us first poll, doubling).
  [[nodiscard]] UcSlpcStatus shutdown();
  void release();

  [[nodiscard]] UcSlpcStatus set_min(uint32_t mhz);
  [[nodiscard]] UcSlpcStatus set_max(uint32_t mhz);
  [[nodiscard]] UcSlpcStatus set_parameter(uint8_t id, uint32_t value);
  [[nodiscard]] UcSlpcStatus unset_parameter(uint8_t id);
  // Refreshes the task state (blocking query) and decodes the soft limits.
  [[nodiscard]] UcSlpcStatus query(UcSlpcLimits* limits, uint32_t* task_status = nullptr);
  // Wa_22019338487 around an L2 flush: caps the maximum to 2600 MHz (when RP0 is higher) and waits up to 100 ms for the actual frequency to
  // drop below it; l2_flush_end() restores the maximum. Ok without anything to do where the workaround does not apply.
  [[nodiscard]] UcSlpcStatus l2_flush_begin(driver::IRegisterSpace& gt);
  [[nodiscard]] UcSlpcStatus l2_flush_end();

  // 15.2: RC6 to the firmware (`firmware`) or back to the host. NotSupported on PVC (xe sends nothing there).
  [[nodiscard]] UcSlpcStatus setup_gucrc(bool firmware);
  [[nodiscard]] UcSlpcStatus set_rc_mode(uint8_t mode) { return set_parameter(kSlpcParamRcMode, mode); }

  uint32_t global_state() const;
  bool running() const;
  bool slow_start() const { return slow_start_; }       // "running" came after the first 5 ms
  uint32_t min_mhz() const { return min_mhz_; }
  uint32_t max_mhz() const { return max_mhz_; }
  uint64_t ggtt() const { return shared_.ggtt(); }

 private:
  static constexpr uint8_t kSlpcParamRcMode = 0x15;
  [[nodiscard]] UcSlpcStatus event_fast(uint8_t event, ArrayView<const uint32_t> args);
  [[nodiscard]] bool wait_state(uint32_t state, uint64_t timeout_us, uint64_t first_poll_us, bool doubling);
  [[nodiscard]] UcSlpcStatus apply_min(uint32_t mhz);
  [[nodiscard]] UcSlpcStatus apply_max(uint32_t mhz);

  UcCtChannel& ct_;
  IUcGgtt& ggtt_;
  driver::ITimeSource& time_;
  const UcPlatform platform_;
  const UcVersion release_;
  const uint64_t floor_, top_;
  UcGgttAllocation shared_;
  UcSharedDwords words_;
  UcFusedFrequencies fused_;
  uint32_t min_mhz_ = 0, max_mhz_ = 0;
  uint32_t saved_min_ = 0, saved_max_ = 0;   // Wa_22019338487
  bool wa_capped_ = false, l2_capped_ = false, slow_start_ = false;
  uint32_t l2_saved_max_ = 0;
};

}  // namespace hardware::intel_uc
