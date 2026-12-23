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

// The two command lists of a Mali Utgard GP job (docs/Hardware/Arm/MaliUtgard.md 10.3 and 10.4): the vertex shader (VS) list and the polygon list
// builder (PLBU) list, both arrays of 64-bit commands (word 0, then word 1, little-endian), 8-byte aligned (9.5). Writers that emit exactly Mesa's
// per-job and per-draw sequences, decoders that name every command the document lists, and validators that check a list before the GP runs it.
//
//   CommandWriter vs(lists.view().first(4096));
//   if (write_vs_draw(vs, draw) != DrawResult::Written) ...                  // 10.3 per draw
//   CommandWriter plbu(lists.view().subview(4096, 4096));
//   write_plbu_job_head(plbu, geometry, set.pointer_array_va());             // 10.4 per job
//   if (write_plbu_draw(plbu, plbu_draw) == DrawResult::Written) ...          // per draw (Empty: the clipped scissor was empty, nothing written)
//   write_plbu_end(plbu);
//   if (!plbu.ok()) ...                                                       // the buffer was too small
//   PlbuReport report;  if (validate_plbu(plbu.written(), limits, &report) != ListError::None) ...
//
// Pure functions over caller-owned memory: callable from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_utgard {

struct Command {
  uint32_t w0 = 0, w1 = 0;
};
inline constexpr uint32_t kCommandBytes = 8;

// Appends commands to a byte buffer; a command that does not fit sets the sticky error (ok() false) and nothing past the buffer is touched.
class CommandWriter {
 public:
  explicit CommandWriter(ByteView out) : out_(out) {}
  void put(Command c) {
    out_.le32(c.w0);
    out_.le32(c.w1);
  }
  void put(uint32_t w0, uint32_t w1) { put(Command{w0, w1}); }
  bool ok() const { return out_.ok(); }
  uint64_t bytes() const { return out_.position(); }
  uint64_t space() const { return out_.space(); }
  ConstByteView written() const { return out_.written(); }

 private:
  ByteWriter out_;
};

// Reads the n-th command of a list; false past the end.
[[nodiscard]] bool command_at(ConstByteView list, uint64_t index, Command* out);

// Floats travel as IEEE-754 binary32 bit patterns: the AArch64 kernel has no floating-point registers (DriverArchitecture.md 8).
inline constexpr uint32_t kFloatZero = 0x00000000, kFloatOne = 0x3F800000;

// ------------------------------------------------------------------------------------------------------------------------------------------------
// VS command list (10.3)
// ------------------------------------------------------------------------------------------------------------------------------------------------
namespace vs {
inline constexpr uint32_t kSemaphoreW1 = 0x50000000;
inline constexpr uint32_t kSemaphoreBegin1W0 = 0x00028000, kSemaphoreBegin2W0 = 0x00000001;
inline constexpr uint32_t kSemaphoreEndIndexedW0 = 0x00018000, kSemaphoreEndW0 = 0;
inline constexpr uint32_t kUniformsW1 = 0x30000000, kShaderW1 = 0x40000000;
inline constexpr uint32_t kShaderInfoW1 = 0x10000040, kUnknown1W1 = 0x10000041, kVaryingAttributeCountW1 = 0x10000042;
inline constexpr uint32_t kUnknown1W0 = 0x00000003;
inline constexpr uint32_t kAttributesW1 = 0x20000000, kVaryingsW1 = 0x20000008;
inline constexpr uint32_t kUnknown2W1 = 0x60000000;
inline constexpr uint32_t kContinueTopByte = 0xF0;
}  // namespace vs

inline constexpr uint32_t kGpInstructionBytes = 16;     // 128-bit instructions (11.3)
inline constexpr uint32_t kMaxGpInstructions = 512;     // 11.3
inline constexpr uint32_t kMaxAttributes = 16;          // descriptor slots (10.3, Mali-200 common block; 11.1)
inline constexpr uint32_t kMaxVaryingDescriptors = 16;  // 13 varyings including gl_Position, plus gl_PointSize, fit (11.11)
inline constexpr uint32_t kMaxVsDrawVertices = 65535;   // per DRAW (10.3): larger draws are split by the caller
inline constexpr uint32_t kMaxUniformBytes = 0xFFF0;    // the size field is bits 27:12 (bytes), rounded to 16
inline constexpr uint32_t kMaxDrawsPerJob = 2500;       // Mesa's limit (11.11)

// One draw of the vertex shader (10.3). Addresses are GPU VAs.
struct VsDraw {
  uint32_t uniforms_va = 0, uniform_bytes = 0;   // the GP uniform buffer (11.2); bytes rounded up to 16 in the command; 0 bytes: none
  uint32_t shader_va = 0, instructions = 0;      // 1-512 instructions of 16 bytes
  uint32_t prefetch = 0;                         // the last instruction that loads an attribute, 0 if none (10.3)
  uint32_t attributes_va = 0, attributes = 0;    // 1-16 attribute descriptors (a shader without inputs gets one unused descriptor)
  uint32_t varyings_va = 0, varyings = 0;        // 1-16 varying descriptors, gl_Position and gl_PointSize counted
  uint32_t vertices = 0;                         // 1-65535: max_index - min_index + 1 for indexed draws
  bool indexed = false;
};

enum class DrawResult : uint8_t { Written, Empty, BadDraw, NoSpace };
const char* draw_result_name(DrawResult result);

// Mesa's sequence: [SEMAPHORE_BEGIN_1, SEMAPHORE_BEGIN_2 for non-indexed draws], UNIFORMS_ADDRESS, SHADER_ADDRESS, SHADER_INFO,
// VARYING_ATTRIBUTE_COUNT, UNKNOWN1, ATTRIBUTES_ADDRESS, VARYINGS_ADDRESS, DRAW, UNKNOWN2, SEMAPHORE_END. BadDraw (nothing written) for a field out of
// range or a misaligned address (16 bytes: shader, uniforms, descriptors, 9.5); NoSpace (nothing written) when the commands do not fit.
[[nodiscard]] DrawResult write_vs_draw(CommandWriter& out, const VsDraw& draw);
// The number of commands write_vs_draw emits.
inline constexpr uint32_t vs_draw_commands(bool indexed) { return indexed ? 10 : 12; }

enum class VsOp : uint8_t {
  Unknown,
  SemaphoreBegin1,
  SemaphoreBegin2,
  SemaphoreEnd,
  UniformsAddress,
  ShaderAddress,
  ShaderInfo,
  VaryingAttributeCount,
  Unknown1,
  AttributesAddress,
  VaryingsAddress,
  Draw,
  Unknown2,
  Continue,
};
const char* vs_op_name(VsOp op);

struct VsCommand {
  VsOp op = VsOp::Unknown;
  Command raw;
  uint32_t address = 0;   // the VA of the address commands, the target of Continue
  uint32_t size = 0;      // bytes (UniformsAddress, ShaderAddress)
  uint32_t count = 0;     // descriptors (Attributes/VaryingsAddress), vertices (Draw), instructions (ShaderInfo), attributes (VaryingAttributeCount)
  uint32_t count2 = 0;    // prefetch (ShaderInfo), varyings (VaryingAttributeCount)
  bool indexed = false;   // Draw, SemaphoreEnd
};
// Names the command; Unknown for a value the document does not list (including a known w1 with reserved w0 bits set).
VsCommand decode_vs(Command c);

// ------------------------------------------------------------------------------------------------------------------------------------------------
// PLBU command list (10.4)
// ------------------------------------------------------------------------------------------------------------------------------------------------
namespace plbu {
inline constexpr uint32_t kStateW1 = 0x10000100;   // | state register (0x00-0x0F)
inline constexpr uint32_t kIndexedDest = 0x00, kIndices = 0x01, kIndexedPointSize = 0x02, kTileHeapStart = 0x03, kTileHeapEnd = 0x04;
inline constexpr uint32_t kViewportBottom = 0x05, kViewportTop = 0x06, kViewportLeft = 0x07, kViewportRight = 0x08;
inline constexpr uint32_t kTiledDimensions = 0x09, kUnknown1 = 0x0A, kPrimitiveSetup = 0x0B, kBlockStep = 0x0C, kLowPrimSize = 0x0D;
inline constexpr uint32_t kDepthRangeNear = 0x0E, kDepthRangeFar = 0x0F;
inline constexpr uint32_t kBlockStrideW1 = 0x30000000;
inline constexpr uint32_t kArrayAddressW1 = 0x28000000;
inline constexpr uint32_t kSemaphoreW1 = 0x60000000, kSemaphoreBeginW0 = 0x00010002, kSemaphoreEndW0 = 0x00010001;
inline constexpr uint32_t kUnknown2W0 = 0x00000200;   // with w1 = kStateW1 | kPrimitiveSetup
inline constexpr uint32_t kRswVertexArrayW1 = 0x80000000;
inline constexpr uint32_t kScissorsW1 = 0x70000000;
inline constexpr uint32_t kStoreStateW1 = 0xA0000000;   // | state register (limadriver; decoders only)
inline constexpr uint32_t kFlushW1 = 0xD0000000;        // limadriver; decoders only
inline constexpr uint32_t kDrawElementsW1 = 0x00200000;
inline constexpr uint32_t kEndW1 = 0x50000000;
inline constexpr uint32_t kContinueNibble = 0xF;
inline constexpr uint32_t kPrimitiveSetupBase = 0x2200, kForcePrimitiveSize = 0x1000, kCullCw = 0x20000, kCullCcw = 0x40000;
}  // namespace plbu

// Primitive modes (10.4).
enum class PrimitiveMode : uint8_t {
  Points = 0,
  Lines = 1,
  LineLoop = 2,
  LineStrip = 3,
  Triangles = 4,
  TriangleStrip = 5,
  TriangleFan = 6,
  Rectangle = 0xF,   // Mesa's reload and clear draws: three corners of a screen-aligned rectangle (unnamed by any source, 19)
};
bool primitive_mode_valid(uint32_t mode);
inline bool is_line_mode(PrimitiveMode m) { return m == PrimitiveMode::Lines || m == PrimitiveMode::LineLoop || m == PrimitiveMode::LineStrip; }

inline constexpr uint32_t kMaxDrawCount = 0xFFFFFF;   // 24 bits split 8/16 across the words
inline constexpr uint32_t kMaxDrawFirst = 0xFFFFFF;

// The four sides in pixels, binary32 bit patterns.
struct Viewport {
  uint32_t left = kFloatZero, right = kFloatZero, bottom = kFloatZero, top = kFloatZero;
};
// The PLBU viewport from the viewport transform (10.4): left/right = translate_x -/+ |scale_x|, bottom/top = translate_y -/+ |scale_y|; for a line list
// whose width is not 1 every side widened by half the line width (Mesa). Every argument a binary32 bit pattern; computed in software float, rounded to
// nearest even as the CPU would.
Viewport plbu_viewport(uint32_t scale_x, uint32_t scale_y, uint32_t translate_x, uint32_t translate_y, PrimitiveMode mode, uint32_t line_width);

// A scissor rectangle in pixels, [minx, maxx) x [miny, maxy).
struct Scissor {
  uint32_t minx = 0, miny = 0, maxx = 0, maxy = 0;
  bool empty() const { return minx >= maxx || miny >= maxy; }
};
// Clipped to the viewport (rounded outwards to whole pixels; a NaN side clips nothing away on its side) and to the framebuffer, as Mesa does before it
// packs it (10.4).
Scissor clip_scissor(const Scissor& scissor, const Viewport& viewport, uint32_t fb_width, uint32_t fb_height);
// The SCISSORS command; the rectangle must be non-empty and inside 32768 x 16384 (the field widths).
[[nodiscard]] bool pack_scissor(const Scissor& s, Command* out);
Scissor unpack_scissor(Command c);

enum class CullFace : uint8_t { None, Front, Back, FrontAndBack };

// One draw of the PLBU (10.4). Addresses are GPU VAs.
struct PlbuDraw {
  PrimitiveMode mode = PrimitiveMode::Triangles;
  uint32_t first = 0;               // the first vertex (DRAW_ARRAYS), or min_index (DRAW_ELEMENTS)
  uint32_t count = 0;               // vertices or indices, 1 to 2^24 - 1
  bool indexed = false;
  uint32_t index_size = 0;          // indexed: 1, 2 or 4 bytes
  uint32_t indices_va = 0;          // indexed: the address of the index `start`
  uint32_t positions_va = 0;        // the transformed positions the VS wrote (16-byte aligned)
  uint32_t point_sizes_va = 0;      // indexed: the per-vertex point sizes, 0 for none
  uint32_t rsw_va = 0;              // the render state word (64-byte aligned)
  Viewport viewport;                // as from plbu_viewport()
  Scissor scissor;                  // already clipped (clip_scissor); empty: the draw is skipped
  uint32_t depth_near = kFloatZero, depth_far = kFloatOne;   // binary32 (0 and 1 without depth clipping)
  bool force_primitive_size = false;   // the size comes from LOW_PRIM_SIZE: points without gl_PointSize, every line mode
  uint32_t low_primitive_size = kFloatOne;   // binary32: point size or line width (with force_primitive_size)
  CullFace cull = CullFace::None;
  bool front_ccw = true;
};
// PRIMITIVE_SETUP w0 (10.4): 0x2200 | force | cull bits | index size << 9.
uint32_t primitive_setup_w0(const PlbuDraw& draw);

// 10.4 per job: UNKNOWN2, BLOCK_STEP, TILED_DIMENSIONS, BLOCK_STRIDE, ARRAY_ADDRESS. False (nothing written) for a pointer array that is not 64-byte
// aligned (GX525 erratum 475814) or a buffer that is too small.
[[nodiscard]] bool write_plbu_job_head(CommandWriter& out, const FrameGeometry& g, uint32_t pointer_array_va);
// 10.4 per draw, Mesa's sequence (see the document). Empty (nothing written) when the scissor is empty; BadDraw (nothing written) for an invalid mode,
// count, index size or a misaligned address; NoSpace (nothing written) when it does not fit.
[[nodiscard]] DrawResult write_plbu_draw(CommandWriter& out, const PlbuDraw& draw);
uint32_t plbu_draw_commands(const PlbuDraw& draw);
void write_plbu_end(CommandWriter& out);
// The heap range in the list (limadriver's TILE_HEAP_START/END; the device sets it through the GP registers instead, 10.2).
void write_plbu_heap(CommandWriter& out, uint32_t start, uint32_t end);

enum class PlbuOp : uint8_t {
  Unknown,
  State,          // a 0x100001xx state register write: `reg`, value in raw.w0 (Unknown2 is State with reg PrimitiveSetup and w0 0x200)
  BlockStride,
  ArrayAddress,
  SemaphoreBegin,
  SemaphoreEnd,
  RswVertexArray,
  Scissors,
  StoreState,
  Flush,
  DrawArrays,
  DrawElements,
  Continue,
  End,
};
const char* plbu_op_name(PlbuOp op);

struct PlbuCommand {
  PlbuOp op = PlbuOp::Unknown;
  Command raw;
  uint32_t reg = 0;        // State, StoreState
  uint32_t address = 0;    // ArrayAddress, RswVertexArray (the RSW), StoreState, Continue
  uint32_t address2 = 0;   // RswVertexArray: the positions
  uint32_t blocks = 0;     // ArrayAddress: (w1 bits 23:0) + 1
  uint32_t mode = 0, first = 0, count = 0;   // draws
  Scissor scissor;
};
PlbuCommand decode_plbu(Command c);

// ------------------------------------------------------------------------------------------------------------------------------------------------
// Validation: what the device checks before it runs a list it did not write.
// ------------------------------------------------------------------------------------------------------------------------------------------------
enum class ListError : uint8_t {
  None,
  Empty,               // no command
  Misaligned,          // the size is not a multiple of 8
  UnknownCommand,      // a value the document does not list
  BadField,            // a field out of range (counts, modes, scissor, a reserved bit)
  BadAlignment,        // an address the hardware needs aligned is not (9.5)
  StateMissing,        // a draw before the state it needs (PLBU: the job head, all four viewport sides (GX525 559615), the RSW and primitive setup;
                       //   VS: shader, info, counts, descriptors)
  Inconsistent,        // the job head disagrees with itself (block stride against tiles and shifts), or counts disagree between commands
  SemaphoreMismatch,   // an end without a begin, a begin inside a begin, or a begin open at the end
  NoEnd,               // PLBU: the list does not end with END (or a CONTINUE); something follows END
  TooManyDraws,        // more than limits.max_draws
};
const char* list_error_name(ListError error);

struct ListLimits {
  uint32_t max_blocks = 4096;            // the PLB pointer array's size
  uint32_t max_draws = kMaxDrawsPerJob;
};

struct ListReport {
  ListError error = ListError::None;
  uint64_t index = 0;          // the command the error is at
  uint32_t draws = 0;
  bool continues = false;      // the list ends in CONTINUE to `continue_va` (not followed: another buffer)
  uint32_t continue_va = 0;
  uint32_t legacy_commands = 0;   // PLBU store-state / flush / heap commands (limadriver's; valid, not emitted by this driver)
};

[[nodiscard]] ListError validate_vs(ConstByteView list, const ListLimits& limits, ListReport* report);
[[nodiscard]] ListError validate_plbu(ConstByteView list, const ListLimits& limits, ListReport* report);

}  // namespace hardware::mali_utgard
