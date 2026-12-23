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

// The graphics-core part of hardware fini and suspend, docs/Hardware/AMD/Vega.md 7.12 steps 1-7: the CP fault interrupts released, the
// kernel compute queues unmapped through the KIQ (unless a RAS fatal error froze the data fabric), the VF exit (graphics pipe halted,
// CP_PQ_WPTR_POLL_CNTL.EN cleared), the HQD deactivation before an APU mode-2 reset, the KIQ fini when unloading or before that reset,
// the CP halt and the RLC stop (not on GC 9.4.2, not during the reset of a GPU attached to the CPU over XGMI). The blocks that follow
// (SDMA 13.1.3, GMC gart_disable, IH disable, NBIO hw_fini) are called by the device after this, in that order.
// No state of its own; runs from the device's power path.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Cp.hpp"

namespace hardware::amd_gfx9 {

enum class GfxFiniReason : uint8_t {
  kSuspend,           // suspend to RAM or idle
  kUnload,            // the driver unbinds (step 5 runs)
  kReset,             // a reset other than an APU mode 2
  kApuMode2Reset,     // steps 4 and 5 run
};

struct GfxFiniParams {
  GcConfig config;
  GfxFiniReason reason = GfxFiniReason::kSuspend;
  ArrayView<const KernelQueue> queues;        // the kernel compute queues the KIQ mapped (step 2)
  amd_core::AmdCoreKiq* kiq = nullptr;        // null when the KIQ never came up: step 2 is then skipped
  bool ras_fatal = false;                     // a RAS fatal interrupt froze the data fabric: no KIQ traffic
  bool xgmi_cpu_attached = false;             // the GPU is attached to the CPU over XGMI (step 7 is skipped during a reset)
};

struct GfxFiniResult {
  GcStatus status = GcStatus::kOk;            // the first register-path failure (RLCG refusal on a VF); the sequence still ran
  amd_core::KiqStatus unmap = amd_core::KiqStatus::kOk;   // the first UNMAP_QUEUES failure of step 2
  uint32_t unmapped = 0;                      // queues step 2 unmapped
  uint32_t hqds_stuck = 0;                    // step 4: queues that stayed active (CP_HQD_ACTIVE then cleared by hand)
  bool kiq_timeout = false;                   // step 5: the KIQ did not go inactive (forced off)
  bool serdes_timeout = false;                // step 7
  bool rlc_stopped = false;
};

class AmdGfx9GfxFini {
 public:
  AmdGfx9GfxFini(AmdGfx9Gc& gc, AmdGfx9Cp& cp) : gc_(gc), cp_(cp) {}
  AmdGfx9GfxFini(const AmdGfx9GfxFini&) = delete;
  AmdGfx9GfxFini& operator=(const AmdGfx9GfxFini&) = delete;

  // 7.12 steps 1-7. Never stops half-way on bare metal: a failing queue or KIQ is reported and the rest of the sequence still runs, so
  // that the CP is halted whatever happened (a shutdown must not leave an engine fetching memory that is about to be freed).
  [[nodiscard]] GfxFiniResult fini(const GfxFiniParams& params);

  // Step 4 on its own: every HQD of both MECs that is active is asked to dequeue and polled inactive; one that stays active is forced
  // off. Returns the number of such queues.
  [[nodiscard]] uint32_t deactivate_all_hqds();

 private:
  void note(GfxFiniResult* result, GcStatus status);

  AmdGfx9Gc& gc_;
  AmdGfx9Cp& cp_;
};

}  // namespace hardware::amd_gfx9
