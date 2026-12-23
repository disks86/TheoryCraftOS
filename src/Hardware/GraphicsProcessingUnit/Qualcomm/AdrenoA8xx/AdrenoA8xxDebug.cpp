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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {

using namespace reg::gpu;

void read_ib_pointers(AdrenoA8xxAperture::Scope& scope, Pipe pipe, IbPointers* out) {
  scope.select(pipe);
  scope.write(kCpSqeUcodeDbgAddrPipe, kUcodeDbgIbBase);
  uint32_t words[kUcodeDbgIbDwords];
  for (uint32_t& word : words) word = scope.read(kCpSqeUcodeDbgDataPipe);
  for (uint32_t ib = 0; ib < 3; ++ib) {
    const uint32_t* w = &words[ib * 4];
    out->base[ib] = (uint64_t{w[1]} << 32) | w[0];
    out->size[ib] = w[2];
    out->offset[ib] = w[3];
  }
  scope.clear();
}

uint32_t read_sqe_pc(AdrenoA8xxAperture::Scope& scope) {
  scope.write(kCpSqeStatAddrPipe, kSqeStatPc);
  return scope.read(kCpSqeStatDataPipe);
}

RingPointers read_ring_pointers(AdrenoA8xxAperture::Scope& scope) {
  scope.clear();
  RingPointers ring;
  ring.rptr = scope.read(kCpRbRptr);
  ring.wptr = scope.read(kCpRbWptr);
  ring.bv_rptr = scope.read(kCpRbRptrBv);
  return ring;
}

void read_hang_state(AdrenoA8xxAperture::Scope& scope, HangState* out) {
  out->ring = read_ring_pointers(scope);
  read_ib_pointers(scope, Pipe::Br, &out->br);
  read_ib_pointers(scope, Pipe::Bv, &out->bv);
}

}  // namespace hardware::adreno_a8xx
