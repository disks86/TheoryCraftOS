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

// The indirect CP debug registers the kernel reads on a hang or a fault (docs/Hardware/Qualcomm/AdrenoA8xx.md section 6, "Indirect CP debug
// registers"): the IB pointers of a pipe through CP_SQE_UCODE_DBG_ADDR_PIPE / _DATA_PIPE (peripheral addresses 0x7005 to 0x7010, the index advancing
// on every data read), the SQE program counter through CP_SQE_STAT_ADDR_PIPE / _DATA_PIPE, and the ring pointers.
//
// Every read goes through an open aperture scope; the functions select the pipe themselves (unsliced, SLICEID 0: KGSL's row for the IB pointers)
// and leave the scope on the global view. GX must be on (the caller holds the OOB GPU vote or is in the hang path with the keep-alive set).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"

namespace hardware::adreno_a8xx {

inline constexpr uint32_t kUcodeDbgIbBase = 0x7005;   // IB1 base low; 12 dwords: IB1, IB2, IB3 (base low, base high, size, offset each)
inline constexpr uint32_t kUcodeDbgIbDwords = 12;
inline constexpr uint32_t kSqeStatPc = 1;             // CP_SQE_STAT_ADDR_PIPE index of the SQE program counter

struct IbPointers {
  uint64_t base[3] = {};     // IB1, IB2, IB3
  uint32_t size[3] = {};
  uint32_t offset[3] = {};
};
// Section 6: write 0x7005 to CP_SQE_UCODE_DBG_ADDR_PIPE through `pipe`, read the data register twelve times.
void read_ib_pointers(AdrenoA8xxAperture::Scope& scope, Pipe pipe, IbPointers* out);

// The SQE program counter of the pipe the scope has selected (section 14 step 4: at an opcode error): write 1 to CP_SQE_STAT_ADDR_PIPE, read
// CP_SQE_STAT_DATA_PIPE. The selection is left as it is.
uint32_t read_sqe_pc(AdrenoA8xxAperture::Scope& scope);

struct RingPointers {
  uint32_t rptr = 0, wptr = 0, bv_rptr = 0;
};
// CP_RB_RPTR, CP_RB_WPTR and CP_RB_RPTR_BV with the global view (the hang report of section 14 step 2).
RingPointers read_ring_pointers(AdrenoA8xxAperture::Scope& scope);

// What section 14 step 2 collects for a hang: the ring pointers and the BR and BV IB pointers.
struct HangState {
  RingPointers ring;
  IbPointers br, bv;
};
void read_hang_state(AdrenoA8xxAperture::Scope& scope, HangState* out);

}  // namespace hardware::adreno_a8xx
