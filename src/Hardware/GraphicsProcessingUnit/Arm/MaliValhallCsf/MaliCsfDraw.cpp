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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDraw.hpp"

namespace hardware::mali_csf {

namespace {

constexpr const char* kFuncNames[] = {"Never", "Less", "Equal", "Lequal", "Greater", "Not Equal", "Gequal", "Always"};
constexpr const char* kStencilOpNames[] = {"Keep", "Replace", "Zero", "Invert", "Incr Wrap", "Decr Wrap", "Incr Sat", "Decr Sat"};
constexpr const char* kDrawModeNames[] = {"Points", "Lines", "Line strip", "Line loop", "Triangles", "Triangle strip", "Triangle fan"};

const char* func_name(CompareFunc f) { return kFuncNames[static_cast<uint32_t>(f) & 7]; }
const char* stencil_op_name(StencilOperation op) { return kStencilOpNames[static_cast<uint32_t>(op) & 7]; }

// One channel group's A + B x C (the Blend Function structure).
struct Function {
  const char* a = "Src";
  bool negate_a = false;
  const char* b = "Src";
  bool negate_b = false;
  const char* c = "Zero";
  bool invert_c = false;
};

// The C operand for a factor (One is the inverted Zero).
[[nodiscard]] bool factor_operand(BlendFactor f, const char** c, bool* invert) {
  switch (f) {
    case BlendFactor::Zero: *c = "Zero"; *invert = false; return true;
    case BlendFactor::One: *c = "Zero"; *invert = true; return true;
    case BlendFactor::SrcColor: *c = "Src"; *invert = false; return true;
    case BlendFactor::InvSrcColor: *c = "Src"; *invert = true; return true;
    case BlendFactor::SrcAlpha: *c = "Src Alpha"; *invert = false; return true;
    case BlendFactor::InvSrcAlpha: *c = "Src Alpha"; *invert = true; return true;
    case BlendFactor::DstColor: *c = "Dest"; *invert = false; return true;
    case BlendFactor::InvDstColor: *c = "Dest"; *invert = true; return true;
    case BlendFactor::DstAlpha: *c = "Dest Alpha"; *invert = false; return true;
    case BlendFactor::InvDstAlpha: *c = "Dest Alpha"; *invert = true; return true;
    case BlendFactor::Constant: *c = "Constant"; *invert = false; return true;
    case BlendFactor::InvConstant: *c = "Constant"; *invert = true; return true;
  }
  return false;
}

// In the alpha group a colour factor is the alpha factor (C = Src reads the source alpha there).
constexpr BlendFactor alpha_group(BlendFactor f) {
  switch (f) {
    case BlendFactor::SrcAlpha: return BlendFactor::SrcColor;
    case BlendFactor::InvSrcAlpha: return BlendFactor::InvSrcColor;
    case BlendFactor::DstAlpha: return BlendFactor::DstColor;
    case BlendFactor::InvDstAlpha: return BlendFactor::InvDstColor;
    default: return f;
  }
}

constexpr bool complementary(BlendFactor a, BlendFactor b) {
  const uint32_t x = static_cast<uint32_t>(a), y = static_cast<uint32_t>(b);
  // The pairs (SrcColor, InvSrcColor) .. (Constant, InvConstant) are adjacent, the plain factor even.
  return x >= 2 && y >= 2 && (x ^ 1) == y;
}

// src x Fs (op) dst x Fd as A + B x C (MaliValhallJm.md 11.7). False when fixed function cannot compute it.
[[nodiscard]] bool map_function(const BlendChannel& ch, Function* out) {
  const BlendFactor fs = ch.src, fd = ch.dst;
  const bool add = ch.op == BlendOp::Add, sub = ch.op == BlendOp::Subtract, rsub = ch.op == BlendOp::ReverseSubtract;
  Function f;
  if (fs == BlendFactor::Zero) {          // +-dst x Fd
    f.a = "Zero";
    f.b = "Dest";
    f.negate_b = sub;
    return factor_operand(fd, &f.c, &f.invert_c) && ((*out = f), true);
  }
  if (fd == BlendFactor::Zero) {          // +-src x Fs
    f.a = "Zero";
    f.b = "Src";
    f.negate_b = rsub;
    return factor_operand(fs, &f.c, &f.invert_c) && ((*out = f), true);
  }
  if (fs == BlendFactor::One) {           // src +- dst x Fd
    f.a = "Src";
    f.negate_a = rsub;
    f.b = "Dest";
    f.negate_b = sub;
    return factor_operand(fd, &f.c, &f.invert_c) && ((*out = f), true);
  }
  if (fd == BlendFactor::One) {           // dst +- src x Fs
    f.a = "Dest";
    f.negate_a = sub;
    f.b = "Src";
    f.negate_b = rsub;
    return factor_operand(fs, &f.c, &f.invert_c) && ((*out = f), true);
  }
  if (fs == fd) {                         // (src +- dst) x F
    f.a = "Zero";
    f.b = add ? "Src Plus Dest" : "Src Minus Dest";
    f.negate_b = rsub;
    return factor_operand(fs, &f.c, &f.invert_c) && ((*out = f), true);
  }
  if (complementary(fs, fd)) {            // src x F + dst x (1 - F) = dst + (src - dst) x F, and the subtractions
    f.a = "Dest";
    f.negate_a = sub;
    f.b = add ? "Src Minus Dest" : "Src Plus Dest";
    f.negate_b = rsub;
    return factor_operand(fs, &f.c, &f.invert_c) && ((*out = f), true);
  }
  if (add && fs == BlendFactor::DstColor && fd == BlendFactor::SrcColor) {   // 2 x src x dst
    f.a = "Zero";
    f.b = "Dest";
    f.c = "Src x 2";
    *out = f;
    return true;
  }
  return false;
}

constexpr bool text_is(const char* a, const char* b) { return cs::text_equal(a, b); }
bool function_reads_destination(const Function& f) {
  return text_is(f.a, "Dest") || text_is(f.b, "Dest") || text_is(f.b, "Src Plus Dest") || text_is(f.b, "Src Minus Dest") || text_is(f.c, "Dest") ||
         text_is(f.c, "Dest Alpha");
}

[[nodiscard]] bool pack_function(uint32_t arch, const Function& f, uint64_t* out) {
  return pack_value("Blend Function", arch, out, [&](DescriptorWriter& w) {
    w.set_enum("A", f.a).set_bool("Negate A", f.negate_a).set_enum("B", f.b).set_bool("Negate B", f.negate_b).set_enum("C", f.c).set_bool("Invert C", f.invert_c);
  });
}

constexpr bool is_replace(const BlendChannel& ch) { return ch.src == BlendFactor::One && ch.dst == BlendFactor::Zero && ch.op == BlendOp::Add; }
constexpr bool uses_constant(const BlendChannel& ch) {
  return ch.src == BlendFactor::Constant || ch.src == BlendFactor::InvConstant || ch.dst == BlendFactor::Constant || ch.dst == BlendFactor::InvConstant;
}

}  // namespace

Status blend_equation(uint32_t arch, const BlendTarget& target, uint32_t* equation, bool* reads_destination) {
  *equation = 0;
  *reads_destination = false;
  if ((target.write_mask >> 4) != 0) [[unlikely]] return Status::InvalidArgument;
  Function rgb, alpha;   // (the defaults are the replace: src + src x 0)
  if (target.enabled) {
    BlendChannel a = target.alpha;
    a.src = alpha_group(a.src);
    a.dst = alpha_group(a.dst);
    if (!map_function(target.color, &rgb) || !map_function(a, &alpha)) [[unlikely]] return Status::Unsupported;
  }
  uint64_t rgb_bits = 0, alpha_bits = 0, value = 0;
  if (!pack_function(arch, rgb, &rgb_bits) || !pack_function(arch, alpha, &alpha_bits) ||
      !pack_value("Blend Equation", arch, &value,
                  [&](DescriptorWriter& w) { w.set("RGB", rgb_bits).set("Alpha", alpha_bits).set("Color Mask", target.write_mask); })) [[unlikely]]
    return Status::Unsupported;
  *equation = static_cast<uint32_t>(value);
  *reads_destination = function_reads_destination(rgb) || function_reads_destination(alpha) || target.write_mask != 0xF;
  return Status::Ok;
}

Status encode_blend(uint32_t arch, const BlendTarget& target, uint32_t rt, ByteView memory) {
  const desc::Layout* layout = find_layout("Blend", arch);
  if (layout == nullptr || rt >= kMaxColorTargets) [[unlikely]] return layout == nullptr ? Status::Unsupported : Status::InvalidArgument;
  uint32_t equation = 0;
  bool reads = false;
  const Status s = blend_equation(arch, target, &equation, &reads);
  if (s != Status::Ok) [[unlikely]] return s;
  const bool written = target.write_mask != 0;
  const bool opaque = written && target.write_mask == 0xF && (!target.enabled || (is_replace(target.color) && is_replace(target.alpha)));
  const int64_t format = color_pixel_format(target.format, arch);
  if (format < 0) [[unlikely]] return Status::Unsupported;
  uint64_t conversion = 0, fixed = 0, internal = 0;
  const bool packed =
      pack_value("Internal Conversion", arch, &conversion, [&](DescriptorWriter& w) { w.set("Memory Format", static_cast<uint64_t>(format)); }) &&
      pack_value("Blend Fixed-Function", arch, &fixed, [&](DescriptorWriter& w) { w.set("Num Comps", 4).set("RT", rt).set("Conversion", conversion); }) &&
      pack_value("Internal Blend", arch, &internal, [&](DescriptorWriter& w) {
        if (written) w.set("Fixed-Function", fixed);
        w.set_enum("Mode", !written ? "Off" : opaque ? "Opaque" : "Fixed-Function");
      });
  if (!packed) [[unlikely]] return Status::Unsupported;
  // The constant scaled to the 8-bit target and left-aligned in 16 bits (11.7).
  const uint32_t constant8 = (uint32_t{target.constant} * 255 + 32767) / 65535;
  const bool constant = target.enabled && (uses_constant(target.color) || uses_constant(target.alpha));
  DescriptorWriter w(*layout, arch, memory);
  w.set_bool("Load Destination", written && !opaque && reads)
      .set_bool("Enable", written)
      .set_bool("sRGB", color_is_srgb(target.format))
      .set_bool("Round to FB precision", true)
      .set("Blend Constant", constant ? constant8 << 8 : 0)
      .set("Equation", equation)
      .set("Internal", internal);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_blend_array(uint32_t arch, ArrayView<const BlendTarget> targets, DescriptorArena& arena, uint64_t* va, uint64_t* value) {
  *va = 0;
  *value = 0;
  if (targets.empty() || targets.size() > kMaxColorTargets) [[unlikely]] return Status::InvalidArgument;
  ByteView memory;
  if (!arena.allocate(targets.size() * kBlendBytes, 64, &memory, va)) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t i = 0; i < targets.size(); ++i) {
    const Status s = encode_blend(arch, targets[i], i, memory.subview(uint64_t{i} * kBlendBytes, kBlendBytes));
    if (s != Status::Ok) [[unlikely]] return s;
  }
  *value = *va | targets.size();   // the Draw's Blend count (3:0) and Blend (63:4, the 16-byte aligned address)
  return Status::Ok;
}

bool depth_stencil_trivial(const DepthStencilState& state) {
  const bool depth = !state.depth_test || state.depth_func == CompareFunc::Always;
  const bool stencil = !state.stencil_test || (state.front.func == CompareFunc::Always && state.back.func == CompareFunc::Always);
  return depth && stencil;
}

Status encode_depth_stencil(uint32_t arch, const DepthStencilState& state, ByteView memory) {
  const desc::Layout* layout = find_layout("Depth/stencil", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  DescriptorWriter w(*layout, arch, memory);
  const StencilFace keep;
  const StencilFace& front = state.stencil_test ? state.front : keep;
  const StencilFace& back = state.stencil_test ? state.back : keep;
  w.set_enum("Front compare function", func_name(front.func))
      .set_enum("Front stencil fail", stencil_op_name(front.fail))
      .set_enum("Front depth fail", stencil_op_name(front.depth_fail))
      .set_enum("Front depth pass", stencil_op_name(front.pass))
      .set_enum("Back compare function", func_name(back.func))
      .set_enum("Back stencil fail", stencil_op_name(back.fail))
      .set_enum("Back depth fail", stencil_op_name(back.depth_fail))
      .set_enum("Back depth pass", stencil_op_name(back.pass))
      .set_bool("Stencil test enable", state.stencil_test)
      .set("Front write mask", front.write_mask)
      .set("Back write mask", back.write_mask)
      .set("Front value mask", front.value_mask)
      .set("Back value mask", back.value_mask)
      .set("Front reference value", front.reference)
      .set("Back reference value", back.reference)
      .set_enum("Depth clamp mode", state.clamp_to_viewport ? "Bounds" : "[0, 1]")
      .set_enum("Depth source", state.shader_writes_depth ? "Shader" : "Fixed function")
      .set_bool("Depth write enable", state.depth_test && state.depth_write)
      .set_bool("Depth bias enable", state.depth_bias)
      .set_enum("Depth function", func_name(state.depth_test ? state.depth_func : CompareFunc::Always));
  if (state.depth_bias) w.set("Depth units", state.bias_units_bits).set("Depth factor", state.bias_factor_bits).set("Depth bias clamp", state.bias_clamp_bits);
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

Status encode_dcd_flags(uint32_t arch, const DrawFlags& flags, DcdWords* out) {
  *out = DcdWords();
  if ((flags.render_target_mask >> kMaxColorTargets) != 0 || (flags.sample_mask >> 16) != 0) [[unlikely]] return Status::InvalidArgument;
  const FragmentInfo& fs = flags.fragment;
  // Pixel kill and ZS update (MaliValhallJm.md 11.6).
  const char* kill = "Force Early";
  const char* update = "Force Early";
  bool to_kill = true, to_be_killed = true;
  if (fs.present && !fs.early_fragment_tests) {
    const bool coverage = fs.writes_coverage || fs.discards;
    const bool late_update = fs.writes_depth || fs.writes_stencil || flags.alpha_to_coverage ||
                             (coverage && (flags.depth_stencil_written || flags.occlusion)) || fs.reads_tile_buffer;
    const bool late_kill = fs.writes_depth || fs.writes_stencil || fs.side_effects;
    const char* early = flags.depth_stencil_trivial ? "Weak Early" : "Force Early";
    kill = late_kill ? "Force Late" : early;
    update = late_update ? "Force Late" : early;
  }
  if (fs.present) {
    // Unit decision: a draw with a fragment shader never kills earlier fragments (that needs knowledge of blending and coverage the draw does not
    // carry); it may be killed unless it has side effects.
    to_kill = false;
    to_be_killed = !fs.side_effects;
  }
  uint64_t f0 = 0, f1 = 0, f2 = 0;
  const bool ok =
      pack_value("DCD Flags 0", arch, &f0,
                 [&](DescriptorWriter& w) {
                   w.set_bool("Allow Forward Pixel To Kill", to_kill)
                       .set_bool("Allow Forward Pixel To Be Killed", to_be_killed)
                       .set_enum("Pixel Kill Operation", kill)
                       .set_enum("ZS Update Operation", update)
                       .set_enum("Occlusion Query", flags.occlusion ? "Counter" : "Disabled")
                       .set_bool("Front Face CCW", flags.front_ccw)
                       .set_bool("Cull Front Face", flags.cull_front)
                       .set_bool("Cull Back Face", flags.cull_back)
                       .set_bool("Multisample Enable", flags.multisample)
                       .set_bool("Shader Modifies Coverage", fs.present && (fs.writes_coverage || fs.discards || flags.alpha_to_coverage))
                       .set_bool("Alpha To Coverage", flags.alpha_to_coverage);
                 }) &&
      pack_value("DCD Flags 1", arch, &f1,
                 [&](DescriptorWriter& w) { w.set("Sample Mask", flags.sample_mask).set("Render Target Mask", flags.render_target_mask); }) &&
      pack_value("DCD Flags 2", arch, &f2, [&](DescriptorWriter& w) { w.set("Write Mask", flags.render_target_mask); });
  if (!ok) [[unlikely]] return Status::Unsupported;
  out->flags0 = static_cast<uint32_t>(f0);
  out->flags1 = static_cast<uint32_t>(f1);
  out->flags2 = static_cast<uint32_t>(f2);
  return Status::Ok;
}

Status encode_primitive_flags(uint32_t arch, const PrimitiveInfo& info, uint32_t* out) {
  *out = 0;
  const char* index = info.index_bytes == 0 ? "None" : info.index_bytes == 1 ? "UINT8" : info.index_bytes == 2 ? "UINT16" : info.index_bytes == 4 ? "UINT32" : nullptr;
  const uint32_t mode = static_cast<uint32_t>(info.topology);
  if (index == nullptr || mode >= sizeof(kDrawModeNames) / sizeof(kDrawModeNames[0]) || (info.point_size && info.topology != Topology::Points) ||
      (info.primitive_restart && info.index_bytes == 0)) [[unlikely]]
    return Status::InvalidArgument;
  const bool lines = info.topology == Topology::Lines || info.topology == Topology::LineStrip || info.topology == Topology::LineLoop;
  const bool has_size_array = find_layout("Primitive Flags", arch) != nullptr &&
                              find_field(*find_layout("Primitive Flags", arch), "Point size array format") != nullptr;
  uint64_t value = 0;
  if (!pack_value("Primitive Flags", arch, &value, [&](DescriptorWriter& w) {
        w.set_enum("Draw mode", kDrawModeNames[mode])
            .set_enum("Index type", index)
            .set_bool("Allow rotating primitives", !lines && info.topology != Topology::Points && !info.flat_shading)
            .set_bool("Low Depth Cull", info.depth_clip)
            .set_bool("High Depth Cull", info.depth_clip)
            .set_bool("Secondary Shader", info.secondary_shader)
            .set_bool("Primitive restart", info.primitive_restart)
            .set_enum("Position FIFO format", info.point_size ? "Extended" : "Basic");
        if (has_size_array) w.set_enum("Point size array format", info.point_size ? "FP16" : "None");
      })) [[unlikely]]
    return Status::Unsupported;
  *out = static_cast<uint32_t>(value);
  return Status::Ok;
}

Status encode_scissor(uint32_t arch, uint32_t min_x, uint32_t min_y, uint32_t max_x, uint32_t max_y, uint64_t* out) {
  *out = 0;
  if (min_x > max_x || min_y > max_y || max_x > 0xFFFF || max_y > 0xFFFF) [[unlikely]] return Status::InvalidArgument;
  return pack_value("Scissor", arch, out, [&](DescriptorWriter& w) {
           w.set("Scissor Minimum X", min_x).set("Scissor Minimum Y", min_y).set("Scissor Maximum X", max_x).set("Scissor Maximum Y", max_y);
         })
             ? Status::Ok
             : Status::Unsupported;
}

Status encode_idvs(uint32_t arch, const IdvsDraw& d, CsBuilder& stream) {
  const CsEncoding& e = stream.encoding();
  if (!e.ready() || e.arch() != arch) [[unlikely]] return Status::InvalidArgument;
  const bool v12 = arch >= 12;
  const bool aligned = (d.vertex.spd_va & 31) == 0 && (d.fragment.spd_va & 31) == 0 && (d.varying_spd_va & 31) == 0 && (d.tiler_context_va & 63) == 0 &&
                       (d.zsd_va & 31) == 0 && (d.blend & ~uint64_t{15} & 63) == 0 && (d.vertex.tsd_va & 63) == 0 && (d.fragment.tsd_va & 63) == 0;
  if (d.vertex.spd_va == 0 || d.vertex.tsd_va == 0 || d.tiler_context_va == 0 || d.zsd_va == 0 || (d.blend & 15) == 0 ||
      (d.fragment.spd_va != 0 && d.fragment.tsd_va == 0) || d.count == 0 || d.instance_count == 0 || !aligned) [[unlikely]]
    return Status::InvalidArgument;
  if (v12 && d.varying_spd_va != 0 && d.varying_spd_va != d.vertex.spd_va + kShaderProgramBytes) [[unlikely]] return Status::InvalidArgument;
  uint64_t index_type = 0, secondary = 0;
  if (!read_value_field("Primitive Flags", arch, d.primitive_flags, "Index type", &index_type) ||
      !read_value_field("Primitive Flags", arch, d.primitive_flags, "Secondary Shader", &secondary)) [[unlikely]]
    return Status::Unsupported;
  if ((index_type != 0) != (d.index_buffer_va != 0) || (index_type != 0 && d.index_buffer_bytes == 0) || (secondary != 0) != (d.varying_spd_va != 0))
    [[unlikely]]
    return Status::InvalidArgument;

  bool missing = false;
  auto reg = [&](const char* name) -> uint32_t {
    const int32_t r = e.staging_register("IDVS", name);
    missing |= r < 0;
    return r < 0 ? 0u : static_cast<uint32_t>(r);
  };
  auto put32 = [&](const char* name, uint32_t value) {
    const uint32_t r = reg(name);
    if (!missing) stream.move32(r, value);
  };
  auto put64 = [&](const char* name, uint64_t value) {
    const uint32_t r = reg(name);
    if (!missing) stream.move64(r, value);
  };

  if (v12) {
    put64("VERTEX_SRT", d.vertex.srt);
    put64("FRAGMENT_SRT", d.fragment.srt);
    put64("VERTEX_FAU", d.vertex.fau);
    put64("FRAGMENT_FAU", d.fragment.fau);
    put64("VERTEX_SPD", d.vertex.spd_va);
    put64("FRAGMENT_SPD", d.fragment.spd_va);
    put64("VERTEX_TSD", d.vertex.tsd_va);
    put64("FRAGMENT_TSD", d.fragment.tsd_va);
    // The Viewport descriptor's two halves.
    const desc::Layout* viewport = find_layout("Viewport", arch);
    uint8_t vp[16] = {};
    if (viewport == nullptr) [[unlikely]] return Status::Unsupported;
    DescriptorWriter w(*viewport, arch, ByteView(vp));
    w.set("Min X", d.viewport_min_x)
        .set("Min Y", d.viewport_min_y)
        .set("Max X", d.viewport_max_x)
        .set("Max Y", d.viewport_max_y)
        .set("Min Depth", d.min_depth_bits)
        .set("Max Depth", d.max_depth_bits);
    if (!w.finish()) [[unlikely]] return Status::InvalidArgument;
    uint64_t low = 0, high = 0;
    for (uint32_t i = 0; i < 8; ++i) {
      low |= uint64_t{vp[i]} << (8 * i);
      high |= uint64_t{vp[8 + i]} << (8 * i);
    }
    put64("VIEWPORT_LOW", low);
    put64("VIEWPORT_HIGH", high);
    put32("DCD2", d.dcd.flags2);
    put64("OQ", d.occlusion_va);
  } else {
    put64("SRT_0", d.vertex.srt);
    put64("SRT_2", d.fragment.srt);
    put64("FAU_0", d.vertex.fau);
    put64("FAU_2", d.fragment.fau);
    put64("SPD_0", d.vertex.spd_va);
    put64("SPD_1", d.varying_spd_va);
    put64("SPD_2", d.fragment.spd_va);
    put64("TSD_0", d.vertex.tsd_va);
    put64("TSD_2", d.fragment.tsd_va);
    put32("LOW_DEPTH_CLAMP", d.min_depth_bits);
    put32("HIGH_DEPTH_CLAMP", d.max_depth_bits);
    put32("DCD2", d.dcd.flags2);
    put64("OQ", d.occlusion_va);
  }
  const bool indexed = d.index_buffer_va != 0;
  put32("GLOBAL_ATTRIBUTE_OFFSET", 0);
  put32("INDEX_COUNT", d.count);
  put32("INSTANCE_COUNT", d.instance_count);
  put32("INDEX_OFFSET", indexed ? d.first_index : 0);
  put32("VERTEX_OFFSET", static_cast<uint32_t>(d.vertex_offset));
  put32("INSTANCE_OFFSET", d.first_instance);
  put64("TILER_CTX", d.tiler_context_va);
  put64("SCISSOR_BOX", d.scissor);
  put64("INDEX_BUFFER", d.index_buffer_va);
  put32("INDEX_BUFFER_SIZE", d.index_buffer_bytes);
  put32("VARY_SIZE", d.varying_bytes);
  put64("ZSD", d.zsd_va);
  put64("BLEND_DESC", d.blend);
  put32("TILER_FLAGS", d.primitive_flags);
  put32("DCD0", d.dcd.flags0);
  put32("DCD1", d.dcd.flags1);
  // The point size / line width (v10..v12 PRIMITIVE_SIZE, v13+ LINE_WIDTH) and, from v11, the second tiler flags word (its defaults: 1x1, Keep).
  put32(arch >= 13 ? "LINE_WIDTH" : "PRIMITIVE_SIZE", d.primitive_size_bits);
  if (arch >= 11) {
    uint64_t flags2 = 0;
    if (!pack_value("Primitive Flags 2", arch, &flags2, [](DescriptorWriter&) {})) [[unlikely]] return Status::Unsupported;
    put32("TILER_FLAGS2", static_cast<uint32_t>(flags2));
  }
  if (missing) [[unlikely]] return Status::Unsupported;
  if (v12) {
    stream.emit(CsOp::RunIdvs2).set("Malloc Enable", 1);
  } else {
    stream.emit(CsOp::RunIdvs).set("Malloc enable", 1).set("Fragment SRT select", 1).set("Fragment TSD select", 1);
  }
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

Status encode_heap_set(CsBuilder& stream, uint32_t address_reg, uint64_t heap_context_va) {
  if (heap_context_va == 0) [[unlikely]] return Status::InvalidArgument;
  stream.move64(address_reg, heap_context_va);
  stream.heap_set(address_reg);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

Status encode_tiling_start(uint32_t arch, CsBuilder& stream, uint32_t other_slot) {
  const int64_t started = cs::cs_enum("CS Heap Operation", "Vertex/Tiler Started", arch);
  if (started < 0) [[unlikely]] return Status::Unsupported;
  stream.heap_operation(static_cast<uint32_t>(started), 0, other_slot);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

Status encode_tiling_finish(uint32_t arch, CsBuilder& stream, uint32_t endpoint_slot, uint32_t other_slot) {
  const int64_t completed = cs::cs_enum("CS Heap Operation", "Vertex/Tiler Completed", arch);
  if (completed < 0 || endpoint_slot == other_slot) [[unlikely]] return completed < 0 ? Status::Unsupported : Status::InvalidArgument;
  stream.emit(CsOp::FinishTiling);
  stream.heap_operation(static_cast<uint32_t>(completed), 1u << endpoint_slot, other_slot);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

Status encode_frame_shader_draw(uint32_t arch, const FrameShaderDraw& d, ByteView memory) {
  const desc::Layout* layout = find_layout("Draw", arch);
  if (layout == nullptr) [[unlikely]] return Status::Unsupported;
  if (d.fragment.spd_va == 0 || d.fragment.tsd_va == 0 || (d.blend & 15) == 0 || memory.size() < kDrawRecordBytes) [[unlikely]]
    return Status::InvalidArgument;
  DescriptorWriter w(*layout, arch, memory);
  w.set("Flags 0", d.dcd.flags0)
      .set("Flags 1", d.dcd.flags1)
      .set("Flags 2", d.dcd.flags2)
      .set("Depth/stencil", d.zsd_va)
      .set("Blend count", d.blend & 15)
      .set("Blend", d.blend & ~uint64_t{15});
  if (arch >= 12) {
    w.set("Fragment Resources", d.fragment.srt).set("Fragment Shader", d.fragment.spd_va).set("Thread storage", d.fragment.tsd_va).set("Fragment FAU", d.fragment.fau);
  } else {
    w.set("Minimum Z", 0).set("Maximum Z", 0x3F80'0000u);
    const desc::Layout* env = find_layout("Shader Environment", arch);
    uint8_t bytes[64] = {};
    if (env == nullptr) [[unlikely]] return Status::Unsupported;
    DescriptorWriter s(*env, arch, ByteView(bytes));
    s.set("FAU count", d.fragment.fau >> 56)
        .set("Resources", d.fragment.srt)
        .set("Shader", d.fragment.spd_va)
        .set("Thread storage", d.fragment.tsd_va)
        .set("FAU", d.fragment.fau & ((uint64_t{1} << 56) - 1));
    if (!s.finish()) [[unlikely]] return Status::InvalidArgument;
    w.set_bytes("Shader", ConstByteView(bytes));
  }
  return w.finish() ? Status::Ok : Status::InvalidArgument;
}

}  // namespace hardware::mali_csf
