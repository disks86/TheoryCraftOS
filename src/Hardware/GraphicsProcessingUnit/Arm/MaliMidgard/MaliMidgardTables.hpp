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

// The shapes of the tables generate_registers.py writes into MaliMidgardTables.cpp from the hardware document (MaliMidgard.md 1.1) and its
// Errata and Registers companions. The counts below are checked by the generator against the document; MaliMidgardIdentity.hpp reads them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIssues.hpp"

namespace hardware::mali_midgard::tables {

// One row of MaliMidgard.md 1.1.
struct ProductInfo {
  uint16_t product;            // the product id as the driver uses it (0x0600 for the T600's 0x6956)
  uint16_t reported;           // what GPU_ID[31:16] reads
  const char* marketing;       // "Mali-T622, T624, T628"
  const char* model;           // "T620": the model name of the errata tables
  uint8_t architecture;        // 4 or 5
  uint16_t tile_buffer_colour_bytes, tile_buffer_depth_bytes;
  bool hierarchical_tiling;
  uint8_t max_msaa;            // the most samples per pixel the product accepts (the T760 before r1p0 takes 8: MaliMidgardIdentity)
  uint32_t features;           // bit n = Feature n (MaliMidgardIssues.hpp)
  const char* compatible[2];   // devicetree compatibles of this product
  uint8_t compatible_count;
};
inline constexpr uint32_t kProductCount = 8;
extern const ProductInfo kProducts[kProductCount];

// One revision of Arm's kbase table (MaliMidgard.Errata.md): the whole GPU_ID and its issue set.
struct RevisionInfo {
  uint32_t gpu_id;
  const char* label;     // "T760 r0p1 status 9"
  const char* set_name;  // kbase's name of the issue set
  IssueSet issues;
};
inline constexpr uint32_t kRevisionCount = 34;
extern const RevisionInfo kRevisions[kRevisionCount];

// One entry of the mainline revision list of a model (MaliMidgard.Registers.md "Errata sets per model and revision"), in the list's order.
struct MainlineRevision {
  uint16_t product;
  uint16_t stored;       // GPU_ID[15:0] as stored
  bool exact_only;       // stored with a status nibble: only an exact match selects it
  IssueSet issues;       // the full set of that revision (base set included)
};
inline constexpr uint32_t kMainlineRevisionCount = 8;
extern const MainlineRevision kMainlineRevisions[kMainlineRevisionCount];

// The mainline set of a model when no revision entry matches ("others" / "all").
struct MainlineBase {
  uint16_t product;
  IssueSet issues;
};
inline constexpr uint32_t kMainlineBaseCount = 8;
extern const MainlineBase kMainlineBases[kMainlineBaseCount];

enum class ExceptionClass : uint8_t { kStatus, kJobFault, kShaderFault, kTiler, kOther, kGpuFault, kMmu };
struct ExceptionInfo {
  uint8_t code;
  const char* name;
  ExceptionClass klass;
};
inline constexpr uint32_t kExceptionCount = 45;
extern const ExceptionInfo kExceptions[kExceptionCount];

extern const char* const kIssueNames[kIssueCount];

}  // namespace hardware::mali_midgard::tables
