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

// Shaders through the MaliIsa unit's Bifrost back end (docs/Hardware/DriverArchitecture.md 4.4; docs/Hardware/Arm/MaliBifrost.md section 11: shaders
// are Bifrost machine code the Renderer State points at). The family unit never encodes instructions: it compiles TGSI with
// mali_isa::MaliIsaBifrostBackend for the GPU_ID it runs, puts the code into executable GPU memory, and reads what the descriptors need from the
// metadata (ShaderProgram, MaliBifrostRendererState.hpp).
//
//   ShaderCodeHeap heap;   if (!heap.reset(code_buffer->view(), code_buffer->gpu_va)) ...   (an executable buffer: MaliBifrostVm without kNoExec)
//   gpu::ShaderBinary binary(allocator);
//   if (compile_program(backend, ProgramStage::Fragment, tgsi, targets, binary) != gpu::ShaderError::None) -> binary.message
//   ShaderProgram program;  if (heap.place(binary, gpu_id, &program) != ProgramError::None) ...
//   ... heap.release(program.code_va) once nothing runs it ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRendererState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_bifrost {

// Compiles a TGSI vertex or fragment program for the back end's GPU. `color_targets`: the render targets of the pipeline (a fragment program's COLOR[0]
// reaches all of them only when compiled for them); 1 to 8. BadArgument for another count or a stage the back end refuses.
[[nodiscard]] gpu::ShaderError compile_program(const mali_isa::MaliIsaBifrostBackend& backend, ProgramStage stage, StringView tgsi, uint32_t color_targets,
                                               gpu::ShaderBinary& out);

// Programs in one executable buffer (at most 16 MiB, placed by the 16 MiB / 4 GiB rule, so every program in it keeps that rule), 128-byte aligned.
class ShaderCodeHeap {
 public:
  static constexpr uint32_t kPrefetchPadding = 128;   // what the hardware may read past the last clause (the back end lays it out already)
  // `memory`: the buffer's CPU view; `va` its GPU address. False for an empty, misaligned or too large buffer.
  [[nodiscard]] bool reset(ByteView memory, uint64_t va);
  // Copies the code, cleans it out of the CPU caches, and fills in the program. On failure nothing stays allocated.
  [[nodiscard]] ProgramError place(const gpu::ShaderBinary& binary, uint32_t gpu_id, ShaderProgram* out);
  // Gives the code at `code_va` back (no program of it may run any more). False for an address that was not handed out.
  [[nodiscard]] bool release(uint64_t code_va);
  uint32_t programs() const { return programs_; }
  bool ready() const { return !memory_.empty(); }

 private:
  ByteView memory_;
  uint64_t va_ = 0;
  RangeAllocator<256> ranges_;
  uint32_t programs_ = 0;
};

}  // namespace hardware::mali_bifrost
