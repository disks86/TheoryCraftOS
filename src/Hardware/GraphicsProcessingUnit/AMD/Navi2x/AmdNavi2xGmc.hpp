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

// The memory controller of a GFX10.3 chip (docs/Hardware/AMD/Navi2x.md 9.3 "Enable order"): the GFXHUB 2.1, the chip's MMHUB (2.1 or
// 2.3 by the reported version) and the HDP, enabled in the order of 9.3:
//   UTCL2 harvest (Van Gogh, Rembrandt) -> GFXHUB GART enable -> MMHUB GART enable -> HDP init -> HDP flush -> fault defaults on both
//   hubs -> VMID 0 TLB flush on the MMHUB, then on the GFXHUB.
// Resuming from S0ix the GFXHUB kept its state: its harvest, enable, fault defaults and flush are skipped. A failure disables every hub
// this call enabled and names the step. The Navi 21 UMC (ECC) init that follows the hubs is AmdNavi2xUmc's.
//
// Locking: enable() and disable() run during bring-up and reset, one thread at a time; the hubs' flush() may then be used from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHdp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"

namespace hardware::amd_navi2x {

enum class GmcStep : uint8_t { kNone, kUtcl2Harvest, kGfxhub, kMmhub, kFaultDefaults, kMmhubFlush, kGfxhubFlush };
const char* gmc_step_name(GmcStep step);

struct GmcConfig {
  HubConfig hub;                  // the apertures, the same on both hubs
  bool s0ix_resume = false;
  bool direct_hdp_flush = false;  // a virtual function, or the remap page is not used (7.2 step 3)
  uint32_t shader_arrays = 0;     // SE x SA of the chip (the UTCL2 harvest bitmap is limited to it)
};

class AmdNavi2xGmc {
 public:
  // `id` comes from identify_from_discovery() (which refuses an MMHUB or HDP version 1.3 does not list).
  AmdNavi2xGmc(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id);
  AmdNavi2xGmc(const AmdNavi2xGmc&) = delete;
  AmdNavi2xGmc& operator=(const AmdNavi2xGmc&) = delete;

  bool supported() const { return supported_; }
  AmdNavi2xHub& gfxhub() { return gfxhub_; }
  AmdNavi2xHub& mmhub() { return mmhub_; }
  AmdNavi2xHdp& hdp() { return hdp_; }
  // The UTCL2 bypass mask the last enable() wrote (0: none written).
  uint32_t utcl2_bypass_mask() const { return utcl2_mask_; }

  // 9.3 enable order. `failed` gets the step that failed (kNone on success).
  [[nodiscard]] HubStatus enable(const GmcConfig& config, GmcStep* failed);
  // Both hubs off (shutdown, or after a failed bring-up step above the memory controller). `s0ix_entry` (15.7): the APU enters S0ix, the
  // GFXHUB keeps its state and only the MMHUB is disabled.
  void disable(bool virtual_function, bool s0ix_entry = false);
  // The client a fault on `hub` names (9.3 tables), or nullptr.
  const char* client_name(HubKind hub, bool write, uint32_t cid) const;

 private:
  const Navi2xIdentity& id_;
  bool supported_;
  uint32_t gc_bases_[3];
  AmdNavi2xHub gfxhub_;
  AmdNavi2xHub mmhub_;
  AmdNavi2xHdp hdp_;
  uint32_t utcl2_mask_ = 0;
};

}  // namespace hardware::amd_navi2x
