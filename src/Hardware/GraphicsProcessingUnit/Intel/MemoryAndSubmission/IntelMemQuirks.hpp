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

// The memory and submission quirks of docs/Hardware/Intel/MemoryAndSubmission.md section 16 that are not part of another file's sequence:
// the GTT workarounds of section 7 step 6 (L3 lower-region allocation, the GAMW 64 KiB page enable, the GTT cache and 2 MiB pages), the
// Meteor Lake A-stepping L3 bank fuse, and the policy questions other code asks (idle before unmapping on Ironlake with VT-d, stolen memory
// for user objects on Meteor Lake revision 0, read-only mappings, the mandatory command parser, relocations into the GGTT on Sandy Bridge).
//
// The quirks implemented elsewhere: i830/i845G ring tail (IntelMemRing), chipset flush (IntelMemTlb), Ironlake dummy write and the GT FIFO
// (IntelMemUncore), the Sandy Bridge video tail handshake (IntelMemRingEngine), the Sandy Bridge guard pages (IntelMemGgtt), the Ivy Bridge
// ECOBUS probe, the gen 6 to 8 thread-status wait, the gen 9 fallback and the gen 12 reset value (IntelMemForcewake), the Haswell sleep
// messages around MI_SET_CONTEXT (IntelMemRing), the Broxton / Cherryview GTT serialisation (IntelMemGgtt), the uncached GTT mapping
// (gtt_write_combining_allowed), the gen 12 timestamp restore (IntelMemContext), the reset workarounds (IntelMemReset), Meteor Lake stolen
// memory (IntelMemStolen), MI_UPDATE_GTT's 511 entries and Wa_22019338487 (IntelMemGgtt), the steering rules (IntelMemMcr), the Valleyview
// RPS rules (IntelMemRps) and the Ice Lake context timestamp clock (IntelMemClock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

class IntelMemQuirks {
 public:
  static constexpr uint32_t kGtCacheEnable = 0x4024;      // HSW_GTT_CACHE_EN
  static constexpr uint32_t kGtCacheEnableValue = 0xf0007fff;
  static constexpr uint32_t kGamwEcoDevRwIa = 0x4080;     // GEN8_GAMW_ECO_DEV_RW_IA
  static constexpr uint32_t kGamw64KEnable = 0xf;         // bits 3:0
  static constexpr uint32_t kL3LraGpgpu = 0x4dd4;         // GEN8_L3_LRA_1_GPGPU
  static constexpr uint32_t kL3LraBig = 0x67f1427f, kL3LraSmall = 0x5ff101ff;
  static constexpr uint32_t kXehpFuse4 = 0x9114, kMtlGtActivityFactor = 0x138010;

  // The value GEN8_L3_LRA_1_GPGPU takes on this platform (0: not written).
  static uint32_t l3_lra_value(const IntelMemDevice& device);
  // HSW_GTT_CACHE_EN on gen 8 to 11 (false elsewhere): 0 when 2 MiB pages are in use, else 0xf0007fff.
  [[nodiscard]] static bool gtt_cache_value(const IntelMemDevice& device, bool uses_2m_pages, uint32_t* value);

  // Section 7 step 6's GTT workarounds for this device: the L3 allocation, the 64 KiB page enable (gen 8 to 10, when 64 KiB pages are
  // used: the PPGTT sets IPS in its directory entries, this switches the hardware side on), and the GTT cache. Nothing on other parts.
  // NoWake / Dead if the GT does not answer.
  [[nodiscard]] static MemStatus apply_gtt_workarounds(IntelMemUncore& uncore, bool uses_64k_pages, bool uses_2m_pages);

  // The enabled L3 banks (12.50 and later): XEHP_FUSE4 bits 6:4, or on Meteor Lake A steppings (Wa_14016747170) MTL_GT_ACTIVITY_FACTOR
  // bits 5:3. Unsupported before 12.50.
  [[nodiscard]] static MemStatus l3_bank_fuse(IntelMemUncore& uncore, bool a_stepping, uint32_t* banks);

  // Ironlake with VT-d: the GPU must be idle before pages are unmapped from the IOMMU.
  static bool idle_before_unmap(const IntelMemDevice& device);
  // Meteor Lake revision 0: stolen memory is not offered to user allocations.
  static bool stolen_for_user(const IntelMemDevice& device);
  // Read-only PPGTT mappings work on gen 8 to 10 only; GGTT read-only mappings never.
  static bool ppgtt_read_only(const IntelMemDevice& device);
  // Gen 9 blitter: user batches must go through the command parser.
  static bool parser_mandatory(const IntelMemDevice& device, EngineClass engine_class);
  // Sandy Bridge without full PPGTT: MI and PIPE_CONTROL writes of unprivileged batches go through the GGTT, so their relocation targets are
  // bound into the GGTT as well.
  static bool relocations_into_ggtt(const IntelMemDevice& device);
};

}  // namespace hardware::intel_mem
