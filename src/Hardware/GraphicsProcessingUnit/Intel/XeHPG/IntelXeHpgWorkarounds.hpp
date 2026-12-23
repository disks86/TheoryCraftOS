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

// Workarounds and tunings (docs/Hardware/Intel/XeHPG.md 7.2, 7.3, 16 and XeHPG.Workarounds.md): the generated rules evaluated for one
// device, GT and engine into the three save/restore lists of 7.2 plus the register whitelist, the lists applied by MMIO and verified by
// reading back, the engine list turned into the GuC's save/restore list, and the user-space workarounds as facts.
//
// Rule evaluation (decisions where the companion is silent, listed in the status file):
//  - a GRAPHICS_VERSION term holds only on the GT that carries the graphics IP (DG2's single GT, the primary GT of Meteor Lake), a
//    MEDIA_VERSION term only on the GT that carries the media IP (DG2's single GT with media 12.55, the media GT of Meteor Lake), and
//    PLATFORM / SUBPLATFORM terms only on DG2 / ATS-M. That is why the companion lists SQCNT1 and XELPMP_SQCNT1 (both 0x8718) separately.
//  - a context rule without an engine class applies to every engine class, as the xe tables are written;
//  - the i915 rows of section 2 are applied in addition to section 1 (the union): where both name a register the entries merge, and two
//    entries that want different values for one bit are a conflict (the build reports Invalid; a host test checks that no platform,
//    stepping or engine has one).
//
// Lists: entries are kept sorted by offset with one entry per register (merged as above). A masked register is written
// `(clear << 16) | set`; a register whose action replaces all 32 bits is written as is; any other is read (steered if it is replicated on
// that GT, 6.3), cleared, set and written (multicast). Verification reads every entry back (steered) and compares the read mask.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkaroundTables.hpp"

namespace hardware::intel_mem {
class IntelMemMcr;
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

struct WaEntry {
  uint32_t offset = 0;      // from BAR 0 as the GT names it (an engine register with its base added)
  uint32_t clear = 0;
  uint32_t set = 0;
  uint32_t read_mask = 0;
  uint8_t reg_flags = 0;    // kWaRegMcr, kWaRegMasked (never kWaRegEngineBase: the base is applied)
  bool full_value() const { return clear == 0xFFFFFFFFu; }
  // The value a masked register is written with.
  uint32_t masked_value() const { return (clear << 16) | (set & 0xFFFFu); }
};

class WaRegisterList {
 public:
  static constexpr uint32_t kCapacity = 48;
  // Adds or merges one entry. Ok; Invalid when it conflicts with the entry already on the list for that register (a bit wanted 0 by one
  // and 1 by the other, or the register named masked by one and plain by the other); NoSpace when the list is full.
  [[nodiscard]] XeHpgStatus add(const WaEntry& entry);
  ArrayView<const WaEntry> entries() const { return ArrayView<const WaEntry>(entries_, count_); }
  uint32_t size() const { return count_; }
  const WaEntry* find(uint32_t offset) const;
  void clear() { count_ = 0; }

 private:
  WaEntry entries_[kCapacity];
  uint32_t count_ = 0;
};

// Whether a rule holds for the device and GT; for an engine rule, `engine` is the engine (null for a GT-level evaluation) and
// `first_render_compute` says whether it is the first render or compute engine of its GT.
bool wa_rule_matches(const WaRule& rule, const XeHpgIdentity& identity, GtKind gt, const XeHpgEngine* engine, bool first_render_compute);

// The GT list of one GT (7.2, 7.3): gt_was and gt_tunings, with the per-engine GT rules repeated for every matching engine of `engines`.
[[nodiscard]] XeHpgStatus build_gt_workarounds(const XeHpgIdentity& identity, GtKind gt, const XeHpgEngineList& engines, WaRegisterList* out);
// The engine list of one engine: engine_was and engine_tunings, then its whitelist (below) as RING_FORCE_TO_NONPRIV entries, so that the
// GuC restores the slots too. NoSpace when the engine needs more than 12 whitelist slots.
[[nodiscard]] XeHpgStatus build_engine_workarounds(const XeHpgIdentity& identity, const XeHpgEngineList& engines, const XeHpgEngine& engine,
                                                   WaRegisterList* out);
// The context list of the engine class of `engine` (lrc_was and lrc_tunings), with engine registers at that engine's base.
[[nodiscard]] XeHpgStatus build_context_workarounds(const XeHpgIdentity& identity, const XeHpgEngine& engine, WaRegisterList* out);

// --- The register whitelist (RING_FORCE_TO_NONPRIV, XeHPG.md 5.2)
inline constexpr uint32_t kNonprivSlots = 12;
inline constexpr uint32_t kNonprivSlotBase = 0x4d0;   // + 4 * i, from the engine base
// A slot naming one register: bits 25:2 the offset, 29:28 the access code, range 0 (one register).
constexpr uint32_t nonpriv_slot(uint32_t offset, uint32_t access) { return (offset & 0x03FFFFFCu) | (access & (3u << 28)); }
// Unused slots name the engine's RING_NOPID (base + 0x94), read only: a register user space may read anyway.
inline constexpr uint32_t kNonprivUnusedOffset = 0x94;
struct WaWhitelist {
  uint32_t slots[kNonprivSlots] = {};
  uint32_t used = 0;
};
[[nodiscard]] XeHpgStatus build_whitelist(const XeHpgIdentity& identity, const XeHpgEngine& engine, WaWhitelist* out);

// --- Applying a list (7.2)
struct WaApplyResult {
  uint32_t written = 0;
  uint32_t verified = 0;
  uint32_t failed_offset = 0;   // the register that did not read back (Invalid) or read all-ones (Dead)
};
// Writes every entry, then reads every entry with a read mask back. `uncore` and `mcr` are the GT's (the media GT's own on Meteor Lake).
// NoWake when a well cannot be woken; Dead when a read-modify-write source reads all-ones; Invalid when a register does not read back.
[[nodiscard]] XeHpgStatus apply_workarounds(const XeHpgIdentity& identity, GtKind gt, const WaRegisterList& list, intel_mem::IntelMemUncore& uncore,
                                            intel_mem::IntelMemMcr& mcr, WaApplyResult* result);

// --- The GuC's save/restore list (7.2): the engine list's registers with the flags the GuC needs.
struct WaGucRegister {
  uint32_t offset = 0;
  bool masked = false;
  bool steered = false;       // a replicated register: the GuC reads it at `group` / `instance`
  uint8_t group = 0, instance = 0;
};
// Writes the entries into `out`; returns the count, or the count needed when `out` is too short (nothing written then).
uint32_t guc_save_restore_list(const XeHpgIdentity& identity, const XeHpgTopology& topology, const WaRegisterList& engine_list,
                               ArrayView<WaGucRegister> out);

// --- 16.2: what user space does on this device.
// The Mesa platform bit of the device (kMesa*), 0 for none.
uint16_t mesa_platform(const XeHpgIdentity& identity);
// Whether a row of Workarounds.md section 4 applies to the device as Mesa decides it (the bracketed ARL_U steppings never do).
bool user_workaround_applies(const UserWorkaround& wa, const XeHpgIdentity& identity);
// The row of a workaround number, or null.
const UserWorkaround* find_user_workaround(uint64_t id);

}  // namespace hardware::intel_xehpg
