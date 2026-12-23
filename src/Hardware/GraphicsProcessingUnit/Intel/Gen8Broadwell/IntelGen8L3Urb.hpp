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

// The L3 partition and the URB allocation of docs/Hardware/Intel/Gen8Broadwell.md 11.3: the eight validated L3 configurations, the
// L3CNTLREG value of each, the way and URB sizes they give, the idle-and-flush sequence that changes L3CNTLREG, and the URB split between
// VS, HS, DS and GS with the 3DSTATE_URB_xS dword it yields. 11.2's push-constant split (3DSTATE_PUSH_CONSTANT_ALLOC_xS) is here too.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

struct Gen8L3Config {
  uint32_t slm, urb, all, dc, ro;   // ways
};

inline constexpr uint32_t kL3ConfigCount = 8;
inline constexpr uint32_t kDefault3dL3Config = 1;      // row 1
inline constexpr uint32_t kDefaultComputeL3Config = 6; // row 6 (SLM)

class IntelGen8L3Urb {
 public:
  // Row 1 to 8 of the 11.3 table (SLM 24 ways on Broadwell, 32 on Cherryview). False for another row.
  [[nodiscard]] static bool config(uint32_t row, Gen8Platform platform, Gen8L3Config* out);
  // L3CNTLREG: bit 0 SLM enable (the SLM size has no field), 7:1 URB, 17:11 RO, 24:18 DC, 31:25 ALL. False if a field does not fit or
  // both ALL and DC/RO are used (the "all clients" pool replaces them).
  [[nodiscard]] static bool cntlreg(const Gen8L3Config& config, uint32_t* value);
  // One way: 2 KiB per L3 bank.
  static uint32_t way_bytes(const Gen8DeviceInfo& device);
  // The URB size to plan with, per slice: URB ways x way size.
  static uint32_t urb_bytes(const Gen8DeviceInfo& device, const Gen8L3Config& config);
  // The change sequence: DC flush + CS stall; texture, constant, instruction, state invalidate (+ CS stall, scoreboard stall); DC flush
  // + CS stall; MI_LOAD_REGISTER_IMM L3CNTLREG.
  [[nodiscard]] static MemStatus emit_change(IntelMemCommandWriter& w, uint32_t cntlreg_value);
};

// ---------------------------------------------------------------------------------------------- URB
inline constexpr uint32_t kUrbChunkBytes = 8u << 10;
inline constexpr uint32_t kPushConstantChunks = 4;   // 32 KiB
inline constexpr uint32_t kUrbVsMinWithTessellation = 192;

struct Gen8UrbStageRequest {
  bool enabled = false;
  uint32_t entry_size = 0;   // 64-byte units, 1 to 512 for an enabled stage
};

struct Gen8UrbStage {
  uint32_t start = 0;     // 8 KiB chunks
  uint32_t entries = 0;
  uint32_t entry_size = 1;   // 64-byte units
};

struct Gen8UrbAllocation {
  Gen8UrbStage stage[4];   // VS, HS, DS, GS
  // 3DSTATE_URB_xS DW1: start << 25 | (size - 1) << 16 | entries.
  uint32_t dw1(Gen8Stage s) const;
};

// Splits `urb_bytes` (per slice, see IntelGen8L3Urb::urb_bytes) between the stages (11.3 rules 1 to 5). The VS must be enabled.
// `tessellation`: the HS and DS are enabled (VS then needs 192 entries). BadArgument for a bad request, NoSpace if the minimums do not fit.
[[nodiscard]] MemStatus allocate_urb(const Gen8Limits& limits, uint32_t urb_bytes, const Gen8UrbStageRequest (&stages)[4], Gen8UrbAllocation* out);

// 11.2 step 8: push-constant space split (KiB): VS, HS, DS, GS 6 each, PS the remaining 8. Offsets and sizes are multiples of 2 KiB.
struct Gen8PushConstantSplit {
  uint32_t offset_kib[5];   // VS, HS, DS, GS, PS
  uint32_t size_kib[5];
};
Gen8PushConstantSplit push_constant_split();
// 3DSTATE_PUSH_CONSTANT_ALLOC_xS DW1: offset (KiB) in bits 20:16, size (KiB) in bits 5:0.
constexpr uint32_t push_constant_alloc_dw1(uint32_t offset_kib, uint32_t size_kib) { return (offset_kib << 16) | size_kib; }

}  // namespace hardware::intel_gen8
