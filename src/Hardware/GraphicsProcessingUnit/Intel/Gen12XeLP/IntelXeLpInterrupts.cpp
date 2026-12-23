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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
}

intel_mem::InterruptConfig interrupt_config(const XeLpTopology& topology, const XeLpInterruptConfig& config) {
  intel_mem::InterruptConfig c;
  c.engines = engine_set(topology);
  c.execlists = !config.guc_submission;
  c.pm_events = 0;
  return c;
}

IntelXeLpInterrupts::IntelXeLpInterrupts(intel_mem::IntelMemUncore& uncore, const XeLpIdentity& identity, const XeLpTopology& topology,
                                         const XeLpInterruptConfig& config)
    : uncore_(uncore), dg1_(identity.subplatform == Subplatform::Dg1), config_(config), gt_(uncore, interrupt_config(topology, config)) {}

MemStatus IntelXeLpInterrupts::disable() {
  if (uncore_.raw_read32(reg::kGfxMstrIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (dg1_) uncore_.raw_write32(reg::kDg1MstrTileIntr, 0);
  if (MemStatus s = gt_.reset(); s != MemStatus::Ok) [[unlikely]] return s;
  uncore_.raw_write32(reg::kGuMiscIer, 0);
  uncore_.raw_write32(reg::kGuMiscImr, kAllOnes);
  const uint32_t iir = uncore_.raw_read32(reg::kGuMiscIir);
  if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (iir != 0) uncore_.raw_write32(reg::kGuMiscIir, iir);
  return MemStatus::Ok;
}

void IntelXeLpInterrupts::enable_master() {
  if (dg1_) {
    uncore_.raw_write32(reg::kDg1MstrTileIntr, kMasterEnable);
    (void)uncore_.raw_read32(reg::kDg1MstrTileIntr);   // posting read
  } else {
    gt_.enable_master();
    (void)uncore_.raw_read32(reg::kGfxMstrIrq);
  }
}

MemStatus IntelXeLpInterrupts::enable() {
  if (uncore_.raw_read32(reg::kGfxMstrIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (config_.guc_loaded) {
    uncore_.raw_write32(reg::kGucSgIntrEnable, uint32_t{kGucToHost} << 16);
    uncore_.raw_write32(reg::kGucSgIntrMask, ~(uint32_t{kGucToHost} << 16));
  }
  uncore_.raw_write32(reg::kGuMiscImr, ~kGuMiscGse);
  uncore_.raw_write32(reg::kGuMiscIer, kGuMiscGse);
  // The wave 1 enable programs the engine fields and sets GFX_MSTR_IRQ's enable last; DG1 then enables its tile register.
  if (MemStatus s = gt_.enable(); s != MemStatus::Ok) [[unlikely]] return s;
  enable_master();
  return MemStatus::Ok;
}

bool IntelXeLpInterrupts::fast_check(XeLpPending* pending) {
  *pending = XeLpPending{};
  if (!dg1_) return gt_.fast_check(&pending->master, true);
  uncore_.raw_write32(reg::kDg1MstrTileIntr, 0);
  const uint32_t tile = uncore_.raw_read32(reg::kDg1MstrTileIntr);
  pending->tile = tile;
  if (tile == kAllOnes) [[unlikely]] {
    pending->master = kAllOnes;
    return false;
  }
  if ((tile & kTile0) == 0) {
    uncore_.raw_write32(reg::kDg1MstrTileIntr, kMasterEnable);
    return false;
  }
  const uint32_t master = uncore_.raw_read32(reg::kGfxMstrIrq);
  pending->master = master;
  if (master == kAllOnes) [[unlikely]] return false;
  uncore_.raw_write32(reg::kGfxMstrIrq, master);   // acknowledged by writing the value back (14.2 step 1, DG1)
  return true;
}

MemStatus IntelXeLpInterrupts::service(const XeLpPending& pending, XeLpInterruptReport* report) {
  *report = XeLpInterruptReport{};
  if (pending.master == kAllOnes) [[unlikely]] return MemStatus::Dead;
  // Step 2: the GT banks.
  if (MemStatus s = gt_.service(pending.master & ~kMasterEnable, &report->gt, false); s != MemStatus::Ok) [[unlikely]] return s;
  // Step 3.
  report->display = (pending.master & kMasterDisplay) != 0;
  report->pcu = (pending.master & kMasterPcu) != 0;
  if (pending.master & kMasterGuMisc) {
    const uint32_t iir = uncore_.raw_read32(reg::kGuMiscIir);
    if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (iir != 0) uncore_.raw_write32(reg::kGuMiscIir, iir);
    report->gu_misc = iir;
  }
  // Step 4.
  if (dg1_) uncore_.raw_write32(reg::kDg1MstrTileIntr, kMasterEnable);
  else gt_.enable_master();
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
