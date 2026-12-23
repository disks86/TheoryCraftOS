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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxFini.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::gc;

void AmdGfx9GfxFini::note(GfxFiniResult* result, GcStatus status) {
  if (status != GcStatus::kOk && result->status == GcStatus::kOk) [[unlikely]] result->status = status;
}

uint32_t AmdGfx9GfxFini::deactivate_all_hqds() {
  uint32_t stuck = 0;
  AmdGfx9Gc::QueueSelection selected(gc_, 1, 0, 0, 0);
  for (uint32_t me = 1; me <= kMecCount; ++me) {
    for (uint32_t pipe = 0; pipe < kPipesPerMec; ++pipe) {
      for (uint32_t queue = 0; queue < kQueuesPerPipe; ++queue) {
        selected.select(me, pipe, queue, 0);
        if (kCpHqdActive_Active.take(gc_.read(kCpHqdActive)) == 0) continue;
        // Decision D32: the request is cleared again afterwards (an APU mode-2 reset keeps the HQD registers, 7.12 step 5).
        gc_.write(kCpHqdDequeueRequest, 1);
        if (!gc_.poll(kCpHqdActive, kCpHqdActive_Active.mask(), 0, kUsualTimeoutUs, 1)) [[unlikely]] {
          ++stuck;
          gc_.write(kCpHqdActive, 0);
        }
        gc_.write(kCpHqdDequeueRequest, 0);
      }
    }
  }
  return stuck;
}

GfxFiniResult AmdGfx9GfxFini::fini(const GfxFiniParams& params) {
  GfxFiniResult result;
  const Chip chip = gc_.chip();
  const bool graphics = chip_info(chip).graphics;
  // Step 1.
  note(&result, gc_.enable_cp_fault_interrupts(false));
  // Step 2.
  if (!params.ras_fatal && params.kiq != nullptr) {
    for (const KernelQueue& queue : params.queues) {
      amd_core::UnmapQueue unmap;
      unmap.action = amd_core::UnmapAction::kReset;
      unmap.engine = amd_core::KiqEngine::kCompute;
      unmap.doorbell_slot = queue.doorbell_dword;
      const amd_core::KiqStatus status = params.kiq->unmap_queue(unmap);
      if (status != amd_core::KiqStatus::kOk) [[unlikely]] {
        if (result.unmap == amd_core::KiqStatus::kOk) result.unmap = status;
        continue;
      }
      ++result.unmapped;
    }
  }
  // Step 3.
  if (gc_.virtual_function()) {
    if (graphics) note(&result, gc_.cp_gfx_enable(false));
    gc_.update(kCpPqWptrPollCntl, kCpPqWptrPollCntl_En.mask(), 0);
    return result;
  }
  const bool mode2 = params.reason == GfxFiniReason::kApuMode2Reset && chip_info(chip).apu;
  // Step 4.
  if (mode2) result.hqds_stuck = deactivate_all_hqds();
  // Step 5.
  if (params.reason == GfxFiniReason::kUnload || mode2) {
    const GcStatus status = cp_.kiq_fini();
    if (status == GcStatus::kTimeout) [[unlikely]] {
      result.kiq_timeout = true;
    } else {
      note(&result, status);
    }
  }
  // Step 6.
  if (graphics) note(&result, gc_.cp_gfx_enable(false));
  note(&result, gc_.cp_compute_enable(false));
  // Step 7.
  const bool in_reset = params.reason == GfxFiniReason::kReset || params.reason == GfxFiniReason::kApuMode2Reset;
  if (chip != Chip::kAldebaran && !(in_reset && params.xgmi_cpu_attached)) {
    result.serdes_timeout = gc_.rlc_stop(params.config) == GcStatus::kTimeout;
    result.rlc_stopped = true;
  }
  return result;
}

}  // namespace hardware::amd_gfx9
