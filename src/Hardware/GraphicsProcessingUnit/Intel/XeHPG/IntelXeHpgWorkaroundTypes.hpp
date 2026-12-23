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

// The shape of one workaround rule of docs/Hardware/Intel/XeHPG.Workarounds.md, as generate_workarounds.py writes the tables
// (IntelXeHpgWorkaroundTables.hpp). A rule is a condition (all terms must hold) and one register action; a workaround with several actions
// is several rules with the same name.
#pragma once
#include <stdint.h>

namespace hardware::intel_xehpg {

// Where a rule's action goes (Workarounds.md 1, "Where it is applied"; XeHPG.md 7.2).
enum class WaList : uint8_t {
  Gt,          // gt_was / gt_tunings: MMIO at GT initialization and after every GT reset
  Engine,      // engine_was / engine_tunings: MMIO at engine initialization, and the GuC's save/restore list
  Context,     // lrc_was / lrc_tunings: loaded into the default context image (10.2)
  Whitelist,   // register_whitelist: a RING_FORCE_TO_NONPRIV slot of the engine
};

// Which table of the companion the rule comes from: section 1 (the xe driver's rule tables) or section 2 (what i915 applies beyond them).
enum class WaSource : uint8_t { Xe, I915 };

// --- Condition terms
inline constexpr uint8_t kWaPlatformAny = 0;
inline constexpr uint8_t kWaPlatformDg2 = 1;    // PLATFORM(DG2): DG2 and ATS-M
inline constexpr uint8_t kWaPlatformAtsM = 2;   // ATS-M only (i915's tuning row)

// flags
inline constexpr uint8_t kWaFirstRenderCompute = 1u << 0;   // applied once, on the first render or compute engine of the GT
inline constexpr uint8_t kWaEvenInstance = 1u << 1;         // VCS0, VCS2, ...
inline constexpr uint8_t kWaPerEngine = 1u << 2;            // a GT rule repeated for every matching engine (the register is per engine)
inline constexpr uint8_t kWaNotRenderClass = 1u << 3;       // every class but render

struct WaCondition {
  uint16_t graphics_min = 0, graphics_max = 0;   // inclusive, version x 100; both 0: no graphics-version term
  uint16_t media_min = 0, media_max = 0;         // likewise for the media IP
  uint8_t platform = kWaPlatformAny;
  uint8_t die = 0;                               // a Die value (SUBPLATFORM(DG2, Gxx)); 0: any
  uint8_t engine_classes = 0;                    // bit per intel_mem::EngineClass; 0: no engine-class term
  uint8_t flags = 0;
  uint8_t stepping_from = 0;                     // graphics stepping >= this (Stepping codes)
  uint8_t stepping_before = 0xFF;                // graphics stepping < this; 0xFF: no upper bound (a future stepping is above all)
};

// --- Register action
inline constexpr uint8_t kWaRegEngineBase = 1u << 0;   // `offset` is relative to the engine's MMIO base
inline constexpr uint8_t kWaRegMcr = 1u << 1;          // multicast/replicated (as the companion notes it)
inline constexpr uint8_t kWaRegMasked = 1u << 2;       // bits 31:16 are write enables for 15:0

// RING_FORCE_TO_NONPRIV access codes (XeHPG.md 5.2), placed at bits 29:28.
inline constexpr uint32_t kNonprivReadWrite = 0u << 28, kNonprivReadOnly = 1u << 28, kNonprivWriteOnly = 2u << 28;

struct WaRule {
  const char* name;      // "14011060649", or "Tuning: ..." for tunings
  WaList list;
  WaSource source;
  WaCondition when;
  uint32_t offset;       // absolute (from BAR 0, as the GT names it) or engine-relative
  uint8_t reg_flags;
  uint32_t clear;        // bits the action replaces (SET: the bits; CLR: the bits; FIELD_SET: the field). Whitelist: 0
  uint32_t set;          // their new value. Whitelist: the access code
  uint32_t read_mask;    // bits that read back as written; 0: not verifiable (write-only or self-clearing)
};

// Mesa's platform identifiers of Workarounds.md section 4.
inline constexpr uint16_t kMesaDg2G10 = 1u << 0, kMesaDg2G11 = 1u << 1, kMesaDg2G12 = 1u << 2, kMesaAtsmG10 = 1u << 3,
                          kMesaAtsmG11 = 1u << 4, kMesaMtlU = 1u << 5, kMesaMtlH = 1u << 6, kMesaArlU = 1u << 7, kMesaArlH = 1u << 8;

// One row of section 4: a workaround that user space (the Mesa drivers) applies.
struct UserWorkaround {
  uint64_t id;               // Intel workaround numbers have up to 11 digits
  uint16_t platforms;          // kMesa* bits where the workaround applies at every stepping
  bool arl_u_early_only;       // listed for ARL_U only as "ARL_U[a0..b0]" (Mesa never applies those: see the companion)
  const char* action;          // what user space does ("" when the database knows it but no code refers to it)
  const char* used_in;         // the Mesa files that test for it ("" likewise)
};

// One 3D state header of the default render context (Workarounds.md section 3, Wa_14019789679).
struct DefaultContextHeader {
  const char* command;
  uint8_t dwords;
};

}  // namespace hardware::intel_xehpg
