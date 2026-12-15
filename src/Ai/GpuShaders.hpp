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


// The compute shaders inference runs on a GPU (GpuTensorDevice.hpp), as TGSI text - the language every graphics device of the kernel with compute shaders takes
// (IGraphicsDevice.hpp). The text is written from a shorter one, in which registers have names and constants stand where they are used (ShaderText).
//
// A shader finds its arguments in CONST[0 ..], 32-bit numbers the device fills in for every dispatch; places in buffers are byte offsets in them. The weights
// are read as they are in the model file, block by block, whatever their quantization.
#pragma once
#include <stdint.h>
#include "Ai/ITensorDevice.hpp"
#include "Utility/String.hpp"

namespace ai {

enum class GpuShader : uint8_t { Multiply, Normalize, NormalizePlain, Center, Add, AddToEach, GateSilu, GateGelu, GateExactGelu, Rotate, RotateNeighbours, StoreKeys, Scores, Softmax, Collect, Gather, ScatterAdd, kCount };

struct GpuShaderInfo {
  uint32_t group = 64;            // threads in a group (along x)
  uint32_t buffers = 0;           // storage buffers it names
  uint32_t constant_rows = 1;     // rows of four 32-bit constants
  uint32_t shared_bytes = 0;      // group-shared memory
};

constexpr uint32_t kTokensTogether = 4;      // the inputs the wide form of Multiply takes at once: the weights are taken apart once for all of them

// Multiply by weights of an IQ1, IQ2 or IQ3 type looks their patterns up in a fourth buffer, which holds iq_steps() (IqBlocks.hpp).

// The text of a shader. `type` and `tokens` (1 or kTokensTogether) are Multiply's. False: no memory.
[[nodiscard]] bool write_gpu_shader(GpuShader shader, TensorType type, uint32_t tokens, String* text, GpuShaderInfo* info);

}  // namespace ai
