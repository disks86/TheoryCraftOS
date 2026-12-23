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
// KGSL's hardware-scheduling start (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md section 9.1) and its warm boot (section 9.8).
//
// start_hwsched() runs steps 2-10 of 9.1 once the firmware is up and HFI is started (step 1: the queue reset and HFI_CTRL_INIT of the firmware
// start, AdrenoGmuBoot): on a warm boot WARMBOOT_CMD(EXEC_SCRATCH) and the default votes; otherwise GET_VALUE(GMU_WARMBOOT) on the first boot,
// WARMBOOT_CMD(SET_SCRATCH), the tables, the feature controls, START (serving the GMU's requests through AdrenoGmuHwschedServer), the recorded
// second START, the switch to interrupt-driven processing, WARMBOOT_CMD(QUERY_SCRATCH) and the default votes.
//
// boot_gpu_hwsched() is the GPU half that follows (CP init through the GMU): on a warm boot EXEC_SCRATCH of the GPU-boot scratch, otherwise
// SET_SCRATCH, the caller's CP init messages, QUERY_SCRATCH. Recording (the RECORD bit on every message but START, GET_VALUE, GX_BW_PERF_VOTE and
// WARMBOOT_CMD) runs from SET_SCRATCH of the GMU-init scratch to the end of the GPU boot.
//
// The two scratch buffers and the "possible" rule come from KGSL (adreno_gen8_hwsched_hfi.c): the document names one scratch; the status file
// lists this as a consulted fact. Not locked: the GMU instance serializes the channel.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwschedServer.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"

namespace hardware::adreno_gmu {

// WARMBOOT_CMD's version dword: KGSL leaves it 0 (the document names the field, not its value).
inline constexpr uint32_t kWarmbootVersion = 0;
// The scratch size KGSL reserves for each of the two recordings (4 KiB, in the GMU's cached window).
inline constexpr uint32_t kWarmbootScratchBytes = 4096;
// Feature data words of Hfi.md section 6.
inline constexpr uint32_t kBclDataA840 = 0x001f4ba7;                     // gen8_2_x: response type 1, throttle levels 83/75/62 %
inline constexpr uint32_t kBclDataDefault = 1;
inline constexpr uint32_t kMinBwDefault = 0x1e00u | (1u << 16);          // 400 us hysteresis, drop to bandwidth index 1
inline constexpr uint32_t kGmuStatsDefaultInterval = 4;                  // 4 x 50 us
inline constexpr uint32_t kIfpcMinimumHysteresis = 0x0f00;               // 200 us
// KGSL's BCL data for the chip (gen8_2_x, the A840, uses its three throttle levels; every other chip sends 1).
uint32_t kgsl_bcl_data(const ChipInfo& chip);

// The warm-boot state kept across GMU power cycles.
class AdrenoGmuWarmboot {
 public:
  struct Scratch {
    uint32_t gmu_address = 0, bytes = 0;
    bool valid() const { return gmu_address != 0 && bytes != 0; }
  };
  // The two recordings' buffers (each at least 4 KiB of GMU memory the firmware may write).
  void set_scratch(Scratch gmu_init, Scratch gpu_boot) {
    gmu_init_ = gmu_init;
    gpu_boot_ = gpu_boot;
  }
  const Scratch& gmu_init_scratch() const { return gmu_init_; }
  const Scratch& gpu_boot_scratch() const { return gpu_boot_; }
  // GET_VALUE(GMU_WARMBOOT) was asked (first boot done) and what it said.
  bool queried() const { return queried_; }
  bool enabled() const { return enabled_; }
  // Both halves were recorded and no cold boot is forced.
  bool possible() const { return enabled_ && gmu_init_done_ && gpu_boot_done_ && !force_cold_; }
  bool gmu_init_recorded() const { return gmu_init_done_; }
  bool gpu_boot_recorded() const { return gpu_boot_done_; }
  // A fault or a recovery: the next boot must be cold (the recording is kept, but not replayed).
  void force_cold_boot(bool on) { force_cold_ = on; }
  // Forgets both recordings (a failed boot, or the server released the buffers the recording refers to).
  void invalidate() { gmu_init_done_ = gpu_boot_done_ = false; }

 private:
  friend struct WarmbootAccess;
  Scratch gmu_init_, gpu_boot_;
  bool queried_ = false, enabled_ = false, gmu_init_done_ = false, gpu_boot_done_ = false, force_cold_ = false;
};

// One SET_VALUE of the start (log stream and log group settings).
struct HfiValue {
  uint32_t type = 0, subtype = 0, data = 0;
};

struct HwschedStartInput {
  PerfTableInput perf;
  const BandwidthTable* bandwidth = nullptr;
  bool warmboot_allowed = false;                 // the platform lets warm boot be used (KGSL's ADRENO_GMU_WARMBOOT feature)
  const GmuDcvsData* gmu_dcvs = nullptr;         // the GMU runs DCVS (the host runs no governor): FEATURE_CTRL(DCVS, 1, 3) and the tables
  // Step 6, in this order.
  bool bcl = false;
  uint32_t bcl_data = kBclDataDefault;
  bool ifpc = false;
  uint32_t ifpc_hysteresis = kIfpcHysteresis;    // at least kIfpcMinimumHysteresis
  bool minbw = false;                            // only with IFPC
  uint32_t minbw_data = kMinBwDefault;
  bool thermal = false;                          // FEATURE_CTRL(THERMAL) + THERM_TBL on the chips that have a profile
  uint32_t slice_mask = 0;                       // A8xx slices, for the thermal sensor mask
  bool kprof = false, lsr = false;
  bool perf_counters_in_use = false;             // FEATURE_CTRL(PERF_NORETAIN, 0, 0)
  bool dms = false;                              // gen7: FEATURE_CTRL(DMS, 1, 0); a firmware without DMS is not an error
  bool bail_out_timer = false;                   // long-IB detection
  bool gmu_stats = false;
  uint32_t gmu_stats_interval = kGmuStatsDefaultInterval;
  ArrayView<const HfiValue> log_values;          // SET_VALUEs before CORE_FW_START
  bool hw_fence = false, preemption = false, lpac = false, aqe = false, soft_reset = false, fast_context_destroy = false,
       dcvs_profile = false;
  // Step 10: GX_BW_PERF_VOTE(perf index, bandwidth word).
  bool default_votes = true;
  uint32_t default_perf_index = 0, default_bandwidth_word = 0;
};

struct HwschedStartReport {
  HfiResult result = HfiResult::Ok;
  uint32_t failed_message = 0xffffffffu;   // the id that failed (0xffffffff: none)
  bool warm = false;                       // the warm-boot path ran
  bool warmboot_enabled = false;           // after the step: the firmware supports it
  bool sent_acd = false, sent_clx = false, sent_limits = false, sent_thermal = false, sent_gmu_dcvs = false, sent_gmu_scaling = false;
  bool dms_missing = false;                // DMS was asked for and the firmware does not have it
};

// Hfi.md 9.1 steps 2-10. On failure the recording stops, both recordings are forgotten (the next boot is cold) and the server is stopped.
[[nodiscard]] HwschedStartReport start_hwsched(AdrenoGmuHfiChannel& channel, AdrenoGmuHwschedServer& server, AdrenoGmuWarmboot& warmboot,
                                               const ChipInfo& chip, const HwschedStartInput& input);

// The family unit's CP bring-up through the GMU (CP_ME_INIT and the rest, sent on `channel`), run between SET_SCRATCH and QUERY_SCRATCH.
class IAdrenoGmuGpuBoot {
 public:
  [[nodiscard]] virtual HfiResult initialize_cp(AdrenoGmuHfiChannel& channel) = 0;

 protected:
  IAdrenoGmuGpuBoot() = default;
  ~IAdrenoGmuGpuBoot() = default;
};
struct HwschedGpuBootReport {
  HfiResult result = HfiResult::Ok;
  uint32_t failed_message = 0xffffffffu;   // kHfiWarmbootCmd, or 0xfffffffe when initialize_cp() failed
  bool warm = false;
};
inline constexpr uint32_t kFailedCpInit = 0xfffffffeu;
// The GPU boot after start_hwsched(). Ends the recording in every case; a failure forgets both recordings.
[[nodiscard]] HwschedGpuBootReport boot_gpu_hwsched(AdrenoGmuHfiChannel& channel, AdrenoGmuWarmboot& warmboot, IAdrenoGmuGpuBoot& gpu);

}  // namespace hardware::adreno_gmu
