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

// The GFX12 3D state of docs/Hardware/AMD/Navi4x.md section 11, as register lists and packets that the kernel's graphics device puts
// into its indirect buffers (status item H7c):
//
//   - RegList: register writes collected in order and emitted as SET_SH_REG / SET_CONTEXT_REG / SET_UCONFIG_REG packets, one packet
//     per run of consecutive registers of one space;
//   - the 11.2 preamble (graphics state table, then the PIXEL_PIPE_STAT_CONTROL event);
//   - the geometry rings of 11.2 (attribute, position and primitive ring per shader engine: sizes, layout in one buffer, registers);
//   - a linear colour target and a 64KB_2D depth target (11.3, 11.5, 11.6);
//   - the viewport, scissors and guard band of a draw;
//   - the buffer, image and sampler descriptors of 11.4 and the attribute-ring descriptor the NGG vertex shader stores through;
//   - the draw packets (Navi4x.Commands.md: INDEX_TYPE through SET_UCONFIG_REG_INDEX, INDEX_BASE, INDEX_BUFFER_SIZE, NUM_INSTANCES,
//     DRAW_INDEX_AUTO, DRAW_INDEX_2) and EVENT_WRITE.
//
// Values the document does not give, and where they came from, are listed in docs/Hardware/Status/AMD/Navi4x.md (H7c gaps).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfxRegisters.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi4x::gd {

struct RegWrite {
  uint32_t offset = 0;   // byte offset
  gfx::Space space = gfx::Space::kContext;
  uint32_t value = 0;
};

// Register writes in the order they were made. A failed allocation marks the list failed (ok() false); emitting a failed list fails
// the writer, so a half-built state never reaches the GPU.
class RegList {
 public:
  explicit RegList(allocators::IAllocator& allocator) : writes_(allocator) {}
  void set(const gfx::GfxReg& reg, uint32_t value);
  // Registers reg, reg + 4, ... with `values`.
  void set_run(const gfx::GfxReg& first, ArrayView<const uint32_t> values);
  void append(const RegList& other);
  bool ok() const { return ok_; }
  ArrayView<const RegWrite> writes() const { return writes_.view(); }
  // The last value written to `reg`, absent when it was not written.
  [[nodiscard]] Optional<uint32_t> find(const gfx::GfxReg& reg) const;
  // The words emit() takes.
  uint32_t emit_words() const;
  void emit(amd_core::AmdCorePm4Writer& writer) const;
  void clear() {
    writes_.clear();
    ok_ = true;
  }

 private:
  List<RegWrite> writes_;
  bool ok_ = true;
};

// ---------------------------------------------------------------- 11.2 preamble

// Default 11.2 hint values: "near non-temporal, far regular" for colour and depth, regular when the buffers are kept in GL2.
inline constexpr uint32_t kHintRegular = 0, kHintNearNonTemporalFarRegular = 4, kHintHighTemporalStayDirty = 3, kHintLastUseDiscard = 3;
inline constexpr uint32_t kSpecReadForceOn = 1;

struct PreambleInputs {
  uint64_t shader_window = 0;          // any address in the 4 GiB window that holds shader code (va32_hi = bits 63:32)
  uint64_t border_color_address = 0;   // 256-byte aligned table of 4096 border colours of 4 floats
  uint64_t rb_mask = 0;                // one bit per render backend that exists (non-zero)
  uint32_t cu_mask = 0xFFFF;           // enabled compute units per shader array (masks the RSRC3 CU_EN fields)
  bool color_in_gl2 = false, depth_in_gl2 = false;
};
[[nodiscard]] bool preamble_registers(const PreambleInputs& in, RegList& out);
// The PIXEL_PIPE_STAT_CONTROL event of 11.2: 4 words.
inline constexpr uint32_t kPixelPipeStatWords = 4;
void pixel_pipe_stat_control(amd_core::AmdCorePm4Writer& w, uint64_t rb_mask);

// ---------------------------------------------------------------- 11.2 geometry rings

inline constexpr uint64_t kRing64K = 64ull << 10;
inline constexpr uint64_t kAttributeRingPerSe = 1408ull << 10;   // 1400 KiB rounded up to 64 KiB
inline constexpr uint64_t kAttributeRingTotalLimit = 16ull << 20;
inline constexpr uint32_t kPositionRingEntries = 8192, kPrimitiveRingEntries = 2046, kRingEntryBytes = 32;

struct GeometryRingLayout {
  uint32_t shader_engines = 0;
  uint64_t attribute_offset = 0, attribute_bytes = 0, attribute_per_se = 0;
  uint64_t position_offset = 0, position_bytes = 0;
  uint64_t primitive_offset = 0, primitive_bytes = 0;
  uint64_t total_bytes = 0;   // one buffer, 64 KiB aligned
};
// The layout for `shader_engines` (1 to 8 on GFX12) SEs: attribute ring, then position ring, then primitive ring, each at a 64 KiB
// boundary. Absent for a count of 0 or one past the attribute-ring limit.
[[nodiscard]] Optional<GeometryRingLayout> geometry_ring_layout(uint32_t shader_engines);
// The two uconfig sequences of 11.2 for a buffer at `base` (64 KiB aligned). False for a misaligned base or bad layout.
[[nodiscard]] bool geometry_ring_registers(const GeometryRingLayout& layout, uint64_t base, RegList& out);

// ---------------------------------------------------------------- targets

enum class ColorFormat : uint8_t { kB8G8R8A8Unorm, kR8G8B8A8Unorm };
inline constexpr uint32_t kLinearPitchAlignBytes = 128;   // 11.3: LINEAR pitch alignment
inline constexpr uint32_t kMaxSurfaceDimension = 16384;

struct ColorTarget {
  uint64_t address = 0;   // 256-byte aligned
  uint32_t width = 0, height = 0;
  uint32_t pitch_texels = 0;   // a multiple of 32 texels (128 bytes), at least width
  ColorFormat format = ColorFormat::kB8G8R8A8Unorm;
  bool color_in_gl2 = false;
};
// The pitch (in texels) a linear 32-bit target of `width` texels uses.
constexpr uint32_t linear_pitch_texels(uint32_t width) { return (width + 31u) & ~31u; }
[[nodiscard]] bool color_target_registers(const ColorTarget& t, RegList& out);
// No colour target bound (CB_COLOR0_INFO format invalid, nothing written).
void no_color_target(RegList& out);

struct DepthTarget {
  uint64_t address = 0;   // 64 KiB aligned (64KB_2D)
  uint32_t width = 0, height = 0;
};
inline constexpr uint32_t kDepthBlockTexels = 128;   // 64KB_2D block of 4-byte elements: 128 x 128
inline constexpr uint32_t kSwMode64K2D = 3;
// Bytes of a D32Float 64KB_2D surface: whole 128x128 blocks.
constexpr uint64_t depth_surface_bytes(uint32_t width, uint32_t height) {
  return uint64_t{(width + kDepthBlockTexels - 1) / kDepthBlockTexels} * ((height + kDepthBlockTexels - 1) / kDepthBlockTexels) * 65536u;
}
[[nodiscard]] bool depth_target_registers(const DepthTarget& t, RegList& out);
void no_depth_target(RegList& out);

// ---------------------------------------------------------------- viewport

// IEEE single bit pattern of n / 2 for |n| < 2^24 (exact); absent beyond.
[[nodiscard]] Optional<uint32_t> half_integer_bits(int64_t twice_value);
// Viewport x, y, width, height (pixels) with depth range [0, 1]; scissor (x, y, width, height) inside the target. False for an empty
// or out-of-range rectangle.
struct Rect {
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;
};
[[nodiscard]] bool viewport_registers(const Rect& viewport, const Rect& scissor, RegList& out);

// ---------------------------------------------------------------- fixed-function state

enum class Cull : uint8_t { kNone, kFront, kBack };
enum class CompareFunc : uint8_t { kNever, kLess, kEqual, kLessEqual, kGreater, kNotEqual, kGreaterEqual, kAlways };   // ZFUNC values
struct RasterState {
  Cull cull = Cull::kNone;
  bool front_clockwise = false;
  bool depth_test = false, depth_write = false;
  CompareFunc depth_func = CompareFunc::kLessEqual;
  bool alpha_blend = false;   // src alpha, one minus src alpha (colour and alpha)
  bool color_write = true;
};
[[nodiscard]] bool raster_registers(const RasterState& s, RegList& out);

// ---------------------------------------------------------------- 11.4 descriptors

inline constexpr uint32_t kSelX = 4, kSelY = 5, kSelZ = 6, kSelW = 7, kSel0 = 0, kSel1 = 1;
enum class BufferFormat : uint8_t { k32Float, k32_32Float, k32_32_32Float, k32_32_32_32Float };
struct BufferDescriptor {
  uint64_t address = 0;
  uint32_t stride = 0;        // bytes, < 16384
  uint32_t num_records = 0;   // with a stride: records; else bytes
  BufferFormat format = BufferFormat::k32_32_32_32Float;
  uint8_t components = 4;     // 1..4: X, XY, XYZ, XYZW (missing ones read 0, W reads 1)
};
[[nodiscard]] bool buffer_descriptor(const BufferDescriptor& d, ArrayView<uint32_t> out4);
// The attribute-ring descriptor the NGG vertex shader stores its parameters through (11.2 ring, `params` exported vectors).
[[nodiscard]] bool attribute_ring_descriptor(uint64_t ring_address, uint32_t params, ArrayView<uint32_t> out4);

struct ImageDescriptor {
  uint64_t address = 0;   // 256-byte aligned
  uint32_t width = 0, height = 0;
  uint32_t pitch_texels = 0;   // the linear row pitch in texels (a multiple of 32, at least width), stored as 11.4 dword 4 pitch - 1
  ColorFormat format = ColorFormat::kR8G8B8A8Unorm;
};
[[nodiscard]] bool image_descriptor(const ImageDescriptor& d, ArrayView<uint32_t> out8);
struct SamplerDescriptor {
  bool linear = false;
  bool clamp = false;   // clamp to edge; else repeat
};
[[nodiscard]] bool sampler_descriptor(const SamplerDescriptor& d, ArrayView<uint32_t> out4);

// ---------------------------------------------------------------- packets

enum class Topology : uint8_t { kPointList, kLineList, kTriangleList };
enum class IndexType : uint8_t { k16, k32 };
inline constexpr uint8_t kOpIndexBase = 0x26, kOpIndexBufferSize = 0x13, kOpNumInstances = 0x2F, kOpDrawIndexAuto = 0x2D,
                         kOpDrawIndex2 = 0x27, kOpSetUconfigRegIndex = 0x7A, kOpEventWrite = 0x46;
inline constexpr uint32_t kUconfigIndexPrimType = 1, kUconfigIndexIndexType = 2;
inline constexpr uint32_t kDrawSourceDma = 0, kDrawSourceAutoIndex = 2;
uint32_t prim_type(Topology t);
// VGT_PRIMITIVE_TYPE through SET_UCONFIG_REG_INDEX (index 1): 3 words.
void primitive_type(amd_core::AmdCorePm4Writer& w, Topology t);
// NUM_INSTANCES: 2 words.
void num_instances(amd_core::AmdCorePm4Writer& w, uint32_t count);
// DRAW_INDEX_AUTO of `count` vertices: 3 words.
void draw_auto(amd_core::AmdCorePm4Writer& w, uint32_t count);
// VGT_INDEX_TYPE (3 words), INDEX_BASE (3), INDEX_BUFFER_SIZE (2) and DRAW_INDEX_2 (6): 14 words. `buffer` is the index buffer
// address (2-byte aligned), `max_indices` the indices it holds, `first` and `count` the draw's range inside it.
inline constexpr uint32_t kDrawIndexedWords = 14;
void draw_indexed(amd_core::AmdCorePm4Writer& w, IndexType type, uint64_t buffer, uint32_t max_indices, uint32_t first, uint32_t count);
// EVENT_WRITE of a plain event (2 words).
void event_write(amd_core::AmdCorePm4Writer& w, uint32_t event_type, uint32_t event_index);

}  // namespace hardware::amd_navi4x::gd
