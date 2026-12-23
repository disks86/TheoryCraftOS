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

// The shader compiler for the 64-bit instruction sets behind the common IShaderBackend interface (docs/Hardware/DriverArchitecture.md 4.4,
// docs/Hardware/Nvidia/ShaderIsa.md 6.2-6.4, 7, 11): SM 2.x and SM 3.0 (Fermi, Kepler A: NvIsaSm20Encoder.hpp), SM 3.2-3.7 (Kepler B:
// NvIsaSm32Encoder.hpp) and SM 5.x / 6.x (Maxwell, Pascal: NvIsaSm50Encoder.hpp). The three encoders take the same operation structures, so
// one legalisation and one emitter serve them; what differs per generation is chosen from the Generation:
//
//   - operand forms: source 0 always a register; source 1 a register, a constant-buffer word or an immediate that fits the 20-bit field (a
//     float with its low 12 bits zero, an integer that sign-extends from 20 bits); the 32-bit immediate forms only for FADD, FMUL, IADD, IMUL,
//     LOP and MOV and without the modifiers those forms lack (saturation); FFMA and IMAD take at most one non-register among sources 1 and 2,
//     never an immediate source 2; FMUL / FFMA carry no absolute value (it goes through an FADD); MUFU and the conversions read registers;
//   - MUFU.SIN / COS and EX2 after their range reduction (RRO.SINCOS, RRO.EX2: radians, as the IR gives them); MUFU.SQRT from SM 5.2,
//     before it RSQ then RCP; LOP3 tables as one or more two-source LOPs with inverted inputs; shift counts masked to 5 bits (the shifts clamp);
//   - perspective inputs as IPA with the multiply-by-w mode (Sm50IpaFreq::PassMulW), w the reciprocal of IPA.PASS a[0x7c] loaded once;
//   - IF / ELSE / ENDIF on the reconvergence stack: SSY merge; @!P BRA else; THEN; SYNC; else: ELSE; SYNC; merge (the SPH's CRS size from
//     the nesting depth, 9);
//   - textures: SM 5.x and 6.x through the bindless handle (source 0 the array layer as an integer then the coordinates, source 1 the handle
//     then the bias or level), SM 3.x through the handle as one stream (handle, layer, coordinates, level) split over two four-register
//     sources, SM 2.x by binding slot (the texture and sampler of SAMP[i] in slot i; layer, coordinates, level). The handle of SAMP[i] is the
//     word c[kTgsiTextureHandleBuffer][4 i], as on SM 7.0 and later;
//   - scheduling: SM 3.x scheduling words (with TEXDEPBAR from the scheduler), SM 5.x/6.x control words with every basic block starting a
//     bundle (6.4: padding NOPs with default fields, so a branch target is never a control word), nothing on SM 2.x (hardware interlocks);
//     branch offsets after layout, counting the scheduling words.
//
// ShaderBinary::code is the SPH (version 3, 0x50 bytes) followed by the framed instructions; place it with place_program (7): Fermi 0x40,
// Kepler to Pascal the first instruction 0x80-aligned. The metadata words are those of NvIsaSm70Backend.hpp (ShaderInfo 0-20, then target::
// kConstantBuffer ... kColorOutputMasks); kInstructions counts the instructions without the scheduling words, padding NOPs included.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Backend.hpp"

namespace hardware::nv_isa {

// The texture packings of the legalised IR (Tex.sub):
//   kPreVoltaTexMaxwell  source 0 = (layer as U32) + coordinates, source 1 = handle + bias / level (the SM 7.0 packing, kSm70TexPacked);
//   kPreVoltaTexKepler   one stream (handle, layer as U32, coordinates, bias / level): its first four registers in source 0, the rest in
//                        source 1 (none: kIrNoValue in src[1]);
//   kPreVoltaTexFermi    the same stream without the handle; the texture is the binding slot `sampler`.
// tex_lod bit 7 (kSm70TexLodZero): an implicit-lod lookup of a vertex program reads level 0. A move with sub kSm70MovTextureHandle loads
// the handle (a plain constant-buffer MOV before SM 7.3).
inline constexpr uint8_t kPreVoltaTexMaxwell = kSm70TexPacked;
inline constexpr uint8_t kPreVoltaTexKepler = 2;
inline constexpr uint8_t kPreVoltaTexFermi = 3;

// The IR as the 64-bit encodings take it (the first pass of compile, exposed for tests). Besides the texture packing above:
//   - every operation has the operand forms listed at the top of the file; immediates carry no modifiers;
//   - Lop3 tables do not depend on source 2 (it is RZ); the emitter turns each into one LOP with inverted inputs;
//   - IAdd has two sources and at most one negated; Shl / Shr counts are below 32;
//   - MuFu.Sqrt only from SM 5.2; Sin, Cos and Ex2 stay in radians / plain (the emitter adds the RRO);
//   - a perspective Interp has the value holding w as source 0 (the emitter's IPA multiply-by-w operand).
// False only when memory runs out.
[[nodiscard]] bool legalize_pre_volta(const Generation& generation, bool vertex, const IrProgram& in, IrProgram& out);

// The two-source LOP that computes the source-2-independent LOP3 table `lut` (s0 = 0xf0, s1 = 0xcc) of sources a and b: the operation, which
// operands go to LOP's sources 0 and 1 (0 = a, 1 = b, 2 = RZ) and which are inverted. Every one of the 16 two-input functions has one; false
// for a table that depends on source 2.
struct PreVoltaLop {
  uint8_t op = 0;              // Sm50LogicOp
  uint8_t src0 = 0, src1 = 1;  // 0 a, 1 b, 2 RZ (src0 is never b, which may be an immediate)
  bool invert0 = false, invert1 = false;
};
[[nodiscard]] bool pre_volta_lop(uint8_t lut, PreVoltaLop* out);

class NvIsaPreVoltaBackend final : public gpu::IShaderBackend {
 public:
  // `generation` must use the SM 2.x, SM 3.2 or SM 5.x encoder (compile answers BadArgument otherwise).
  NvIsaPreVoltaBackend(allocators::IAllocator& allocator, const Generation& generation) : allocator_(allocator), generation_(generation) {}

  // "NVIDIA SM 2.x (Fermi)" ... "NVIDIA SM 6.x (Pascal)".
  const char* name() const override;
  // Vertex and fragment programs (the parsed TGSI has no other stages).
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  Generation generation_;
};

}  // namespace hardware::nv_isa
