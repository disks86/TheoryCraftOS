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

// The video status registers (docs/Hardware/Intel/Gen8Broadwell.md 13.5), read with MI_STORE_REGISTER_MEM at the end of a picture.
//
// The registers have the same offsets within VCS0 (0x12000) and VCS1 (0x1c000). A status set is the list a picture of one kind
// needs: decode (error flags, CRC, macroblocks done), AVC encode (the MFC counts and the image status), VP8 encode (the VP8 counts
// and rate-control registers). emit_video_status() stores the set's registers to consecutive dwords at `address`, in the order of
// the table; Gen8VideoStatusBlock reads them back by name. The field layouts inside the registers are PRM Volume 8's (the document
// does not carry them), so the values are given raw.
//
// cs_gpr() gives the command-streamer general-purpose registers of the video engines and VECS (13.5: 0x12600 + 8n, VECS 0x1a600)
// for MI_MATH on the results.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// Offsets within a video engine (VCS0 base 0x12000, VCS1 base 0x1c000).
enum class Gen8VideoStatusRegister : uint8_t {
  MfdErrorStatus,         // 0x800
  MfxFrameCrc,            // 0x850
  MfxMbCount,             // 0x868
  MfcBitstreamBytecountFrame,   // 0x8a0
  MfcBitstreamSeBitcountFrame,  // 0x8a4
  MfcImageStatusMask,     // 0x8b4
  MfcImageStatusControl,  // 0x8b8
  MfcQpStatusCount,       // 0x8bc
  MfcBitstreamBytecountSlice,   // 0x8d0
  Vp8BitstreamCount0,     // 0x900
  Vp8BitstreamCount1,     // 0x904
  Vp8BitstreamStatus,     // 0x908
  Vp8RateControl0,        // 0x910 .. 0x928, seven registers
  Vp8RateControl1,
  Vp8RateControl2,
  Vp8RateControl3,
  Vp8RateControl4,
  Vp8RateControl5,
  Vp8RateControl6,
  Count,
};
inline constexpr uint32_t kGen8VideoStatusRegisterCount = static_cast<uint32_t>(Gen8VideoStatusRegister::Count);

// The register's offset from the engine base.
uint32_t gen8_video_status_offset(Gen8VideoStatusRegister reg);

enum class Gen8VideoStatusSet : uint8_t { Decode, AvcEncode, Vp8Encode };
// The registers of a set, in the order they are stored.
ArrayView<const Gen8VideoStatusRegister> gen8_video_status_set(Gen8VideoStatusSet set);

// MI_STORE_REGISTER_MEM (4 dwords each) for every register of the set, register i to `address + 4 i`. `ggtt`: the address is a
// GGTT address (privileged batches and rings) rather than a PPGTT one. BadArgument for an engine that is not a video engine, an
// address that is not dword aligned or that would pass 2^48; NoSpace if the writer runs out (the writer is then failed).
[[nodiscard]] MemStatus emit_video_status(intel_mem::IntelMemCommandWriter& w, Gen8Engine engine, Gen8VideoStatusSet set,
                                          uint64_t address, bool ggtt);

// The stored block read back. `stored` is the memory written by emit_video_status() for `set`.
class Gen8VideoStatusBlock {
 public:
  // False when `stored` is shorter than the set needs.
  [[nodiscard]] bool parse(Gen8VideoStatusSet set, ArrayView<const uint32_t> stored);
  // The register's value, or false when the set does not hold it.
  [[nodiscard]] bool value(Gen8VideoStatusRegister reg, uint32_t* out) const;

 private:
  uint32_t values_[kGen8VideoStatusRegisterCount] = {};
  uint32_t present_ = 0;   // bit r: values_[r] holds register r
};
static_assert(kGen8VideoStatusRegisterCount <= 32, "present_ is a 32-bit set");

// CS_GPR n (n < 16) of a video engine or VECS: base + 0x600 + 8n. Low dword; the high dword is at +4. 0 for another engine or n.
uint32_t gen8_cs_gpr(Gen8Engine engine, uint32_t n);

}  // namespace hardware::intel_gen8
