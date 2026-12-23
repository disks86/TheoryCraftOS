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

// The TGSI compiler of the GC cores (hardware::gpu::IShaderBackend, contract section 4.4), over the instruction encoder VivGcIsa
// (GCSeries.md section 11 "Shader instruction set", GCSeries.Isa.md). One backend per core: it is built from the core's VivGc3dCaps,
// because what it may emit depends on the identity (HALTI level, immediates from HALTI2, integer instructions from HALTI2, SIGN/FLOOR/
// CEIL, SQRT/SIN/COS and the fast transcendentals, the one-uniform-per-instruction limit, register_max, the instruction and uniform
// limits, the sampler numbering).
//
// The pipeline of one compile:
//   1. Selection: every TGSI instruction becomes one or more machine instructions on virtual registers (TEMP, IN and OUT each have one,
//      lowering sequences take fresh scratch registers). Constants that a lowering needs, and IMM operands, become 20-bit immediates where
//      the core has them and the value fits (f20 for float operations, u20/s20 for integer ones), else literal rows of the uniform file
//      after the program's CONST rows. An instruction that would read two different uniform rows gets the extra ones copied into scratch
//      registers first (unless the core has SH_NO_ONECONST_LIMIT).
//   2. Register allocation: live intervals over the straight-line program (TGSI here has IF/ELSE but no loops, so an interval from the
//      first to the last appearance is exact enough), inputs fixed where the hardware delivers them (fragment: the position in t0, varying
//      n in t(n + 1); vertex: attributes in t0.., the vertex/instance id after them), outputs live to the end; linear scan to the lowest
//      free temporary. More than register_max temporaries is ShaderError::TooLarge.
//   3. Encoding: VivGcIsa's encoder, branch targets resolved to absolute instruction indices, a NOP added when the program is empty or a
//      branch targets its end.
//
// Facts the document leaves open and that are taken from the open driver's use of the instructions (listed in the status file's Open
// gaps): SELECT.cond gives src1 when (src0 cond src1) holds, else src2, and CMP.cond gives src2 when it holds, else 0; SET gives 1.0 or
// 0.0; the scalar instructions (RCP, RSQ, EXP, LOG, SQRT, SIN, COS, IMULLO0, IMULHI0) are given a broadcast swizzle so that it does not
// matter which component they read; EXP and LOG are base 2; SIN/COS take the angle in units of pi/2 (SQRT_TRIG cores) or, with the fast
// transcendentals, in units of pi with RMODE 1 and a result split over .x and .y that is multiplied; LOG with the fast transcendentals is
// split the same way; TEXLDB/TEXLDL take the bias or LOD in the coordinate's .w; the front-facing flag is internal register i0, non-zero for a
// front face (turned into TGSI's +1 / -1 at every use); a BRANCH
// on .NOT with type u32 is taken when the value is zero; TEXKILL.LZ kills when its source is below zero; F2I truncates. Cores without
// SQRT_TRIG get SIN/COS from a polynomial on FRC/MAD/MUL (no hardware fact needed), cores without SIGN_FLOOR_CEIL get FLOOR/CEIL/SIGN from
// FRC and SELECT. On the cores that need it (vs_needs_z_div) the vertex shader ends with z = (z + w) / 2, the GL depth range mapped
// onto the core's [0, w] (the document says the shader does the depth fix-up there; the exact form is the open driver's). The texture
// target declared with SVIEW does not change the instruction: the sampler state gives the dimensionality (section 11 "Textures").
//
// Unsupported (ShaderError::Unsupported with a message): integer instructions before HALTI2 (no integer ALU), a fragment shader writing
// depth (no source gives the state that takes the shader's depth), the vertex or instance id before HALTI5, compute and the other stages
// (no general dispatch: status file K13). Reentrant: compile keeps all its state on the stack and in the caller's allocator.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShader.hpp"

namespace hardware::viv_gc {

// The words of gpu::ShaderMetadata::target this backend fills. Registers are temporaries (t<n>); kNoTargetRegister when absent.
namespace shader_target {
inline constexpr uint32_t kInstructions = 0;        // 128-bit instructions in ShaderBinary::code
inline constexpr uint32_t kTemps = 1;               // temporaries used (the highest + 1), what NUM_TEMPS / the linker take
inline constexpr uint32_t kUniformRows = 2;         // vec4 rows of the uniform file: the CONST block, then the literal rows
inline constexpr uint32_t kPositionRegister = 3;    // vertex: the temporary holding the position output
inline constexpr uint32_t kPointSizeRegister = 4;   // vertex: the point-size output (its .x)
inline constexpr uint32_t kIdRegister = 5;          // vertex (HALTI5): the vertex id arrives in .x, the instance id in .y
inline constexpr uint32_t kSamplerBase = 6;         // what was added to a SAMP index to give TEX_ID
inline constexpr uint32_t kFlags = 7;               // kFlag* below
inline constexpr uint32_t kVaryings = 8;            // fragment: varyings read (inputs other than the position and the face)
inline constexpr uint32_t kColorRegisters0 = 9;     // fragment: colour output temporaries of render targets 0-3, 8 bits each
inline constexpr uint32_t kColorRegisters1 = 10;    // ... and 4-7
inline constexpr uint32_t kAttributes = 11;         // vertex: attribute inputs (IN registers other than the vertex/instance id)

inline constexpr uint32_t kFlagPositionInput = 1u << 0;   // fragment: reads the fragment position (t0)
inline constexpr uint32_t kFlagFaceInput = 1u << 1;       // fragment: reads the front-facing flag (i0)
inline constexpr uint32_t kFlagZFix = 1u << 2;            // vertex: z was turned into (z + w) / 2 (vs_needs_z_div cores)
inline constexpr uint32_t kFlagColor0AllTargets = 1u << 3;   // fragment: COLOR[0] goes to every render target
inline constexpr uint32_t kFlagVertexId = 1u << 4;        // vertex: reads the vertex id
inline constexpr uint32_t kFlagInstanceId = 1u << 5;      // vertex: reads the instance id
}  // namespace shader_target
inline constexpr uint32_t kNoTargetRegister = 0xFF;

class VivGcShaderBackend final : public gpu::IShaderBackend {
 public:
  VivGcShaderBackend(allocators::IAllocator& allocator, const VivGc3dCaps& caps);

  const char* name() const override { return "Vivante GC shader ISA"; }
  // Vertex and fragment. Compute needs the general dispatch (status file K13); the other stages do not exist on these cores.
  bool supports(gpu::ShaderBackendStage stage) const override;
  // ShaderOptions: color_targets (COLOR[0] with FS_COLOR0_WRITES_ALL_CBUFS goes to that many targets), max_code_bytes. write_depth is
  // refused (Unsupported); standalone has no effect (the program ends at PS_END_PC / VS_END_PC, there is no end sequence);
  // target_revision is ignored (the backend is built for one core).
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

  const VivGc3dCaps& caps() const { return caps_; }
  // False when the ISA tables lack a form the backend needs (then every compile is refused with BadArgument).
  bool ready() const { return ready_; }

 private:
  allocators::IAllocator& allocator_;
  VivGc3dCaps caps_;
  bool ready_ = false;
};

// --- Linking two compiled programs into the descriptions VivGcShader's emit_shader_link takes (section 11 "Shaders: linking").
// Varyings follow the fragment shader's inputs in order; each takes the vertex output of the same semantic and index (a COLOR, GENERIC
// or FOG), a fragment input no vertex output provides reads the position register (its value is undefined in GL too).
enum class ShaderLinkStatus : uint8_t {
  Ok,
  BadStage,        // not a vertex and a fragment program of this backend
  TooManyVaryings,
  TooManyTargets,  // more render targets than 8
};
const char* shader_link_status_name(ShaderLinkStatus status);

struct VivGcShaderLink {
  VivGcVsInterface vs;
  VivGcVarying varyings[kMaxVaryings];
  uint32_t varying_count = 0;
  VivGcPsInterface ps;
};
// `render_targets`: colour targets bound (0..8). Saturation and output modes are the pipeline's (left 0 here).
[[nodiscard]] ShaderLinkStatus link_shader_interfaces(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& ps, uint32_t render_targets,
                                                      VivGcShaderLink* out);

}  // namespace hardware::viv_gc
