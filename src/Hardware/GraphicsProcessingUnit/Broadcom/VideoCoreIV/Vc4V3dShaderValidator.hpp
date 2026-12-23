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

// Shader validation (docs/Hardware/Broadcom/VideoCoreIV.md section 11.9): the check a QPU program from an untrusted client passes once, when its
// shader buffer is created, so that it can reach no memory but what the job validator relocates for it at submit time. The GPU has no MMU; the only
// ways a shader reaches memory are texture requests (whose configuration words come from the uniform stream and are relocated at submit), direct
// TMU reads (an address the shader computes, allowed only as uniform_base + clamp(x, 0, uniform_limit)) and the uniform stream itself (whose
// address may only be reset to a point inside the validated stream).
//
// What validate_shader() records is what the job validator needs later (section 10.6): the number of uniform bytes the program reads (and the extra
// slot appended for a loop), every texture sample with the stream offsets of its configuration words, the stream offsets where the stream's own
// address must be written (uniform-stream resets), and whether the program is threaded.
//
// Decisions of the unit where 11.9 leaves a point open (listed under Open gaps in the status file):
//  - an instruction that reads the uniform address on both the A and the B port reads one uniform;
//  - a texture request still open at a basic-block boundary or at the end of the program is rejected (its configuration words could not be
//    relocated consistently);
//  - the loop slot is appended when a backward branch is not followed, anywhere later in the program, by a valid uniform-stream reset;
//  - only branch targets ("a basic block entered by a branch") need the uniform-stream reset; the block after a branch's delay slots only
//    restarts the clamp and immediate tracking;
//  - LAST_THREAD_SWITCH counts as a thread switch (for "threaded" and for the spacing rules).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_v3d {

struct Vc4V3dTextureSample {
  bool direct = false;          // a direct (general memory) read: P0 is the base offset, P1 the clamp limit
  uint8_t tmu = 0;              // 0 or 1
  uint8_t params = 0;           // configuration uniforms the request took (2..4; 2 for a direct access)
  uint32_t p_offset[4] = {};    // byte offsets in the uniform stream of P0..P3
};

enum class ShaderError : uint8_t {
  None,
  BadSize,                // empty or not a multiple of 8 bytes
  NoProgramEnd,           // no PROG_END
  Truncated,              // PROG_END's two delay slots are not inside the buffer
  BadSignal,              // SW_BREAKPOINT, COVERAGE_LOAD, COLOR_LOAD_END, ALPHA_MASK_LOAD
  BadWriteAddress,        // HOST_INT, TMU_NOSWAP, TLB_ALPHA_MASK, MUTEX_RELEASE, VPM_ADDR
  BadBranch,              // register-based, absolute, misaligned target, target or fall-through outside, writes a register
  BranchInDelaySlot,      // within another branch's three delay slots
  BranchAfterThreadSwitch,
  ThreadSwitchTooClose,   // less than three instructions after the previous one
  ThreadedHighRegister,   // a threaded program touches registers 16..31
  TextureBothUnits,       // ADD and MUL both write a TMU
  TooManyTextureWrites,   // more than four writes in one request
  TextureUniformConflict, // a non-direct TMU write in an instruction that also reads a uniform
  BadDirectAccess,        // a direct TMU read not formed as ADD(clamp(x, 0, uniform), uniform)
  UnfinishedTexture,      // a request still open at a block boundary or at the end
  BadUniformReset,        // a write of uniforms_addr not of the required form
  UniformBeforeReset,     // a block entered by a branch reads a uniform or sets up a texture before resetting the stream
  OutOfMemory,
};
const char* shader_error_name(ShaderError error);

class Vc4V3dValidatedShader {
 public:
  explicit Vc4V3dValidatedShader(allocators::IAllocator& allocator) : allocator(allocator), samples(allocator), uniform_resets(allocator) {}

  allocators::IAllocator& allocator;

  uint32_t instructions = 0;        // through PROG_END's last delay slot
  uint32_t uniforms_size = 0;       // bytes of uniforms the program reads, with the loop slot if one was appended
  uint32_t uniforms_src_size = 0;   // bytes the client supplies (uniforms_size without the appended slot)
  bool threaded = false;
  List<Vc4V3dTextureSample> samples;
  List<uint32_t> uniform_resets;    // stream offsets that receive the stream's base address
  uint32_t error_ip = 0;            // the instruction a rejection was found at
};

// Validates `code` (the client's bytes) into `out` (which is cleared first). On failure `out->error_ip` names the instruction.
[[nodiscard]] ShaderError validate_shader(ConstByteView code, Vc4V3dValidatedShader* out);

// Placement (11.9, GFXH-16): the code goes to one of four 256-byte offsets of its buffer, the n-th validated shader at (n % 4) * 256, so that
// different shaders do not all start on the same instruction-cache lines.
inline constexpr uint32_t kShaderPlacementStep = 256;
inline constexpr uint32_t kShaderPlacementSlack = 3 * kShaderPlacementStep;
constexpr uint32_t shader_placement_offset(uint32_t counter) { return (counter % 4) * kShaderPlacementStep; }
// Zeroes `buffer` and copies the first `instructions` instructions of `code` to `offset`. False (buffer untouched) when it does not fit.
[[nodiscard]] bool place_shader(ConstByteView code, uint32_t instructions, uint32_t offset, ByteView buffer);

}  // namespace hardware::vc4_v3d
