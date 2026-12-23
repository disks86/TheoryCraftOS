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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCommands.hpp"
#include "Emulation/SoftFloat.hpp"

namespace hardware::mali_utgard {

namespace {

constexpr bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1)) == 0; }
constexpr uint32_t round16(uint32_t value) { return (value + 15) & ~15u; }
constexpr bool finite_bits(uint32_t bits) { return (bits & 0x7F800000u) != 0x7F800000u; }

using emulation::softfloat::Env;
using emulation::softfloat::Format;
using emulation::softfloat::Rounding;

uint32_t f32_add(uint32_t a, uint32_t b) {
  Env env;
  return static_cast<uint32_t>(emulation::softfloat::add(Format::F32, a, b, env));
}
uint32_t f32_sub(uint32_t a, uint32_t b) {
  Env env;
  return static_cast<uint32_t>(emulation::softfloat::sub(Format::F32, a, b, env));
}
uint32_t f32_abs(uint32_t a) { return a & 0x7FFFFFFFu; }
constexpr uint32_t kFloatHalf = 0x3F000000;

// The float rounded down / up to an integer, clamped to [0, limit]; `nan_value` for a NaN.
uint32_t to_pixel(uint32_t bits, Rounding rounding, uint32_t limit, uint32_t nan_value) {
  Env env;
  if (emulation::softfloat::is_nan(Format::F32, bits)) return nan_value;
  // Unsigned saturation: a negative value gives 0, a large one 0xFFFFFFFF.
  const uint64_t u = emulation::softfloat::to_integer_saturating(Format::F32, bits, rounding, 32, true, 0, env) & 0xFFFFFFFFu;
  return u > limit ? limit : static_cast<uint32_t>(u);
}

constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

Command state(uint32_t reg, uint32_t value) { return Command{value, plbu::kStateW1 | reg}; }

}  // namespace

bool command_at(ConstByteView list, uint64_t index, Command* out) {
  if (index >= list.size() / kCommandBytes) return false;
  ByteReader in(list.subview(index * kCommandBytes, kCommandBytes));
  out->w0 = in.le32();
  out->w1 = in.le32();
  return in.ok();
}

const char* draw_result_name(DrawResult result) {
  switch (result) {
    case DrawResult::Written: return "written";
    case DrawResult::Empty: return "empty";
    case DrawResult::BadDraw: return "bad draw";
    case DrawResult::NoSpace: return "no space";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------------------- VS

DrawResult write_vs_draw(CommandWriter& out, const VsDraw& d) {
  const bool counts_ok = d.instructions >= 1 && d.instructions <= kMaxGpInstructions && d.prefetch < d.instructions && d.attributes >= 1 &&
                         d.attributes <= kMaxAttributes && d.varyings >= 1 && d.varyings <= kMaxVaryingDescriptors && d.vertices >= 1 &&
                         d.vertices <= kMaxVsDrawVertices && d.uniform_bytes <= kMaxUniformBytes;
  const bool aligned_ok = aligned(d.shader_va, 16) && aligned(d.uniforms_va, 16) && aligned(d.attributes_va, 16) && aligned(d.varyings_va, 16);
  if (!counts_ok || !aligned_ok) [[unlikely]] return DrawResult::BadDraw;
  if (out.space() < uint64_t{vs_draw_commands(d.indexed)} * kCommandBytes) [[unlikely]] return DrawResult::NoSpace;
  if (!d.indexed) {
    out.put(vs::kSemaphoreBegin1W0, vs::kSemaphoreW1);
    out.put(vs::kSemaphoreBegin2W0, vs::kSemaphoreW1);
  }
  out.put(d.uniforms_va, vs::kUniformsW1 | round16(d.uniform_bytes) << 12);
  out.put(d.shader_va, vs::kShaderW1 | (d.instructions * kGpInstructionBytes) << 12);
  out.put(d.prefetch << 20 | (d.instructions - 1) << 10, vs::kShaderInfoW1);
  out.put((d.varyings - 1) << 8 | (d.attributes - 1) << 24, vs::kVaryingAttributeCountW1);
  out.put(vs::kUnknown1W0, vs::kUnknown1W1);
  out.put(d.attributes_va, vs::kAttributesW1 | d.attributes << 17);
  out.put(d.varyings_va, vs::kVaryingsW1 | d.varyings << 17);
  out.put(d.vertices << 24 | (d.indexed ? 1u : 0u), d.vertices >> 8);
  out.put(0, vs::kUnknown2W1);
  out.put(d.indexed ? vs::kSemaphoreEndIndexedW0 : vs::kSemaphoreEndW0, vs::kSemaphoreW1);
  return out.ok() ? DrawResult::Written : DrawResult::NoSpace;
}

const char* vs_op_name(VsOp op) {
  switch (op) {
    case VsOp::Unknown: return "unknown";
    case VsOp::SemaphoreBegin1: return "SEMAPHORE_BEGIN_1";
    case VsOp::SemaphoreBegin2: return "SEMAPHORE_BEGIN_2";
    case VsOp::SemaphoreEnd: return "SEMAPHORE_END";
    case VsOp::UniformsAddress: return "UNIFORMS_ADDRESS";
    case VsOp::ShaderAddress: return "SHADER_ADDRESS";
    case VsOp::ShaderInfo: return "SHADER_INFO";
    case VsOp::VaryingAttributeCount: return "VARYING_ATTRIBUTE_COUNT";
    case VsOp::Unknown1: return "UNKNOWN1";
    case VsOp::AttributesAddress: return "ATTRIBUTES_ADDRESS";
    case VsOp::VaryingsAddress: return "VARYINGS_ADDRESS";
    case VsOp::Draw: return "DRAW";
    case VsOp::Unknown2: return "UNKNOWN2";
    case VsOp::Continue: return "CONTINUE";
  }
  return "?";
}

VsCommand decode_vs(Command c) {
  VsCommand r;
  r.raw = c;
  const uint32_t top = c.w1 >> 28;
  if (c.w1 == vs::kSemaphoreW1) {
    if (c.w0 == vs::kSemaphoreBegin1W0) r.op = VsOp::SemaphoreBegin1;
    else if (c.w0 == vs::kSemaphoreBegin2W0) r.op = VsOp::SemaphoreBegin2;
    else if (c.w0 == vs::kSemaphoreEndIndexedW0 || c.w0 == vs::kSemaphoreEndW0) {
      r.op = VsOp::SemaphoreEnd;
      r.indexed = c.w0 == vs::kSemaphoreEndIndexedW0;
    }
  } else if ((top == 3 || top == 4) && (c.w1 & 0xFFF) == 0) {
    r.op = top == 3 ? VsOp::UniformsAddress : VsOp::ShaderAddress;
    r.address = c.w0;
    r.size = c.w1 >> 12 & 0xFFFF;
  } else if (c.w1 == vs::kShaderInfoW1) {
    if ((c.w0 & 0x3FF) == 0) {
      r.op = VsOp::ShaderInfo;
      r.count = (c.w0 >> 10 & 0x3FF) + 1;
      r.count2 = c.w0 >> 20;
    }
  } else if (c.w1 == vs::kVaryingAttributeCountW1) {
    if ((c.w0 & 0x00FF00FF) == 0) {
      r.op = VsOp::VaryingAttributeCount;
      r.count = (c.w0 >> 24) + 1;
      r.count2 = (c.w0 >> 8 & 0xFF) + 1;
    }
  } else if (c.w1 == vs::kUnknown1W1) {
    if (c.w0 == vs::kUnknown1W0) r.op = VsOp::Unknown1;
  } else if (top == 2 && ((c.w1 & 0x1FFFF) == 0 || (c.w1 & 0x1FFFF) == 8)) {
    r.op = (c.w1 & 0x1FFFF) == 0 ? VsOp::AttributesAddress : VsOp::VaryingsAddress;
    r.address = c.w0;
    r.count = c.w1 >> 17 & 0x7FF;
  } else if (c.w1 == vs::kUnknown2W1) {
    if (c.w0 == 0) r.op = VsOp::Unknown2;
  } else if (c.w1 >> 24 == vs::kContinueTopByte) {
    r.op = VsOp::Continue;
    r.address = c.w0;
  } else if ((c.w1 & 0xFFFFFF00) == 0) {
    if ((c.w0 & 0x00FFFFFE) == 0) {
      r.op = VsOp::Draw;
      r.count = c.w1 << 8 | c.w0 >> 24;
      r.indexed = (c.w0 & 1) != 0;
    }
  }
  return r;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- PLBU

bool primitive_mode_valid(uint32_t mode) { return mode <= 6 || mode == static_cast<uint32_t>(PrimitiveMode::Rectangle); }

Viewport plbu_viewport(uint32_t scale_x, uint32_t scale_y, uint32_t translate_x, uint32_t translate_y, PrimitiveMode mode, uint32_t line_width) {
  Viewport v;
  v.left = f32_sub(translate_x, f32_abs(scale_x));
  v.right = f32_add(translate_x, f32_abs(scale_x));
  v.bottom = f32_sub(translate_y, f32_abs(scale_y));
  v.top = f32_add(translate_y, f32_abs(scale_y));
  if (mode == PrimitiveMode::Lines && line_width != kFloatOne) {
    Env env;
    const uint32_t half = static_cast<uint32_t>(emulation::softfloat::mul(Format::F32, line_width, kFloatHalf, env));
    v.left = f32_sub(v.left, half);
    v.right = f32_add(v.right, half);
    v.bottom = f32_sub(v.bottom, half);
    v.top = f32_add(v.top, half);
  }
  return v;
}

Scissor clip_scissor(const Scissor& s, const Viewport& v, uint32_t fb_width, uint32_t fb_height) {
  Scissor r;
  r.minx = max_u32(min_u32(s.minx, fb_width), to_pixel(v.left, Rounding::Down, fb_width, 0));
  r.maxx = min_u32(min_u32(s.maxx, fb_width), to_pixel(v.right, Rounding::Up, fb_width, fb_width));
  r.miny = max_u32(min_u32(s.miny, fb_height), to_pixel(v.bottom, Rounding::Down, fb_height, 0));
  r.maxy = min_u32(min_u32(s.maxy, fb_height), to_pixel(v.top, Rounding::Up, fb_height, fb_height));
  if (r.maxx < r.minx) r.maxx = r.minx;
  if (r.maxy < r.miny) r.maxy = r.miny;
  return r;
}

bool pack_scissor(const Scissor& s, Command* out) {
  // Field widths (10.4): minx 15 bits (2 in w0, 13 in w1), maxx - 1 15 bits, miny 14 bits, maxy - 1 15 bits.
  if (s.empty() || s.maxx > (1u << 15) || s.maxy > (1u << 14)) [[unlikely]] return false;
  out->w0 = s.minx << 30 | (s.maxy - 1) << 15 | s.miny;
  out->w1 = plbu::kScissorsW1 | (s.maxx - 1) << 13 | s.minx >> 2;
  return true;
}

Scissor unpack_scissor(Command c) {
  Scissor s;
  s.minx = (c.w1 & 0x1FFF) << 2 | c.w0 >> 30;
  s.maxx = (c.w1 >> 13 & 0x7FFF) + 1;
  s.miny = c.w0 & 0x3FFF;
  s.maxy = (c.w0 >> 15 & 0x7FFF) + 1;
  return s;
}

uint32_t primitive_setup_w0(const PlbuDraw& d) {
  uint32_t w0 = plbu::kPrimitiveSetupBase | (d.force_primitive_size ? plbu::kForcePrimitiveSize : 0);
  // Mesa: the front face culled with 0x40000 when front = counter-clockwise, else 0x20000; the back face with the other bit.
  const uint32_t front = d.front_ccw ? plbu::kCullCcw : plbu::kCullCw, back = d.front_ccw ? plbu::kCullCw : plbu::kCullCcw;
  if (d.cull == CullFace::Front || d.cull == CullFace::FrontAndBack) w0 |= front;
  if (d.cull == CullFace::Back || d.cull == CullFace::FrontAndBack) w0 |= back;
  w0 |= (d.indexed ? d.index_size : 0) << 9;
  return w0;
}

bool write_plbu_job_head(CommandWriter& out, const FrameGeometry& g, uint32_t pointer_array_va) {
  if (!aligned(pointer_array_va, kPointerArrayAlignment) || g.tiles_w == 0 || g.tiles_h == 0 || g.blocks() == 0) [[unlikely]] return false;
  if (out.space() < 5 * kCommandBytes) [[unlikely]] return false;
  out.put(state(plbu::kPrimitiveSetup, plbu::kUnknown2W0));
  out.put(state(plbu::kBlockStep, g.shift_min << 28 | g.shift_h << 16 | g.shift_w));
  out.put(state(plbu::kTiledDimensions, (g.tiles_w - 1) << 24 | (g.tiles_h - 1) << 8));
  out.put(g.block_w & 0xFF, plbu::kBlockStrideW1);
  out.put(pointer_array_va, plbu::kArrayAddressW1 | ((g.blocks() - 1) | 1));
  return out.ok();
}

uint32_t plbu_draw_commands(const PlbuDraw& d) {
  uint32_t n = 4 + 1 + 1 + 1 + 1 + 2 + 1;   // viewport, setup, RSW, scissors, UNKNOWN1, depth range, semaphore end
  n += d.indexed ? 0 : 1;                   // semaphore begin
  n += d.force_primitive_size ? 1 : 0;
  n += d.indexed ? 2 + (d.point_sizes_va ? 1 : 0) + 1 : 1;
  return n;
}

DrawResult write_plbu_draw(CommandWriter& out, const PlbuDraw& d) {
  const uint32_t mode = static_cast<uint32_t>(d.mode);
  const bool index_ok = !d.indexed || d.index_size == 1 || d.index_size == 2 || d.index_size == 4;
  const bool fields_ok = primitive_mode_valid(mode) && d.count >= 1 && d.count <= kMaxDrawCount && d.first <= kMaxDrawFirst && index_ok;
  const bool aligned_ok = aligned(d.positions_va, 16) && aligned(d.rsw_va, 64) && aligned(d.point_sizes_va, 4);
  const bool floats_ok = finite_bits(d.viewport.left) && finite_bits(d.viewport.right) && finite_bits(d.viewport.bottom) &&
                         finite_bits(d.viewport.top) && finite_bits(d.depth_near) && finite_bits(d.depth_far) && finite_bits(d.low_primitive_size);
  if (!fields_ok || !aligned_ok || !floats_ok) [[unlikely]] return DrawResult::BadDraw;
  if (d.scissor.empty()) return DrawResult::Empty;
  Command scissors;
  if (!pack_scissor(d.scissor, &scissors)) [[unlikely]] return DrawResult::BadDraw;
  if (out.space() < uint64_t{plbu_draw_commands(d)} * kCommandBytes) [[unlikely]] return DrawResult::NoSpace;

  out.put(state(plbu::kViewportLeft, d.viewport.left));
  out.put(state(plbu::kViewportRight, d.viewport.right));
  out.put(state(plbu::kViewportBottom, d.viewport.bottom));
  out.put(state(plbu::kViewportTop, d.viewport.top));
  if (!d.indexed) out.put(plbu::kSemaphoreBeginW0, plbu::kSemaphoreW1);
  out.put(state(plbu::kPrimitiveSetup, primitive_setup_w0(d)));
  out.put(d.rsw_va, plbu::kRswVertexArrayW1 | d.positions_va >> 4);
  out.put(scissors);
  out.put(state(plbu::kUnknown1, 0));
  out.put(state(plbu::kDepthRangeNear, d.depth_near));
  out.put(state(plbu::kDepthRangeFar, d.depth_far));
  if (d.force_primitive_size) out.put(state(plbu::kLowPrimSize, d.low_primitive_size));
  const uint32_t counts_w0 = d.count << 24 | d.first, counts_w1 = mode << 16 | d.count >> 8;
  if (d.indexed) {
    out.put(state(plbu::kIndexedDest, d.positions_va));
    if (d.point_sizes_va) out.put(state(plbu::kIndexedPointSize, d.point_sizes_va));
    out.put(state(plbu::kIndices, d.indices_va));
  } else {
    out.put(counts_w0, counts_w1);
  }
  out.put(plbu::kSemaphoreEndW0, plbu::kSemaphoreW1);
  if (d.indexed) out.put(counts_w0, plbu::kDrawElementsW1 | counts_w1);
  return out.ok() ? DrawResult::Written : DrawResult::NoSpace;
}

void write_plbu_end(CommandWriter& out) { out.put(0, plbu::kEndW1); }

void write_plbu_heap(CommandWriter& out, uint32_t start, uint32_t end) {
  out.put(state(plbu::kTileHeapStart, start));
  out.put(state(plbu::kTileHeapEnd, end));
}

const char* plbu_op_name(PlbuOp op) {
  switch (op) {
    case PlbuOp::Unknown: return "unknown";
    case PlbuOp::State: return "STATE";
    case PlbuOp::BlockStride: return "BLOCK_STRIDE";
    case PlbuOp::ArrayAddress: return "ARRAY_ADDRESS";
    case PlbuOp::SemaphoreBegin: return "ARRAYS_SEMAPHORE_BEGIN";
    case PlbuOp::SemaphoreEnd: return "ARRAYS_SEMAPHORE_END";
    case PlbuOp::RswVertexArray: return "RSW_VERTEX_ARRAY";
    case PlbuOp::Scissors: return "SCISSORS";
    case PlbuOp::StoreState: return "STORE_STATE";
    case PlbuOp::Flush: return "0xD0000000";
    case PlbuOp::DrawArrays: return "DRAW_ARRAYS";
    case PlbuOp::DrawElements: return "DRAW_ELEMENTS";
    case PlbuOp::Continue: return "CONTINUE";
    case PlbuOp::End: return "END";
  }
  return "?";
}

PlbuCommand decode_plbu(Command c) {
  PlbuCommand r;
  r.raw = c;
  const uint32_t masked = c.w1 & 0xFFE00000;
  if (masked == 0 || masked == plbu::kDrawElementsW1) {
    r.op = masked == 0 ? PlbuOp::DrawArrays : PlbuOp::DrawElements;
    r.mode = c.w1 >> 16 & 0x1F;
    r.count = (c.w1 & 0xFFFF) << 8 | c.w0 >> 24;
    r.first = c.w0 & 0xFFFFFF;
    return r;
  }
  if ((c.w1 & 0xFFFFFF00) == plbu::kStateW1) {
    if ((c.w1 & 0xFF) <= plbu::kDepthRangeFar) {
      r.op = PlbuOp::State;
      r.reg = c.w1 & 0xFF;
    }
    return r;
  }
  if (c.w1 >> 24 == plbu::kArrayAddressW1 >> 24) {
    r.op = PlbuOp::ArrayAddress;
    r.address = c.w0;
    r.blocks = (c.w1 & 0xFFFFFF) + 1;
    return r;
  }
  switch (c.w1 >> 28) {
    case 0x3:
      if (c.w1 == plbu::kBlockStrideW1 && (c.w0 & ~0xFFu) == 0) r.op = PlbuOp::BlockStride;
      break;
    case 0x5:
      if (c.w1 == plbu::kEndW1 && c.w0 == 0) r.op = PlbuOp::End;
      break;
    case 0x6:
      if (c.w1 == plbu::kSemaphoreW1 && c.w0 == plbu::kSemaphoreBeginW0) r.op = PlbuOp::SemaphoreBegin;
      if (c.w1 == plbu::kSemaphoreW1 && c.w0 == plbu::kSemaphoreEndW0) r.op = PlbuOp::SemaphoreEnd;
      break;
    case 0x7:
      if ((c.w0 & (1u << 14)) == 0) {
        r.op = PlbuOp::Scissors;
        r.scissor = unpack_scissor(c);
      }
      break;
    case 0x8:
      r.op = PlbuOp::RswVertexArray;
      r.address = c.w0;
      r.address2 = (c.w1 & 0x0FFFFFFF) << 4;
      break;
    case 0xA:
      if ((c.w1 & 0x0FFFFFF0) == 0x100) {
        r.op = PlbuOp::StoreState;
        r.reg = c.w1 & 0xF;
        r.address = c.w0;
      }
      break;
    case 0xD:
      if (c.w1 == plbu::kFlushW1 && c.w0 == 0) r.op = PlbuOp::Flush;
      break;
    case 0xF:
      r.op = PlbuOp::Continue;
      r.address = c.w0;
      break;
    default:
      break;
  }
  return r;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- validation

const char* list_error_name(ListError error) {
  switch (error) {
    case ListError::None: return "none";
    case ListError::Empty: return "empty";
    case ListError::Misaligned: return "size not a multiple of 8";
    case ListError::UnknownCommand: return "unknown command";
    case ListError::BadField: return "field out of range";
    case ListError::BadAlignment: return "misaligned address";
    case ListError::StateMissing: return "state missing before a draw";
    case ListError::Inconsistent: return "inconsistent state";
    case ListError::SemaphoreMismatch: return "semaphore mismatch";
    case ListError::NoEnd: return "no end";
    case ListError::TooManyDraws: return "too many draws";
  }
  return "?";
}

namespace {

ListError fail(ListReport* report, ListError error, uint64_t index) {
  report->error = error;
  report->index = index;
  return error;
}

}  // namespace

ListError validate_vs(ConstByteView list, const ListLimits& limits, ListReport* report) {
  *report = ListReport{};
  if (list.size() == 0) [[unlikely]] return fail(report, ListError::Empty, 0);
  if (list.size() % kCommandBytes != 0) [[unlikely]] return fail(report, ListError::Misaligned, list.size() / kCommandBytes);
  const uint64_t n = list.size() / kCommandBytes;
  // What the draw needs, from the commands before it (10.3).
  uint32_t shader_bytes = 0, instructions = 0, prefetch = 0, counted_attributes = 0, counted_varyings = 0, attributes = 0, varyings = 0;
  bool have_shader = false, have_info = false, have_counts = false, have_attributes = false, have_varyings = false;
  bool begin1 = false, begin2 = false;
  for (uint64_t i = 0; i < n; ++i) {
    Command c;
    if (!command_at(list, i, &c)) [[unlikely]] return fail(report, ListError::Misaligned, i);
    const VsCommand v = decode_vs(c);
    switch (v.op) {
      case VsOp::Unknown: return fail(report, ListError::UnknownCommand, i);
      case VsOp::SemaphoreBegin1:
        if (begin1) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, i);
        begin1 = true;
        break;
      case VsOp::SemaphoreBegin2:
        if (!begin1 || begin2) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, i);
        begin2 = true;
        break;
      case VsOp::SemaphoreEnd:
        // A non-indexed draw ends the pair it opened; an indexed draw opens none (10.3: the begins are for non-indexed draws only).
        if (v.indexed == begin1 || begin1 != begin2) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, i);
        begin1 = begin2 = false;
        break;
      case VsOp::UniformsAddress:
        if (!aligned(v.address, 16) || !aligned(v.size, 16)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        break;
      case VsOp::ShaderAddress:
        if (!aligned(v.address, 16)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        if (v.size == 0 || !aligned(v.size, kGpInstructionBytes) || v.size > kMaxGpInstructions * kGpInstructionBytes) [[unlikely]]
          return fail(report, ListError::BadField, i);
        shader_bytes = v.size;
        have_shader = true;
        break;
      case VsOp::ShaderInfo:
        if (v.count > kMaxGpInstructions || v.count2 >= v.count) [[unlikely]] return fail(report, ListError::BadField, i);
        instructions = v.count, prefetch = v.count2;
        have_info = true;
        break;
      case VsOp::VaryingAttributeCount:
        if (v.count > kMaxAttributes || v.count2 > kMaxVaryingDescriptors) [[unlikely]] return fail(report, ListError::BadField, i);
        counted_attributes = v.count, counted_varyings = v.count2;
        have_counts = true;
        break;
      case VsOp::AttributesAddress:
      case VsOp::VaryingsAddress: {
        const bool attr = v.op == VsOp::AttributesAddress;
        if (!aligned(v.address, 16)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        if (v.count == 0 || v.count > (attr ? kMaxAttributes : kMaxVaryingDescriptors)) [[unlikely]] return fail(report, ListError::BadField, i);
        (attr ? attributes : varyings) = v.count;
        (attr ? have_attributes : have_varyings) = true;
        break;
      }
      case VsOp::Draw:
        if (!have_shader || !have_info || !have_counts || !have_attributes || !have_varyings) [[unlikely]]
          return fail(report, ListError::StateMissing, i);
        if (v.count == 0 || v.count > kMaxVsDrawVertices) [[unlikely]] return fail(report, ListError::BadField, i);
        if (shader_bytes < instructions * kGpInstructionBytes || prefetch >= instructions || counted_attributes != attributes ||
            counted_varyings != varyings) [[unlikely]]
          return fail(report, ListError::Inconsistent, i);
        if (v.indexed == begin1) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, i);
        if (++report->draws > limits.max_draws) [[unlikely]] return fail(report, ListError::TooManyDraws, i);
        break;
      case VsOp::Unknown1:
      case VsOp::Unknown2:
        break;
      case VsOp::Continue:
        if (i + 1 != n) [[unlikely]] return fail(report, ListError::NoEnd, i + 1);
        if (!aligned(v.address, kCommandBytes)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        report->continues = true;
        report->continue_va = v.address;
        return ListError::None;   // the rest is in another buffer: the pairs may close there
    }
  }
  if (begin1) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, n);
  return ListError::None;
}

ListError validate_plbu(ConstByteView list, const ListLimits& limits, ListReport* report) {
  *report = ListReport{};
  if (list.size() == 0) [[unlikely]] return fail(report, ListError::Empty, 0);
  if (list.size() % kCommandBytes != 0) [[unlikely]] return fail(report, ListError::Misaligned, list.size() / kCommandBytes);
  const uint64_t n = list.size() / kCommandBytes;
  uint32_t set = 0;   // bit r: state register r written
  uint32_t value[16] = {};
  bool have_stride = false, have_array = false, have_rsw = false, have_setup = false, open = false, consistent = false;
  uint32_t block_stride = 0, array_blocks = 0;
  for (uint64_t i = 0; i < n; ++i) {
    Command c;
    if (!command_at(list, i, &c)) [[unlikely]] return fail(report, ListError::Misaligned, i);
    const PlbuCommand p = decode_plbu(c);
    switch (p.op) {
      case PlbuOp::Unknown: return fail(report, ListError::UnknownCommand, i);
      case PlbuOp::State: {
        const uint32_t w0 = c.w0;
        switch (p.reg) {
          case plbu::kBlockStep: {
            const uint32_t sw = w0 & 0xFFFF, sh = w0 >> 16 & 0xFFF, smin = w0 >> 28;
            if (sw > 8 || sh > 8 || smin > 2 || smin > sw || smin > sh) [[unlikely]] return fail(report, ListError::BadField, i);
            consistent = false;
            break;
          }
          case plbu::kTiledDimensions:
            if ((w0 & 0x00FF00FF) != 0) [[unlikely]] return fail(report, ListError::BadField, i);
            consistent = false;
            break;
          case plbu::kPrimitiveSetup: {
            const uint32_t known = plbu::kPrimitiveSetupBase | plbu::kForcePrimitiveSize | plbu::kCullCw | plbu::kCullCcw | 0xE00;
            if ((w0 & ~known) != 0) [[unlikely]] return fail(report, ListError::BadField, i);
            have_setup = true;   // UNKNOWN2 writes the same register (0x200: the reload and clear draws use it as their setup, 11.10)
            break;
          }
          case plbu::kViewportBottom:
          case plbu::kViewportTop:
          case plbu::kViewportLeft:
          case plbu::kViewportRight:
          case plbu::kDepthRangeNear:
          case plbu::kDepthRangeFar:
          case plbu::kLowPrimSize:
            if (!finite_bits(w0)) [[unlikely]] return fail(report, ListError::BadField, i);
            break;
          case plbu::kIndexedDest:
            if (!aligned(w0, 16)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
            break;
          case plbu::kIndexedPointSize:
            if (!aligned(w0, 4)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
            break;
          case plbu::kTileHeapStart:
          case plbu::kTileHeapEnd:
            ++report->legacy_commands;
            break;
          default:
            break;
        }
        set |= 1u << p.reg;
        value[p.reg] = w0;
        break;
      }
      case PlbuOp::BlockStride:
        block_stride = c.w0 & 0xFF;
        if (block_stride == 0) [[unlikely]] return fail(report, ListError::BadField, i);
        have_stride = true;
        consistent = false;
        break;
      case PlbuOp::ArrayAddress:
        if (!aligned(p.address, kPointerArrayAlignment)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        if (p.blocks > limits.max_blocks) [[unlikely]] return fail(report, ListError::BadField, i);
        array_blocks = p.blocks;
        have_array = true;
        consistent = false;
        break;
      case PlbuOp::SemaphoreBegin:
        if (open) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, i);
        open = true;
        break;
      case PlbuOp::SemaphoreEnd:
        open = false;   // indexed draws end a pair they did not open (10.4)
        break;
      case PlbuOp::RswVertexArray:
        if (!aligned(p.address, 64)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        have_rsw = true;
        break;
      case PlbuOp::Scissors:
        if (p.scissor.minx >= p.scissor.maxx || p.scissor.miny >= p.scissor.maxy) [[unlikely]] return fail(report, ListError::BadField, i);
        break;
      case PlbuOp::StoreState:
      case PlbuOp::Flush:
        ++report->legacy_commands;
        break;
      case PlbuOp::DrawArrays:
      case PlbuOp::DrawElements: {
        const bool elements = p.op == PlbuOp::DrawElements;
        constexpr uint32_t kViewportBits = 1u << plbu::kViewportBottom | 1u << plbu::kViewportTop | 1u << plbu::kViewportLeft |
                                           1u << plbu::kViewportRight;
        constexpr uint32_t kHeadBits = 1u << plbu::kBlockStep | 1u << plbu::kTiledDimensions;
        const uint32_t need = kViewportBits | kHeadBits | (elements ? (1u << plbu::kIndices | 1u << plbu::kIndexedDest) : 0);
        if ((set & need) != need || !have_stride || !have_array || !have_rsw || !have_setup) [[unlikely]]
          return fail(report, ListError::StateMissing, i);
        if (!primitive_mode_valid(p.mode) || p.count == 0) [[unlikely]] return fail(report, ListError::BadField, i);
        if (!consistent) {
          // The job head against itself (10.5): block_w = ceil(tiles_w / 2^shift_w), and the pointer array holds every block.
          const uint32_t step = value[plbu::kBlockStep], dims = value[plbu::kTiledDimensions];
          const uint32_t sw = step & 0xFFFF, sh = step >> 16 & 0xFFF;
          const uint32_t tiles_w = (dims >> 24) + 1, tiles_h = (dims >> 8 & 0xFF) + 1;
          const uint32_t bw = (tiles_w + (1u << sw) - 1) >> sw, bh = (tiles_h + (1u << sh) - 1) >> sh;
          if (bw != block_stride || bw > kMaxBlockSide || bh > kMaxBlockSide || bw * bh > array_blocks) [[unlikely]]
            return fail(report, ListError::Inconsistent, i);
          consistent = true;
        }
        if (++report->draws > limits.max_draws) [[unlikely]] return fail(report, ListError::TooManyDraws, i);
        break;
      }
      case PlbuOp::Continue:
        if (i + 1 != n) [[unlikely]] return fail(report, ListError::NoEnd, i + 1);
        if (!aligned(p.address, kCommandBytes)) [[unlikely]] return fail(report, ListError::BadAlignment, i);
        report->continues = true;
        report->continue_va = p.address;
        return ListError::None;
      case PlbuOp::End:
        if (i + 1 != n) [[unlikely]] return fail(report, ListError::NoEnd, i + 1);
        if (open) [[unlikely]] return fail(report, ListError::SemaphoreMismatch, i);
        return ListError::None;
    }
  }
  return fail(report, ListError::NoEnd, n);
}

}  // namespace hardware::mali_utgard
