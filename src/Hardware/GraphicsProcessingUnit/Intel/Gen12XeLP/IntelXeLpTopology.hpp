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

// Fuse decoding of docs/Hardware/Intel/Gen12XeLP.md section 7.2: which slices, dual-subslices (DSS), EUs, L3 banks, video boxes and SFC
// links a part has after fusing, and the per-pixel-pipe DSS counts that section 11.3 hashes by. The raw registers are read once through the
// GT's uncore (forcewake taken as the register needs); decoding is a pure function so that every fusing can be tested.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

// The five fuse registers of 7.2 as read.
struct XeLpFuseRegisters {
  uint32_t mirror_fuse3 = 0;      // 0x9118: bits 3:0 L3 bank-pair disable
  uint32_t eu_disable = 0;        // 0x9134: bits 7:0, one bit per EU pair, 1 = disabled
  uint32_t slice_enable = 0;      // 0x9138: bits 7:0
  uint32_t dss_enable = 0;        // 0x913c: one bit per DSS, 1 = present
  uint32_t vebox_vdbox = 0;       // 0x9140: bits 7:0 video decode disable, bits 19:16 video enhancement disable
};

struct XeLpTopology {
  uint8_t slice_mask = 0;
  uint8_t dss_mask = 0;            // bit n: DSS n present (at most 6 on these parts)
  uint16_t eu_mask = 0;            // bit k: EU k of every present DSS enabled
  uint8_t eus_per_dss = 0;
  uint8_t l3_bank_pairs = 0;       // bit n: bank pair n present (~MIRROR_FUSE3 & 0xf); steering only (7.2)
  uint32_t mirror_fuse3 = 0;       // as read, for the steering of 6.3 step 2
  uint8_t video = 0;               // bit n: video decode box n present (fuses and the platform's possible boxes)
  uint8_t video_enhance = 0;       // bit n: video enhancement box n present
  uint8_t video_sfc = 0;           // bit n: video decode box n has SFC access
  uint8_t video_enhance_sfc = 0;   // bit n: video enhancement box n has SFC access

  uint32_t dss_count() const { return static_cast<uint32_t>(__builtin_popcount(dss_mask)); }
  uint32_t eu_count() const { return dss_count() * eus_per_dss; }
  // The lowest present DSS (6.3 step 1). Valid only when dss_mask is not 0 (decode refuses that).
  uint32_t first_dss() const { return static_cast<uint32_t>(__builtin_ctz(dss_mask)); }
  // The DSS count of pixel pipe p (11.3): set bits among DSS bits 2p and 2p + 1.
  uint32_t pipe_dss(uint32_t pipe) const { return pipe < 3 ? static_cast<uint32_t>(__builtin_popcount((dss_mask >> (2 * pipe)) & 3u)) : 0; }
  // The SFC instance a box uses (7.2): decode box i uses i / 2, enhancement box j uses j.
  static constexpr uint32_t sfc_of_video(uint32_t box) { return box / 2; }
  static constexpr uint32_t sfc_of_video_enhance(uint32_t box) { return box; }
  // The wave 1 steering inputs (6.3).
  intel_mem::SteerTopology steering() const;
};

// Decodes the raw fuse values (7.2). Dead when a register read all-ones; Invalid when the values cannot describe a part of this platform:
// a slice mask other than 1, no DSS, more DSS than the GT has, no EU, or a DSS bit above the six the hardware has.
[[nodiscard]] intel_mem::MemStatus decode_topology(const XeLpIdentity& identity, const XeLpFuseRegisters& raw, XeLpTopology* out);
// Reads the five registers (in register order) and decodes them. NoWake if the GT well could not be woken.
[[nodiscard]] intel_mem::MemStatus read_fuses(intel_mem::IntelMemUncore& uncore, XeLpFuseRegisters* out);
[[nodiscard]] intel_mem::MemStatus read_topology(intel_mem::IntelMemUncore& uncore, const XeLpIdentity& identity, XeLpTopology* out);

}  // namespace hardware::intel_xelp
