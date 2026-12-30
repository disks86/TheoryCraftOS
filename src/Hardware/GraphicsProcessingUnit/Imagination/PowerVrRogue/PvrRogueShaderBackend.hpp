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

// The USC shader compiler of a PowerVR Rogue core (contract docs/Hardware/DriverArchitecture.md 4.4): TGSI vertex and fragment programs
// translated into USC instruction groups (PowerVrRogue.md section 11 "USC instruction groups", PowerVrRogue.UscSemantics.md for what the
// instructions compute, PowerVrRogue.UscIsa.md and PvrRogueUsc for the encoding).
//
// Code generation: every TGSI instruction becomes scalar operations, one instruction group each, of the shapes Mesa's compiler uses for
// the same operation (the group compositions are recorded in the status file):
//   fadd / fmul / fmad / mbyp / rcp / rsq / log / exp / unpck / madd32   one phase-0 instruction, W0 from FT0 through IS4 (the complex
//                                                                         operations write W0 themselves)
//   min / max                                                             p0 and p1 bypass both operands, a test (less / greater), a
//                                                                         conditional move of FT0 (test true) or IS4 = FT1
//   select (CMP, UCMP)                                                    p0 / p1 bypass the two values, the test reads the condition
//                                                                         through IS0 = S1, the move picks FT0 or FT1
//   set on comparison (SLT, FSEQ, ...)                                     p0 / p1 bypass, the test, PCK zero into FT2, the move picks
//                                                                         FTE (IS0 = S1 = the true value) or FT2
//   ceil                                                                  floor + 1 and floor + -0 in p0 / p1, a test for x == floor(x)
//   pack (F2I, F2U)                                                       a phase-2 PCK of IS3 = FTE = IS0 = S2
//   vertex output                                                         a backend UVSW of W0 = IS4 = FTE = S0, the last one with
//                                                                         EMIT and ENDTASK
//   varyings                                                              backend FITR / FITRP from coefficient registers, then WDF
// Operations with no instruction of their own are built from these: SUB, DIV (rcp, mul), LRP, DP2/3/4, XPD, POW (log, mul, exp),
// SQRT (rcp of rsq), FRC and FLR (the floor source modifier), TRUNC, ROUND (to nearest even), SSG, SIN / COS (range reduction to one
// turn with floor, then an odd polynomial of degree 15 in fmad).
//
// Registers. Temporaries: TGSI TEMP[i].c at R(4i + c), then the staged outputs, the iterated fragment inputs, and a scratch pool per
// TGSI instruction. Vertex inputs: IN[i].c at VI(4i + c), loaded by the vertex PDS program. Constants: the shared registers, in the
// order of ShaderBinary::uniforms (CONST rows first, then IMM rows, then the literals the expansions need). Special constants used:
// SC0 = 0, SC1 = 1, SC64 = 1.0f, SC141 = -0.0f, SC143 = 0xFFFFFFFF.
//
// Layout the device programs around the code (ShaderMetadata::target, indices below):
//   vertex   the UVS holds the position at dwords 0..3, varying slot j at 4 + 4j, the point size (when written) after the last slot;
//            ShaderLink::location of an output is its varying slot (kNoLocation for the position and the point size). The slots are the
//            outputs in declaration order, except that those compile_vertex() is told are read flat come after all the others (kFlatSlots)
//   fragment coefficient set k is CF(4k .. 4k + 3); set 0 is W (for FITRP), varying slot j component c is set 1 + 4j + c;
//            ShaderLink::location of an input is its varying slot. Colour target t is written as four F32 values to pixel output
//            registers 4t .. 4t + 3 (compile(); compile_for_targets() packs U8888 targets into one register each, the targets taking the
//            registers in order: kPixelOutputBases). The depth output (OUT[POSITION].z, F32) goes back to the ISP through DEPTHF before the colours.
//
// Bitwise operations run in bitwise groups: phase 0 passes S2 to FT2, phase 1 gives FT4 = FT2 op S3 (AND, OR, XOR; NOT is XOR with
// SC143), and for SHL / USHR / ISHR phase 1 is FT2 OR SC0 and phase 2 gives FT5 = FT4 LSL / SHR / ASR_TWB S4, the count first masked
// to its low five bits by an AND group (S4 cannot read the shared bank). W0 takes FT5 when phase 2 is present, else FT4. UMUL_HI is
// UMADD64 with a zero addend (S2 and IS0 = S2 read SC0); the high word leaves through FTE (IS4 = FTE).
//
// Conditional execution (UscSemantics section 9) is predicated, without branches: a program with IF / UIF keeps the instance's mask count
// in one more temporary after the scratch pool, set to 0 first. IF / UIF is a main group whose phase-2 test writes P0 = (x == 0) (F32 for
// IF, U32 for UIF), then a CNDST control group on !P0; ELSE is CNDEF (condition always), ENDIF CNDEND, all with adjust 1, S0 = W0 = the
// mask count and cc ignorepe so that instances outside the block keep counting. Every other group runs only where Pe is set (cc e1_zx).
// Blocks nest up to 64 deep; ELSE / ENDIF without IF, a second ELSE and a block left open are parse errors.
//
// Texture sampling (TEX, TXB, TXL; UscSemantics section 10, the SMP backend instruction of UscIsa's dma bit set): the coordinates are
// copied into consecutive temporaries (S1), the texture's image state and sampler state are four shared registers each (S0, S2), the LOD
// (TXB's bias, TXL's level, 0 for TEX in a vertex program, which has no derivatives) is S3 with PPLOD, and the four channels come back to
// consecutive temporaries named by S4 on data-return counter 0, waited for by WDF before they are moved to the destination. SMP1D for 1D
// targets, SMP2D for 2D, SMP3D for 3D and cube maps; array targets add the layer as the coordinate after the others with .ARRAY (smp_extabc).
// Fixed-point texel data is returned as float (.FCNORM); results are F32. Each sampled SAMP[i] has a block of eight shared registers after
// the IMM rows (in SAMP order), which the device fills from ShaderUniform::Kind::Target entries (usc_uniform below).
//
// The fragment position input (IN[POSITION], at most one): x and y are moved from the special registers x_p / y_p in the prologue; z and w,
// when a source swizzle names them, are FITR'd (1D, without perspective) from the coefficient set kCoefficientZ (after the varyings') and
// from the W set 0. The input has no varying slot (its ShaderLink location is kNoLocation).
//
// Not translated (ShaderError::Unsupported with a message naming the opcode): KILL / KILL_IF, the face input (FACE: face_orient's value is
// not in the document), TXB / TXL on a cube-map array (the dialect puts both the LOD and the layer in .w).
//
// Locking: none; compile() keeps no state between calls (reentrant) and allocates from the allocator given at construction.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::pvr_rogue {

// ShaderMetadata::target words of this backend.
namespace usc_target {
inline constexpr uint32_t kTemporaries = 0;         // temporary registers per instance (R0 .. R(n-1))
inline constexpr uint32_t kSharedRegisters = 1;     // shared registers the program reads (= uniform_count)
inline constexpr uint32_t kVertexInputs = 2;        // vertex: VI registers (4 per IN register declared)
inline constexpr uint32_t kVertexOutputs = 3;       // vertex: UVS dwords written
inline constexpr uint32_t kPointSizeOffset = 4;     // vertex: UVS dword of the point size, or 0xFFFFFFFF
inline constexpr uint32_t kVaryingSlots = 5;        // vertex outputs / fragment inputs that are varyings
inline constexpr uint32_t kCoefficients = 6;        // fragment: coefficient registers read (4 per set, W set included)
inline constexpr uint32_t kCoefficientW = 7;        // fragment: the coefficient set of W (0), or 0xFFFFFFFF when no input is perspective
inline constexpr uint32_t kPixelOutputs = 8;        // fragment: pixel output registers written
inline constexpr uint32_t kPixelOutputFormat = 9;   // fragment: bit t set: colour target t is one U8888 register (else four F32 registers)
inline constexpr uint32_t kGroups = 10;             // instruction groups in the code
inline constexpr uint32_t kDepthFeedback = 11;      // fragment: 1 when the program feeds its depth back (DEPTHF): the device draws it with
                                                    // ISPA PASSTYPE DEPTH_FEEDBACK; 0 otherwise
inline constexpr uint32_t kTextureStateBase = 12;   // shared register of the first sampled texture's state block, or 0xFFFFFFFF
inline constexpr uint32_t kTextureCount = 13;       // state blocks (one per sampled SAMP, in SAMP order, kTextureStateWords apart)
inline constexpr uint32_t kPixelOutputBases = 14;   // fragment: bits 4t + 3 .. 4t: the first pixel output register of colour target t
inline constexpr uint32_t kFlatSlots = 15;          // vertex: the last kFlatSlots of the kVaryingSlots slots are the flat outputs (compile_vertex)
inline constexpr uint32_t kTextureTargets2D = 16;   // bit i: SAMP[i] is sampled and declared 2D (not an array): what a 2D image (TEXTYPE 2D or
                                                    // STRIDE) bound to it answers with SMP2D
// Fragment: the coefficient set the program iterates the window depth from (POSITION.z read: the device iterates the TSP vertex's
// unclamped z, OUTPUT_SEL tsp_unclamped_z_pres, into it), or 0xFFFFFFFF. It lies after the varyings' sets (1 + 4 * kVaryingSlots).
// POSITION.x / .y come from the special registers x_p / y_p (the pixel's centre in window coordinates, Mesa's reading: status file),
// POSITION.w is the iterated 1 / w of set 0 (kCoefficientW is then 0 even when no varying is perspective-correct).
inline constexpr uint32_t kCoefficientZ = 17;
}  // namespace usc_target

// How a colour target's value leaves the program in the pixel output registers (compile_for_targets): F32x4 as four F32 registers (the PBE
// reads them with SOURCE_FORMAT F16_PER_CHANNEL's 32-bit registers), U8888 as one word of four unsigned normalised bytes, red in bits 7:0,
// green 15:8, blue 23:16, alpha 31:24 (the PBE reads it with SOURCE_FORMAT 8_PER_CHANNEL). The targets take the registers in order.
enum class UscColourFormat : uint8_t { F32x4 = 0, U8888 = 1 };

// The format of a vertex input in memory (compile_vertex), numbered as graphics::VertexFormat (Graphics3D/IGraphicsDevice.hpp; the graphics header
// cannot be included here, it has float members the AArch64 kernel does not compile): values 0..47 are type * 4 + components - 1 with the types
// Float, Unorm8, Snorm8, Uint8, Sint8, Unorm16, Snorm16, Uint16, Sint16, Half, Uint32, Sint32; then the packed Bgra8Unorm (48), Rgb10A2Unorm (49),
// Rgb10A2Uint (50), Rg11B10Float (51), Bgrx8Unorm (52). The vertex PDS program fetches usc_vertex_format_dwords() whole dwords of the attribute
// into VI(4i) .. VI(4i + n - 1) as they are in memory; the program converts them:
//   Float, Uint32, Sint32   read where they are; nothing to convert.
//   Unorm / Snorm           the field (shifted out and masked, or sign-extended by a left and an arithmetic right shift), converted to float
//                           (UNPCK U32 / S32) and divided by 2^n - 1 (2^(n-1) - 1) with one correction step, q = x r, q + (x - q d) r, which
//                           gives the correctly rounded quotient for every value of 8, 10, 16 and 2 bits; Snorm then clamped to -1.
//   Uint / Sint             the field zero- or sign-extended (an integer input).
//   Half, Rg11B10Float      a normal value rebiased in the integer unit ((field << (23 - m)) + (112 << 23)), a denormal one converted as
//                           field * 2^(-14 - m), infinity and NaN as (field << (23 - m)) | 0x7F800000, chosen by two selects; the half's sign
//                           ORed in. No floating-point denormal is ever an operand (a core that flushes them still gets the exact value).
// Components the format does not have read 0, the fourth 1 (the integer 1 for an integer format), as literals of the program.
enum class UscVertexFormat : uint8_t {
  Float1 = 0, Float2, Float3, Float4,
  Unorm8x1 = 4, Unorm8x2, Unorm8x3, Unorm8x4, Snorm8x1 = 8, Snorm8x2, Snorm8x3, Snorm8x4, Uint8x1 = 12, Uint8x2, Uint8x3, Uint8x4,
  Sint8x1 = 16, Sint8x2, Sint8x3, Sint8x4, Unorm16x1 = 20, Unorm16x2, Unorm16x3, Unorm16x4, Snorm16x1 = 24, Snorm16x2, Snorm16x3, Snorm16x4,
  Uint16x1 = 28, Uint16x2, Uint16x3, Uint16x4, Sint16x1 = 32, Sint16x2, Sint16x3, Sint16x4, Half1 = 36, Half2, Half3, Half4,
  Uint32x1 = 40, Uint32x2, Uint32x3, Uint32x4, Sint32x1 = 44, Sint32x2, Sint32x3, Sint32x4,
  Bgra8Unorm = 48, Rgb10A2Unorm = 49, Rgb10A2Uint = 50, Rg11B10Float = 51, Bgrx8Unorm = 52,
};
inline constexpr uint32_t kUscVertexFormats = 53;
// The bytes of one attribute in memory and the dwords the vertex PDS program fetches for it (the bytes rounded up to dwords); 0 for a value
// that is not a format.
uint32_t usc_vertex_format_bytes(UscVertexFormat format);
inline uint32_t usc_vertex_format_dwords(UscVertexFormat format) { return (usc_vertex_format_bytes(format) + 3) / 4; }

// The shared registers of one sampled texture: ShaderUniform entries of Kind::Target whose `bits` say which word of which SAMP goes there
// (PowerVrRogue.ControlStream.md, rogue/texstate.xml). Words 0..3: IMAGE_WORD0 bits 31:0 and 63:32, then IMAGE_WORD1 (or STRIDE_IMAGE_WORD1)
// bits 31:0 and 63:32, of the image view bound to SAMP[i]; words 4..7: SAMPLER_WORD0 and SAMPLER_WORD1 in the same order. The image's
// TEXTYPE must match the declared target (1D, 2D or STRIDE, 3D, CUBE; arrays with their layer count in the depth field).
namespace usc_uniform {
inline constexpr uint32_t kTextureStateWords = 8;
inline constexpr uint32_t kImageStateWord = 0, kSamplerStateWord = 4;
inline constexpr uint32_t texture_word(uint32_t sampler, uint32_t word) { return sampler << 3 | (word & 7u); }
inline constexpr uint32_t texture_word_sampler(uint32_t bits) { return bits >> 3; }
inline constexpr uint32_t texture_word_index(uint32_t bits) { return bits & 7u; }
}  // namespace usc_uniform

inline constexpr uint32_t kUscTemporaryRegisters = 248;   // UscSemantics section 2
inline constexpr uint32_t kUscSharedRegisters = 4096;
inline constexpr uint32_t kUscVertexOutputs = 256;
inline constexpr uint32_t kUscScratchRegisters = 24;      // per TGSI instruction

// The end-of-tile USC program the pixel-event PDS program starts (section 11 "Model"): one EMITPIX per colour target (1..8), reading target t's two
// PBE state words from shared registers first_shared + 2t (S0) and first_shared + 2t + 1 (S2), where the pixel_event PDS program wrote them; the last
// EMITPIX frees the partition (FREEP) and ends the program. EMITPIX's operands are not described by the document (status file, open gaps: taken from
// Mesa's group map, consulted). The code (a multiple of 8 bytes) replaces `code`'s contents; false when an argument is out of range or memory ran out.
[[nodiscard]] bool usc_build_end_of_tile(uint32_t targets, uint32_t first_shared, ByteBuffer& code);

class PvrRogueShaderBackend final : public gpu::IShaderBackend {
 public:
  explicit PvrRogueShaderBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  const char* name() const override { return "PowerVR Rogue USC"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
  }
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;
  // The same with the format of each colour target (`formats` has at least options.color_targets entries for a fragment program; compile()
  // passes F32x4 for every target). The unit's own entry point: gpu::ShaderOptions has no target formats (integration request in the status
  // file). A U8888 target's channels are clamped to [0, 1] (NaN to 0), scaled by 255 and rounded half up (x * 255 + 0.5 truncated), then
  // shifted into place and ORed: arithmetic the document defines, in place of PCK U8888 .SCALE, whose rounding and repeat-count source order
  // it does not give.
  [[nodiscard]] gpu::ShaderError compile_for_targets(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                                     ArrayView<const UscColourFormat> formats, gpu::ShaderBinary& out) const;
  // A vertex program whose input IN[i] has the memory format inputs[i] (inputs past the array: Float4); the conversions above. BadArgument for a
  // value that is not a format or a stage other than Vertex. compile() is this with Float4 everywhere (the code is the same as before).
  // With `point_size` the UVS has a point size (kPointSizeOffset), the float of bits `point_size_bits` (a constant), in place of the program's PSIZE
  // if it writes one: what a device whose points are one pixel names in OUTPUT_SEL psprite_size_pres.
  // The outputs whose semantic and index match an entry of `flat_outputs` (the fragment program's flat inputs) take the last varying slots,
  // in declaration order, after the interpolated ones (target word kFlatSlots); entries no output matches are ignored.
  [[nodiscard]] gpu::ShaderError compile_vertex(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, ArrayView<const UscVertexFormat> inputs,
                                                gpu::ShaderBinary& out, bool point_size = false, uint32_t point_size_bits = 0,
                                                ArrayView<const gpu::ShaderLink> flat_outputs = ArrayView<const gpu::ShaderLink>()) const;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::pvr_rogue
