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

// Which Gen9 device a PCI function is (docs/Hardware/Intel/Gen9Skylake.md section 1): platform, GT size, big core or LP ("Gen9 LP":
// Broxton/Apollo Lake and Gemini Lake), the stepping from the revision ID (1.2), and the fixed features of the family (1.3).
//
// Comet Lake behaves as Coffee Lake everywhere unless a rule names it (1.1); the helpers below take that into account.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklDeviceTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"

namespace hardware::intel_skl {

// Steppings in the order of their names (the order the workaround conditions compare in). Future: a revision above the last listed one,
// newer than every listed stepping. None: the platform has no stepping table (Coffee Lake, Comet Lake).
enum class Stepping : uint8_t { None, A0, B0, C0, D0, D1, E0, F0, G0, H0, I1, J0, Future };
const char* stepping_name(Stepping stepping);

// The stepping a revision ID means on a platform (1.2): a revision not in the table counts as the next higher listed one; one above the
// last entry as Future; Skylake revisions below 0x6 (pre-production) as the first entry.
Stepping stepping_for(intel_mem::Platform platform, uint8_t revision);

// The engines of the family (3.1), as bits of an EngineMask.
enum class Engine : uint8_t { Rcs0 = 0, Bcs0 = 1, Vcs0 = 2, Vcs1 = 3, Vecs0 = 4 };
inline constexpr uint32_t kEngineCount = 5;
using EngineMask = uint8_t;
constexpr EngineMask engine_bit(Engine engine) { return static_cast<EngineMask>(1u << static_cast<uint8_t>(engine)); }

struct EngineInfo {
  Engine engine;
  intel_mem::EngineClass engine_class;
  uint8_t instance;
  uint32_t base;              // MMIO base (3.1)
  uint32_t reset_bit;         // GDRST domain bit (3.1)
  uint32_t interrupt_bank;    // GT interrupt bank (14)
  uint32_t interrupt_shift;   // 0: bits 15:0 of the bank, 16: bits 31:16
  uint32_t mocs_base;         // control MOCS table (9.4)
  const char* name;
};
const EngineInfo& engine_info(Engine engine);

struct IntelSklIdentity {
  uint16_t device_id = 0;
  uint8_t revision = 0;
  intel_mem::Platform platform = intel_mem::Platform::Count;
  GtSize gt = GtSize::Gt1;
  Stepping stepping = Stepping::None;
  const char* label = "";
  const char* name = "";

  bool lp() const { return gt == GtSize::Lp3x6 || gt == GtSize::Lp2x6; }   // Broxton and Gemini Lake
  bool big_core() const { return !lp(); }
  bool is(intel_mem::Platform p) const { return platform == p; }
  bool skylake() const { return platform == intel_mem::Platform::Skylake; }
  bool broxton() const { return platform == intel_mem::Platform::Broxton; }
  bool kaby_lake() const { return platform == intel_mem::Platform::KabyLake; }
  bool gemini_lake() const { return platform == intel_mem::Platform::Geminilake; }
  bool coffee_lake() const { return platform == intel_mem::Platform::CoffeeLake; }
  bool comet_lake() const { return platform == intel_mem::Platform::CometLake; }
  // Coffee Lake rules that Comet Lake follows ("behaves as Coffee Lake everywhere unless stated").
  bool coffee_or_comet() const { return coffee_lake() || comet_lake(); }
  // Stepping comparisons on the platform's own table (false on another platform).
  bool stepping_before(intel_mem::Platform p, Stepping s) const { return platform == p && stepping < s; }
  bool stepping_from(intel_mem::Platform p, Stepping s) const { return platform == p && stepping >= s; }
  bool gt3_or_gt4() const { return gt == GtSize::Gt3 || gt == GtSize::Gt4; }

  // The device for the memory-and-submission unit.
  intel_mem::IntelMemDevice mem_device() const;
};

// Finds the device in the table of 1.1. False for an ID the table does not list (the unit does not drive it).
[[nodiscard]] bool identify(uint16_t device_id, uint8_t revision, IntelSklIdentity* out);
// The table entry of an ID, or null.
const DeviceEntry* find_device(uint16_t device_id);

// The fixed features of 1.3.
struct IntelSklFeatures {
  EngineMask engines = 0;               // as designed for the GT size (the FUSE2 media field may remove a pair: IntelSklTopology)
  bool has_llc = false;                 // big core
  bool coherent_ggtt = false;           // CPU writes through the aperture are coherent (big core)
  uint32_t crystal_khz = 0;             // reference of the CS timestamp: 24000 big core, 19200 LP
  uint32_t expected_timestamp_khz = 0;  // what user mode expects: 12000 big core, 19200 LP (15.5)
  uint32_t dma_address_bits = 39;
  bool astc_hdr = false;                // LP only
  bool second_vebox = false;            // GT3/GT4: a second VEBox slice behind VECS0 (not an engine)
  uint32_t threads_per_eu = 7;          // 7 big core, 6 LP
  uint32_t render_context_pages = 22;   // 7.3
  uint32_t other_context_pages = 2;
};
IntelSklFeatures features_of(const IntelSklIdentity& identity);

}  // namespace hardware::intel_skl
