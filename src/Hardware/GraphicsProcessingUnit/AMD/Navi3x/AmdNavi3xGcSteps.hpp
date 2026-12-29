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

// The register work of each step of Navi3x.md 7.3 (the IGcInitSteps of AmdNavi3xGcInit), over the parts the other files of the unit
// implement: the IMU and auto-load (AmdNavi3xFirmwareLoad), GB_ADDR_CONFIG, golden registers and constants (AmdNavi3xGc), the GFXHUB
// (AmdNavi3xHub), the S2A routing (AmdNavi3xNbio), RLC resume (AmdNavi3xRlc) and the CP interrupts (AmdNavi3xIrq).
//
// The steps that need objects owned by other blocks go through IGcInitHost: the SMU firmware (FirmwarePspSmu), the KIQ and the queue
// mapping (they need the MQD, ring and EOP memory and AmdCore's MES / KIQ objects) and the ring tests (AmdCore rings, AmdNavi3xSubmit).
//
// Undo, per step (reverse order, from AmdNavi3xGcInit):
//   - kCpUnhalt: the compute and gfx engines halted again;
//   - kGfxHub: AmdNavi3xHub::disable();
//   - kRlcResume: the RLC stopped (direct and backdoor loads; with the PSP load the RLC was running before the driver and is left);
//   - kKiq, kMapQueues: the host's stop_kiq() / unmap_kernel_queues();
//   - kInterrupts: the same CP interrupt set cleared;
//   - kGuiIdleOff: nothing (it is a disable); the reads, the waits and the one-shot writes (golden, constants, ranges, routing): nothing,
//     the GC reset that follows a teardown returns them to their reset values.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"

namespace hardware::amd_navi3x {

class IGcInitHost {
 public:
  [[nodiscard]] virtual bool load_smu_firmware() = 0;     // 7.3 step 8
  [[nodiscard]] virtual bool start_kiq() = 0;             // 14.5 (MES pipe 1, 7.5; or the legacy KIQ)
  virtual void stop_kiq() = 0;
  [[nodiscard]] virtual bool map_kernel_queues() = 0;     // 14.6 (10.4)
  virtual void unmap_kernel_queues() = 0;
  [[nodiscard]] virtual bool test_rings() = 0;            // 14.7 (10.6)

 protected:
  constexpr IGcInitHost() = default;
  ~IGcInitHost() = default;
};

// The images of the direct CP load (14.2, 8.8): F32 takes the code copies and the jump tables; RS64 takes the cache targets and starts
// the engines (8.7 steps 1 to 4) with their start addresses.
struct CpDirectImages {
  uint64_t code[3] = {};               // PFP, ME, MEC (F32): page-aligned copies of each payload
  ConstByteView jump_table[3];
  uint32_t version[3] = {};
  CpCacheTargets rs64;                 // RS64: code, stack and start address of each engine
};

struct GcStepInputs {
  const ChipInfo* chip = nullptr;
  IpVersion gc;
  amd_core::FirmwareLoadMethod load = amd_core::FirmwareLoadMethod::kPsp;
  CpArchitecture cp = CpArchitecture::kRs64;
  GcLimits limits;                     // the gc_info table of IP discovery
  uint32_t gfx_pipes = 1;              // the gfx pipes in use (16.5)
  bool sriov = false;
  // Backdoor auto-load (step 1 and the caches of step 3).
  const AutoloadLayout* autoload = nullptr;
  uint64_t autoload_gpu = 0;
  const AutoloadImages* images = nullptr;
  VramRange vram;
  const ImuV1* imu = nullptr;          // backdoor and direct loads
  IGfxImuPower* imu_power = nullptr;   // APUs
  // PSP load with RS64 (step 5): the start addresses of the PFP, ME and MEC headers.
  uint64_t pfp_start = 0, me_start = 0, mec_start = 0;
  const CpDirectImages* direct = nullptr;   // direct load (14.2)
  // Step 6.
  AmdNavi3xHub* gfxhub = nullptr;
  const HubEnableConfig* hub_config = nullptr;
  IHdpFlush* hdp = nullptr;
  // Step 11 (NBIO 4.3).
  AmdNavi3xNbio* nbio = nullptr;
  // Step 12.
  RlcResumeConfig rlc;
  // Step 16.
  CpInterruptSet interrupts;
};

// What the steps read on the way (user space and the later steps use them).
struct GcStepFacts {
  AddrConfig addr_config;
  FixedConfig fixed;
  ConstantsResult constants;
  uint32_t imu_version = 0;
  uint32_t vm_context_cntl = 0;        // GCVM_CONTEXT1_CNTL of 9.4 step 8 (the MES ADD_QUEUE takes it)
  LoadError load_error = LoadError::None;   // the last firmware-load failure (status text)
  HubStatus hub_status = HubStatus::kOk;
};

class AmdNavi3xGcSteps final : public IGcInitSteps {
 public:
  AmdNavi3xGcSteps(AmdNavi3xGc& gc, driver::ITimeSource& time, const GcStepInputs& inputs, IGcInitHost& host)
      : gc_(gc), time_(time), in_(inputs), host_(host) {}

  [[nodiscard]] bool run(GcStep step) override;
  void undo(GcStep step) override;

  const GcStepFacts& facts() const { return facts_; }
  // The options plan_gc_init() takes for these inputs (`power_management`, `mes_kiq` and `imu_version_known` from the caller).
  GcInitOptions options(bool power_management, bool mes_kiq, bool imu_version_known) const;

 private:
  [[nodiscard]] bool load_ok(LoadError e);
  [[nodiscard]] bool run_backdoor();
  [[nodiscard]] bool run_imu_direct();
  [[nodiscard]] bool run_cp_caches();
  [[nodiscard]] bool run_gfxhub();
  [[nodiscard]] bool run_cp_direct_load();
  void program_doorbell_ranges();

  AmdNavi3xGc& gc_;
  driver::ITimeSource& time_;
  const GcStepInputs& in_;
  IGcInitHost& host_;
  GcStepFacts facts_;
};

}  // namespace hardware::amd_navi3x
