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

// Engine and GT reset of the family (docs/Hardware/Intel/XeHPG.md 15.4) on top of the memory-and-submission unit's IntelMemReset, which
// carries the procedure (stop the streamer, the RING_RESET_CTL readiness handshake and its catastrophic-error path, the SFC forced lock,
// GDRST with its waits, the release; the full reset's three attempts; the Meteor Lake media GT's GSC handshake). What this layer adds:
//
//  - the GDRST domain bits of 15.4 checked against IntelMemReset's at bring-up (`check_reset_domains`);
//  - the engines a reset takes with it: RCS and every CCS share the render domain, so resetting one resets them all (`reset_engine` reports
//    which engines of the list lost their state);
//  - Wa_22011100796 on ATS-M as well as DG2 (every engine domain reset on its own before the full reset, errors ignored): IntelMemReset
//    applies it to its Dg2 platform only, and ATS-M is DG2 silicon;
//  - the two GTs of Meteor Lake reset independently, each through its own GDRST (0x941c and 0x38941c): one object per GT.
//
// After a full reset the GT has lost everything of 7.1 from the workarounds on: the caller redoes the per-GT initialization.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

// 15.4: GDRST bits: 0 full GT; 1 render (RCS and all CCS); 2 copy; 3 GuC; 5 + n VCSn; 13 + n VECSn; 17 + n SFCn; 21 GSC.
inline constexpr uint32_t kGdrstFull = 1u << 0, kGdrstRender = 1u << 1, kGdrstCopy = 1u << 2, kGdrstGuc = 1u << 3, kGdrstGsc = 1u << 21;
constexpr uint32_t gdrst_vcs(uint32_t n) { return 1u << (5 + n); }
constexpr uint32_t gdrst_vecs(uint32_t n) { return 1u << (13 + n); }
constexpr uint32_t gdrst_sfc(uint32_t n) { return 1u << (17 + n); }
// The domain bit of an engine of this family (0 for one the family does not have).
uint32_t documented_reset_bit(intel_mem::EngineClass engine_class, uint32_t instance);

enum class ResetFlavour : uint8_t {
  Xe,     // GDRST polled 5 ms once (xe; also what 15.4 gives for the full reset)
  I915,   // 2 ms, written and polled a second time below 12.70, then 50 us
};

class XeHpgGtReset {
 public:
  XeHpgGtReset(const XeHpgIdentity& identity, const XeHpgEngineList& engines, intel_mem::IntelMemUncore& uncore, ResetFlavour flavour);
  XeHpgGtReset(const XeHpgGtReset&) = delete;
  XeHpgGtReset& operator=(const XeHpgGtReset&) = delete;

  // Every engine of the list has the domain bit of 15.4 in IntelMemReset, and GDRST is where 15.4 puts it for this GT. Invalid (with the
  // first differing engine in `*bad`, null for the GT's own register) otherwise.
  [[nodiscard]] XeHpgStatus check_reset_domains(const XeHpgEngine** bad = nullptr) const;

  // The engine reset of 15.4 for one engine of the list. `*affected` (bit i: engines.engines[i]) gets every engine whose state the reset
  // took: the engine itself, and on the render domain RCS0 and every CCS. BadArgument for an engine not in the list; Timeout when the
  // engine did not get ready (nothing was reset) or GDRST did not clear; NoWake / Dead.
  [[nodiscard]] XeHpgStatus reset_engine(intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* affected = nullptr);
  // The full GT reset of 15.4: on DG2 / ATS-M every engine domain on its own first (Wa_22011100796, errors ignored); on the Meteor Lake
  // media GT with its GSC engine the GSC handshake of Wa_14015076503, or, when `gsc_idle`, every engine domain but the GSC's instead of
  // the full-reset bit. Timeout / NoWake / Dead from IntelMemReset.
  [[nodiscard]] XeHpgStatus reset_gt(bool gsc_idle = false);

  // The engines of the list that share a reset domain with `engines.engines[index]` (itself included).
  uint32_t shared_domain_mask(uint32_t index) const;
  const intel_mem::ResetReport& report() const { return reset_.report(); }
  const intel_mem::ResetConfig& config() const { return config_; }

 private:
  static intel_mem::ResetConfig make_config(const XeHpgEngineList& engines, ResetFlavour flavour);

  XeHpgIdentity identity_;
  XeHpgEngineList engines_;
  intel_mem::IntelMemUncore& uncore_;
  intel_mem::ResetConfig config_;
  intel_mem::IntelMemReset reset_;
};

}  // namespace hardware::intel_xehpg
