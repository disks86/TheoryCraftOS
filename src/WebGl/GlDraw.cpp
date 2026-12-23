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

// Drawing for the GL context: vertex fetch and shading, primitive assembly, the per-fragment pipeline (shader, stencil, depth, blending), clears, reads, blits
// and presenting the drawing buffer.
#include "WebGl/GlContext.hpp"
#include "WebGl/GlAssemble.hpp"
#include "WebGl/GlPixels.hpp"
#include "WebGl/GlStages.hpp"

namespace webgl {

namespace {
constexpr uint32_t INVALID_ENUM = 0x500, INVALID_VALUE = 0x501, INVALID_OPERATION = 0x502, INVALID_FRAMEBUFFER_OPERATION = 0x506;

inline float u2f(uint32_t u) { return __builtin_bit_cast(float, u); }
inline uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }
inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline uint8_t to_u8(float v) { return !(v > 0) ? 0 : (v >= 1 ? 255 : static_cast<uint8_t>(v * 255.0f + 0.5f)); }

bool compare_fn(uint32_t func, float a, float b) {   // a func b
  switch (func) {
    case 0x200: return false;
    case 0x201: return a < b;
    case 0x202: return a == b;
    case 0x203: return a <= b;
    case 0x204: return a > b;
    case 0x205: return a != b;
    case 0x206: return a >= b;
    default: return true;
  }
}

bool compare_u(uint32_t func, uint32_t a, uint32_t b) {
  switch (func) {
    case 0x200: return false;
    case 0x201: return a < b;
    case 0x202: return a == b;
    case 0x203: return a <= b;
    case 0x204: return a > b;
    case 0x205: return a != b;
    case 0x206: return a >= b;
    default: return true;
  }
}

uint32_t stencil_apply(uint32_t op, uint32_t cur, uint32_t ref) {
  switch (op) {
    case 0x1E00: return cur;
    case 0x0: return 0;
    case 0x1E01: return ref;
    case 0x1E02: return cur < 255 ? cur + 1 : 255;
    case 0x1E03: return cur > 0 ? cur - 1 : 0;
    case 0x150A: return ~cur & 255;
    case 0x8507: return (cur + 1) & 255;
    case 0x8508: return (cur - 1) & 255;
    default: return cur;
  }
}

uint8_t logic_apply(uint32_t mode, uint8_t s, uint8_t d) {
  switch (mode) {
    case 0x1500: return 0;
    case 0x1501: return s & d;
    case 0x1502: return static_cast<uint8_t>(s & ~d);
    case 0x1503: return s;
    case 0x1504: return static_cast<uint8_t>(~s & d);
    case 0x1505: return d;
    case 0x1506: return s ^ d;
    case 0x1507: return s | d;
    case 0x1508: return static_cast<uint8_t>(~(s | d));
    case 0x1509: return static_cast<uint8_t>(~(s ^ d));
    case 0x150A: return static_cast<uint8_t>(~d);
    case 0x150B: return static_cast<uint8_t>(s | ~d);
    case 0x150C: return static_cast<uint8_t>(~s);
    case 0x150D: return static_cast<uint8_t>(~s | d);
    case 0x150E: return static_cast<uint8_t>(~(s & d));
    default: return 255;
  }
}

float blend_factor(uint32_t f, const float src[4], const float dst[4], const float cc[4], const float src1[4], int comp, bool alpha_channel) {
  switch (f) {
    case 0: return 0;
    case 1: return 1;
    case 0x300: return src[alpha_channel ? 3 : comp];
    case 0x301: return 1 - src[alpha_channel ? 3 : comp];
    case 0x302: return src[3];
    case 0x303: return 1 - src[3];
    case 0x304: return dst[3];
    case 0x305: return 1 - dst[3];
    case 0x306: return dst[alpha_channel ? 3 : comp];
    case 0x307: return 1 - dst[alpha_channel ? 3 : comp];
    case 0x308: return alpha_channel ? 1.0f : (src[3] < 1 - dst[3] ? src[3] : 1 - dst[3]);
    case 0x8001: return cc[alpha_channel ? 3 : comp];
    case 0x8002: return 1 - cc[alpha_channel ? 3 : comp];
    case 0x8003: return cc[3];
    case 0x8004: return 1 - cc[3];
    case 0x88F9: return src1[alpha_channel ? 3 : comp];      // GL_SRC1_COLOR
    case 0x88FA: return 1 - src1[alpha_channel ? 3 : comp];      // GL_ONE_MINUS_SRC1_COLOR
    case 0x8589: return src1[3];      // GL_SRC1_ALPHA
    case 0x88FB: return 1 - src1[3];      // GL_ONE_MINUS_SRC1_ALPHA
    default: return 1;
  }
}

float blend_op(uint32_t eq, float s, float d) {
  switch (eq) {
    case 0x800A: return s - d;
    case 0x800B: return d - s;
    case 0x8007: return s < d ? s : d;
    case 0x8008: return s > d ? s : d;
    default: return s + d;
  }
}

uint32_t read_index(const uint8_t* p, uint32_t type) {
  switch (type) {
    case 0x1401: return p[0];
    case 0x1403: { uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
    default: { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
  }
}

uint32_t attrib_type_size(uint32_t t) {
  switch (t) {
    case 0x1400: case 0x1401: return 1;
    case 0x1402: case 0x1403: case 0x140B: return 2;
    case 0x140A: return 8;
    default: return 4;
  }
}

}  // namespace

// --- Fragment pipeline ------------------------------------------------------------------------------------------------------------------------------------

#ifdef TCOS_TEST_GL_CPU_REFERENCE
struct FragmentPipeline final : gpu::IFragmentSink {
  GlContext& c;
  ProgramObj& p;
  GlContext::Target& t;
  shader::Machine& fm;
  const shader::Module& mod;
  bool late;                 // the fragment shader decides coverage or depth
  bool deriv;
  int32_t fc_slot = -1, ff_slot = -1, pc_slot = -1, fd_slot = -1;
  shader::DerivativeLog logx, logy;
  QueryObj* occlusion = nullptr;
  uint64_t samples = 0;
  int32_t alpha_slot = -1;
  // gl_PrimitiveID without a geometry stage: the number of primitives drawn so far in this instance (divided by DesktopState::primitive_id_divisor, for
  // quads drawn as two triangles), or the patch number when a tessellation stage made the primitive. Written into the initial private region.
  int32_t prim_slot = -1;
  uint32_t prim_count = 0;
  bool prim_fixed = false;

  FragmentPipeline(GlContext& ctx, ProgramObj& prog, GlContext::Target& target, shader::Machine& m, bool derivs)
      : c(ctx), p(prog), t(target), fm(m), mod(m.module()), late(false), deriv(derivs), logx(ctx.a_), logy(ctx.a_), initial(ctx.a_) {
    late = mod.uses_discard || mod.writes_frag_depth || c.desktop.alpha_test;
    alpha_slot = -1;
    if (c.desktop.alpha_test) for (const ProgramObj::Output& o : p.outputs) if (o.location == 0 && o.type.rows == 4 && o.type.base == shader::Base::Float) alpha_slot = static_cast<int32_t>(o.slot) + 3;
    const int32_t a = mod.find_builtin_global(shader::kBvFragCoord), b = mod.find_builtin_global(shader::kBvFrontFacing), d = mod.find_builtin_global(shader::kBvPointCoord),
                  e = mod.find_builtin_global(shader::kBvFragDepth);
    fc_slot = a >= 0 ? static_cast<int32_t>(mod.globals[static_cast<uint64_t>(a)]->slot) : -1;
    ff_slot = b >= 0 ? static_cast<int32_t>(mod.globals[static_cast<uint64_t>(b)]->slot) : -1;
    pc_slot = d >= 0 ? static_cast<int32_t>(mod.globals[static_cast<uint64_t>(d)]->slot) : -1;
    fd_slot = e >= 0 ? static_cast<int32_t>(mod.globals[static_cast<uint64_t>(e)]->slot) : -1;
    const int32_t pid = c.desktop.active && !p.extra[kStageGeometry] ? mod.find_global("gl_PrimitiveID") : -1;
    if (pid >= 0 && mod.globals[static_cast<uint64_t>(pid)]->referenced) prim_slot = static_cast<int32_t>(mod.globals[static_cast<uint64_t>(pid)]->slot);
  }

  void set_primitive_id(uint32_t id) {
    if (prim_slot >= 0 && static_cast<uint64_t>(prim_slot) < initial.count()) initial[static_cast<uint64_t>(prim_slot)] = id;
  }
  // Each primitive the rasterizer gets (or a feedback sink) calls this once, before its fragments.
  void next_primitive() {
    if (prim_slot < 0 || prim_fixed) return;
    const uint32_t d = c.desktop.primitive_id_divisor;
    set_primitive_id(d ? prim_count / d : 0);
    ++prim_count;
  }
  void reset_primitives() { prim_count = 0; prim_fixed = false; }
  // A layered framebuffer: the images of the layer the primitive goes to (the geometry stage's gl_Layer; past the last layer, the last).
  void set_layer(int32_t layer) {
    if (!t.layered) return;
    const uint32_t l = layer < 0 ? 0 : (static_cast<uint32_t>(layer) >= t.layers ? t.layers - 1 : static_cast<uint32_t>(layer));
    if (l != t.current_layer) c.resolve_target(t.fb, true, &t, l);
  }
  void patch_primitive(uint32_t id) { prim_fixed = true; set_primitive_id(id); }

  // The private region as the initializers of the shader's globals leave it (const globals, `float x = 2.0;` at file scope), restored before each fragment.
  List<uint32_t> initial;
  bool take_initial() {
    fm.reset_privates();
    initial.clear();
    if (!initial.reserve(mod.private_slots)) return false;
    const uint32_t* pr = fm.private_region();
    for (uint32_t i = 0; i < mod.private_slots; ++i) initial.push_back(pr[i]);
    return true;
  }
  void zero_privates() {
    uint32_t* pr = fm.private_region();
    for (uint32_t i = 0; i < mod.private_slots; ++i) pr[i] = initial[i];
  }

  // Runs the shader for pixel (px, py) with the varyings of the fragment as they are there. Returns false if discarded or failed.
  shader::Machine::Status run_at(const gpu::Fragment& f, int32_t px, int32_t py, bool same) {
    uint32_t* pr = fm.private_region();
    zero_privates();
    float tmp[gpu::kMaxVarying];
    if (same) {
      for (uint32_t i = 0; i < p.nvar; ++i) tmp[i] = f.varyings[i];
    } else {
      f.varyings_at(px, py, tmp, p.nvar);
    }
    for (const VaryingLink& l : p.links)
      for (uint32_t k = 0; k < l.count; ++k) pr[l.fs_slot + k] = f2u(tmp[l.var_offset + k]);
    if (fc_slot >= 0) {
      pr[fc_slot] = f2u((static_cast<float>(px) + 0.5f) / static_cast<float>(t.ss));
      pr[fc_slot + 1] = f2u((static_cast<float>(py) + 0.5f) / static_cast<float>(t.ss));
      pr[fc_slot + 2] = f2u(f.z);
      pr[fc_slot + 3] = f2u(f.coord[3]);
    }
    if (ff_slot >= 0) pr[ff_slot] = f.front ? 1 : 0;
    if (pc_slot >= 0) { pr[pc_slot] = f2u(f.point_coord[0]); pr[pc_slot + 1] = f2u(f.point_coord[1]); }
    return fm.start(mod.main_function, ArrayView<const uint32_t* const>());
  }

  bool shade(const gpu::Fragment& f) {
    using S = shader::Machine::Status;
    if (deriv) {
      logx.clear();
      logy.clear();
      fm.set_derivative_record(&logx);
      if (run_at(f, f.x + 1, f.y, false) == S::Failed) { fm.set_derivative_record(nullptr); return false; }
      fm.set_derivative_record(&logy);
      if (run_at(f, f.x, f.y + 1, false) == S::Failed) { fm.set_derivative_record(nullptr); return false; }
      fm.set_derivative_replay(&logx, &logy);
      const S s = run_at(f, f.x, f.y, true);
      fm.set_derivative_record(nullptr);
      return s == S::Done;
    }
    return run_at(f, f.x, f.y, true) == S::Done;
  }

  bool stencil_pass(Image* ds, uint32_t x, uint32_t y, uint32_t layer, bool front, bool depth_pass, bool depth_known, bool* sfail_out) {
    (void)depth_known;
    const int idx = front ? 0 : 1;
    uint32_t raw[4];
    read_texel(*ds, x, y, layer, raw);
    const uint32_t cur = raw[1] & 255;
    const uint32_t ref = static_cast<uint32_t>(c.sref_[idx]) & 255;
    const uint32_t mask = c.smask_[idx] & 255;
    const bool pass = compare_u(c.sfunc_[idx], ref & mask, cur & mask);
    uint32_t op = pass ? (depth_pass ? c.sdppass_[idx] : c.sdpfail_[idx]) : c.sfail_[idx];
    const uint32_t nv = stencil_apply(op, cur, ref);
    const uint32_t wm = c.swmask_[idx] & 255;
    raw[1] = (cur & ~wm) | (nv & wm);
    write_texel(*ds, x, y, layer, raw);
    *sfail_out = !pass;
    return pass;
  }

  void fragment(const gpu::Fragment& f) override {
    const uint32_t x = static_cast<uint32_t>(f.x), y = static_cast<uint32_t>(f.y);
    if (x >= t.w || y >= t.h) return;
    const DesktopState& ds = c.desktop;
    if (ds.active) {
      if (ds.polygon_stipple && !f.is_point && !f.is_line && !((ds.polygon_pattern[(y / t.ss) & 31] >> ((x / t.ss) & 31)) & 1)) return;
      if (ds.line_stipple && f.is_line && !((ds.stipple_pattern >> ((static_cast<uint32_t>(f.line_pos) / (ds.stipple_factor ? ds.stipple_factor : 1)) & 15)) & 1)) return;
      if (ds.clip_mask && ds.clip_varying >= 0) {
        if (ds.clip_indexed) {      // (a program: plane i's distance is varying clip_varying + i)
          for (uint32_t i = 0; i < 8; ++i)
            if ((ds.clip_mask >> i) & 1 && static_cast<uint32_t>(ds.clip_varying) + i < gpu::kMaxVarying && f.varyings[ds.clip_varying + static_cast<int32_t>(i)] < 0) return;
        } else {
          int32_t at = ds.clip_varying;
          for (uint32_t m = ds.clip_mask; m; m &= m - 1, ++at) if (f.varyings[at] < 0) return;
        }
      }
    }
    const bool has_depth = t.depth && c.depth_test_ && (t.depth->info->store == Store::Depth || t.depth->info->store == Store::DepthStencil);
    const bool has_stencil = t.stencil && c.stencil_test_ && t.stencil->info->store == Store::DepthStencil;
    float z = f.z;
    // early tests
    if (!late) {
      if (has_stencil) {
        // the stencil test needs the depth result: do both now
      }
      if (!ds_test(f, x, y, z, has_depth, has_stencil, /*write=*/true, nullptr)) return;
    }
    if (!shade(f)) {
      // discarded (or failed): the stencil/depth state was not touched in the late case
      if (late && has_stencil) {   // a discarded fragment performs no stencil operations
      }
      return;
    }
    if (alpha_slot >= 0 && !compare_fn(c.desktop.alpha_func, clamp01(u2f(fm.private_region()[alpha_slot])), c.desktop.alpha_ref)) return;
    if (late) {
      if (fd_slot >= 0 && mod.writes_frag_depth) z = clamp01(u2f(fm.private_region()[fd_slot]));
      if (!ds_test(f, x, y, z, has_depth, has_stencil, true, nullptr)) return;
    }
    if (c.rasterizer_discard_) return;
    ++samples;
    write_colors(f, x, y);
  }

  // Stencil and depth tests; performs the buffer updates. False if the fragment is rejected.
  bool ds_test(const gpu::Fragment& f, uint32_t x, uint32_t y, float z, bool has_depth, bool has_stencil, bool write, bool*) {
    (void)write;
    const uint32_t layer = t.depth_layer;
    bool dpass = true;
    if (has_depth) {
      uint32_t raw[4];
      read_texel(*t.depth, x, y, layer, raw);
      dpass = compare_fn(c.dfunc_, z, u2f(raw[0]));
    }
    if (has_stencil) {
      bool sfail = false;
      const bool spass = stencil_pass(t.stencil, x, y, layer, f.front, dpass, true, &sfail);
      if (!spass) return false;
    }
    if (!dpass) return false;
    if (has_depth && c.dmask_) {
      uint32_t raw[4];
      read_texel(*t.depth, x, y, layer, raw);
      raw[0] = f2u(z);
      write_texel(*t.depth, x, y, layer, raw);
    }
    return true;
  }

  void write_colors(const gpu::Fragment& f, uint32_t x, uint32_t y) {
    const uint32_t* pr = fm.private_region();
    for (const ProgramObj::Output& o : p.outputs) {
      if (o.index != 0) continue;      // index 1 is only the second blending source
      for (uint32_t bi = 0; bi < kMaxDrawBuffers; ++bi) {
        if (!t.color[bi]) continue;
        const bool target_for_output = p.frag_writes_all ? true : (static_cast<uint32_t>(o.location) == bi || (bi == 1 && t.is_default && o.location == 0));
        if (!target_for_output) continue;
        Image& img = *t.color[bi];
        const uint32_t layer = t.layer[bi];
        const FormatInfo* fi = img.info;
        const DesktopState& ds = c.desktop;
        bool cmask[4] = {c.cmask_[0], c.cmask_[1], c.cmask_[2], c.cmask_[3]};
        if (ds.per_buffer_masks) for (int k = 0; k < 4; ++k) cmask[k] = (ds.color_mask[bi] >> k) & 1;
        const bool blend_on = ds.per_buffer_blend ? ds.blend[bi].enabled : c.blend_;
        const uint32_t sr = ds.per_buffer_blend ? ds.blend[bi].sr : c.blend_sr_, dr = ds.per_buffer_blend ? ds.blend[bi].dr : c.blend_dr_, sa = ds.per_buffer_blend ? ds.blend[bi].sa : c.blend_sa_,
                       da = ds.per_buffer_blend ? ds.blend[bi].da : c.blend_da_, eq_rgb = ds.per_buffer_blend ? ds.blend[bi].eq_rgb : c.blend_eq_rgb_, eq_a = ds.per_buffer_blend ? ds.blend[bi].eq_a : c.blend_eq_a_;
        // the shader's vec4 for this output
        uint32_t lanes[4] = {0, 0, 0, f2u(1.0f)};
        const uint32_t comps = o.type.rows;
        for (uint32_t k = 0; k < 4; ++k) lanes[k] = k < comps ? pr[o.slot + k] : (k == 3 ? (o.type.base == shader::Base::Float ? f2u(1.0f) : 1u) : 0u);
        if (fi->store == Store::I32x4 || fi->store == Store::U32x4) {
          uint32_t cur[4];
          read_texel(img, x, y, layer, cur);
          for (int k = 0; k < 4; ++k) if (cmask[k]) cur[k] = o.type.base == shader::Base::Float ? static_cast<uint32_t>(static_cast<int32_t>(u2f(lanes[k]))) : lanes[k];
          write_texel(img, x, y, layer, cur);
        } else {
          float src[4];
          for (int k = 0; k < 4; ++k) src[k] = o.type.base == shader::Base::Float ? u2f(lanes[k]) : static_cast<float>(static_cast<int32_t>(lanes[k]));
          uint32_t raw[4];
          read_texel(img, x, y, layer, raw);
          float dst[4];
          if (fi->store == Store::U8x4) {
            for (int k = 0; k < 4; ++k) {
              dst[k] = raw[k] / 255.0f;
              if (fi->srgb && k < 3) dst[k] = srgb_to_linear(dst[k]);
            }
          } else {
            for (int k = 0; k < 4; ++k) dst[k] = u2f(raw[k]);
          }
          // The second source of dual-source blending (the output bound with index 1 to this draw buffer).
          float src1[4] = {0, 0, 0, 1};
          for (const ProgramObj::Output& o1 : p.outputs) {
            if (o1.index != 1 || o1.location != o.location) continue;
            const uint32_t n = o1.type.rows;
            for (uint32_t k = 0; k < 4; ++k) {
              const uint32_t lane = k < n ? pr[o1.slot + k] : (k == 3 ? (o1.type.base == shader::Base::Float ? f2u(1.0f) : 1u) : 0u);
              src1[k] = o1.type.base == shader::Base::Float ? u2f(lane) : static_cast<float>(static_cast<int32_t>(lane));
            }
            break;
          }
          float res[4] = {src[0], src[1], src[2], src[3]};
          if (blend_on && !ds.logic_op) {
            if (fi->store == Store::U8x4) for (int k = 0; k < 4; ++k) { src[k] = clamp01(src[k]); src1[k] = clamp01(src1[k]); }
            float out[4];
            for (int k = 0; k < 3; ++k) {
              const float sf = blend_factor(sr, src, dst, c.blend_color_, src1, k, false), df = blend_factor(dr, src, dst, c.blend_color_, src1, k, false);
              out[k] = eq_rgb == 0x8007 ? (src[k] < dst[k] ? src[k] : dst[k]) : eq_rgb == 0x8008 ? (src[k] > dst[k] ? src[k] : dst[k]) : blend_op(eq_rgb, src[k] * sf, dst[k] * df);
            }
            const float sfa = blend_factor(sa, src, dst, c.blend_color_, src1, 3, true), dfa = blend_factor(da, src, dst, c.blend_color_, src1, 3, true);
            out[3] = eq_a == 0x8007 ? (src[3] < dst[3] ? src[3] : dst[3]) : eq_a == 0x8008 ? (src[3] > dst[3] ? src[3] : dst[3]) : blend_op(eq_a, src[3] * sfa, dst[3] * dfa);
            for (int k = 0; k < 4; ++k) res[k] = out[k];
          }
          if (fi->store == Store::U8x4) {
            uint8_t q[4];
            for (int k = 0; k < 4; ++k) {
              float v = res[k];
              if (fi->srgb && k < 3) v = linear_to_srgb(v);
              q[k] = to_u8(v);
              if (ds.logic_op) q[k] = logic_apply(ds.logic_mode, q[k], static_cast<uint8_t>(raw[k]));
              if (!cmask[k]) q[k] = static_cast<uint8_t>(raw[k]);
            }
            // formats without alpha keep alpha at 1
            if (fi->base == 0x1907 || fi->base == 0x8227 || fi->base == 0x1903) q[3] = 255;
            if (!c.attrs_.alpha && t.is_default) q[3] = 255;
            uint32_t w4[4] = {q[0], q[1], q[2], q[3]};
            write_texel(img, x, y, layer, w4);
          } else {
            uint32_t w4[4];
            for (int k = 0; k < 4; ++k) w4[k] = cmask[k] ? f2u(res[k]) : raw[k];
            write_texel(img, x, y, layer, w4);
          }
        }
        if (t.is_default && bi == 0) c.mark_dirty(static_cast<int32_t>(x), static_cast<int32_t>(y));
      }
    }
    (void)f;
  }
};
#else
// Production has no CPU rasterizer. Selection and feedback still run the vertex stage on the CPU and hand primitives to their sink.
struct FragmentPipeline {
  GlContext& c;
  ProgramObj& p;
  GlContext::Target& t;
  QueryObj* occlusion = nullptr;
  uint64_t samples = 0;
  FragmentPipeline(GlContext& ctx, ProgramObj& prog, GlContext::Target& target, shader::Machine& m, bool derivs) : c(ctx), p(prog), t(target) {
    (void)m;
    (void)derivs;
  }
  void reset_primitives() {}
  void next_primitive() {}
  void set_layer(int32_t) {}
  void patch_primitive(uint32_t) {}
  bool take_initial() { return true; }
};
#endif

void GlContext::mark_dirty(int32_t x, int32_t y) { dirty_.add(x, y); }

// --- Vertex processing ---------------------------------------------------------------------------------------------------------------------------------

namespace {
// Reads component k of an attribute element as a float lane (normalised or converted) or raw integer.
void read_attrib(const VertexAttrib& at, const uint8_t* base, uint32_t comps, bool want_int, uint32_t out[4]) {
  const uint32_t ts = attrib_type_size(at.type);
  for (uint32_t i = 0; i < 4; ++i) out[i] = want_int ? (i == 3 ? 1u : 0u) : (i == 3 ? f2u(1.0f) : 0u);
  if (at.type == 0x8368 || at.type == 0x8D9F) {   // 2_10_10_10 packed
    uint32_t v;
    __builtin_memcpy(&v, base, 4);
    int32_t c[4];
    if (at.type == 0x8368) { c[0] = v & 1023; c[1] = (v >> 10) & 1023; c[2] = (v >> 20) & 1023; c[3] = v >> 30; }
    else {
      auto sx = [](uint32_t b, int bits) { return static_cast<int32_t>(b << (32 - bits)) >> (32 - bits); };
      c[0] = sx(v & 1023, 10); c[1] = sx((v >> 10) & 1023, 10); c[2] = sx((v >> 20) & 1023, 10); c[3] = sx(v >> 30, 2);
    }
    for (int i = 0; i < 4; ++i) {
      if (want_int) out[i] = static_cast<uint32_t>(c[i]);
      else if (at.normalized) {
        float f;
        if (at.type == 0x8368) f = c[i] / (i == 3 ? 3.0f : 1023.0f);
        else {
          f = c[i] / (i == 3 ? 1.0f : 511.0f);
          if (f < -1.0f) f = -1.0f;
          else if (f > 1.0f) f = 1.0f;
        }
        out[i] = f2u(f);
      }
      else out[i] = f2u(static_cast<float>(c[i]));
    }
    return;
  }
  for (uint32_t i = 0; i < comps && i < 4; ++i) {
    const uint8_t* p = base + i * ts;
    float f = 0;
    int64_t iv = 0;
    switch (at.type) {
      case 0x1400: iv = static_cast<int8_t>(p[0]); f = at.normalized ? (iv < -127 ? -1.0f : iv / 127.0f) : static_cast<float>(iv); break;
      case 0x1401: iv = p[0]; f = at.normalized ? iv / 255.0f : static_cast<float>(iv); break;
      case 0x1402: { int16_t v; __builtin_memcpy(&v, p, 2); iv = v; f = at.normalized ? (v < -32767 ? -1.0f : v / 32767.0f) : static_cast<float>(v); break; }
      case 0x1403: { uint16_t v; __builtin_memcpy(&v, p, 2); iv = v; f = at.normalized ? v / 65535.0f : static_cast<float>(v); break; }
      case 0x1404: { int32_t v; __builtin_memcpy(&v, p, 4); iv = v; f = at.normalized ? static_cast<float>(v / 2147483647.0) : static_cast<float>(v); break; }
      case 0x1405: { uint32_t v; __builtin_memcpy(&v, p, 4); iv = v; f = at.normalized ? static_cast<float>(v / 4294967295.0) : static_cast<float>(v); break; }
      case 0x140B: { uint16_t v; __builtin_memcpy(&v, p, 2); f = shader::half_to_float(v); iv = static_cast<int64_t>(f); break; }
      case 0x140A: { double v; __builtin_memcpy(&v, p, 8); f = static_cast<float>(v); iv = static_cast<int64_t>(v); break; }
      case 0x140C: { int32_t v; __builtin_memcpy(&v, p, 4); f = static_cast<float>(v) / 65536.0f; iv = v >> 16; break; }
      default: __builtin_memcpy(&f, p, 4); iv = static_cast<int64_t>(f); break;
    }
    out[i] = want_int ? static_cast<uint32_t>(iv) : f2u(f);
  }
  if (at.bgra) { const uint32_t t = out[0]; out[0] = out[2]; out[2] = t; }
}
}  // namespace

GlContext::IndexRange GlContext::index_range(const Buffer& buffer, uint64_t offset, uint32_t count, uint32_t type, bool restarts, uint32_t restart) {
  uint64_t h = buffer.stamp * 0x9E3779B97F4A7C15ull;
  h = (h ^ offset) * 0xFF51AFD7ED558CCDull;
  h = (h ^ (uint64_t{count} << 32 | type)) * 0xC2B2AE3D27D4EB4Full;
  h = (h ^ (uint64_t{restart} << 1 | uint64_t{restarts})) * 0x9FB21C651E98DF25ull;
  if (index_ranges_.count() == 0 && index_ranges_.reserve(kIndexRanges)) {
    for (uint32_t i = 0; i < kIndexRanges; ++i) (void)index_ranges_.push_back(IndexRangeEntry());      // (room was made: these cannot fail)
  }
  IndexRangeEntry* place = nullptr;
  if (index_ranges_.count() == kIndexRanges) {
    const uint64_t at = (h >> 40) % kIndexRanges;
    IndexRangeEntry* pair[2] = {&index_ranges_[at], &index_ranges_[at ^ 1]};
    ++index_range_clock_;
    for (IndexRangeEntry* e : pair) {
      if (e->stamp == buffer.stamp && e->offset == offset && e->count == count && e->type == type && e->restarts == restarts && (!restarts || e->restart == restart)) {
        e->used = index_range_clock_;
        return e->range;
      }
    }
    // (the one of the two asked for longer ago goes: an unsigned difference, so the clock may wrap)
    place = index_range_clock_ - pair[0]->used >= index_range_clock_ - pair[1]->used ? pair[0] : pair[1];
  }
  IndexRange r;
  const uint32_t size = type == 0x1401 ? 1u : (type == 0x1403 ? 2u : 4u);
  ConstByteView bytes;
  if (!buffer.data.view().try_subview(offset, uint64_t{count} * size, &bytes)) return r;
  ++index_scans_;
  const auto take = [&](uint32_t v) {
    if (restarts && v == restart) return;
    if (v < r.lowest) r.lowest = v;
    if (v > r.highest) r.highest = v;
    r.any = true;
  };
  if (size == 1) {
    for (const uint8_t v : bytes) take(v);
  } else if (size == 2) {
    for (uint64_t i = 0; i < bytes.size(); i += 2) take(uint32_t{bytes[i]} | uint32_t{bytes[i + 1]} << 8);
  } else {
    for (uint64_t i = 0; i < bytes.size(); i += 4) take(uint32_t{bytes[i]} | uint32_t{bytes[i + 1]} << 8 | uint32_t{bytes[i + 2]} << 16 | uint32_t{bytes[i + 3]} << 24);
  }
  if (place) {      // (no table - no memory for it -: every question reads the indices)
    place->stamp = buffer.stamp;
    place->offset = offset;
    place->count = count;
    place->type = type;
    place->restarts = restarts;
    place->restart = restart;
    place->used = index_range_clock_;
    place->range = r;
  }
  return r;
}

uint32_t GlContext::fetch_index(const uint8_t* idx, uint32_t type, uint32_t i) const {
  const uint32_t sz = type == 0x1401 ? 1 : (type == 0x1403 ? 2 : 4);
  return read_index(idx + uint64_t{i} * sz, type);
}

// Whether a triangle faces the viewer, as the polygon modes and two-sided colour decide it (window-space winding against glFrontFace).
static bool triangle_front(const gpu::RasterState& rs, const gpu::RVertex& a, const gpu::RVertex& b, const gpu::RVertex& c) {
  const float iwa = a.pos[3] != 0 ? 1 / a.pos[3] : 0, iwb = b.pos[3] != 0 ? 1 / b.pos[3] : 0, iwc = c.pos[3] != 0 ? 1 / c.pos[3] : 0;
  const float ax = a.pos[0] * iwa * rs.vp_w, ay = a.pos[1] * iwa * rs.vp_h, bx = b.pos[0] * iwb * rs.vp_w, by = b.pos[1] * iwb * rs.vp_h, cx = c.pos[0] * iwc * rs.vp_w, cy = c.pos[1] * iwc * rs.vp_h;
  const float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
  return rs.front_ccw ? area > 0 : area < 0;
}

template <class RunVertex, class ShadeVertex, class EmitTriangle, class EmitLine, class Pipe>
bool GlContext::draw_through_stages(ProgramObj& p, uint32_t mode, int32_t count, int32_t instances, int32_t first, const uint8_t* idx, uint32_t index_type, bool indexed,
                                    bool restart_ok, uint32_t restart_val, RunVertex& run_vertex, ShadeVertex& shade_vertex, EmitTriangle& emit_triangle, EmitLine& emit_line,
                                    gpu::RasterState& rs, Pipe& pipe, TfRecorder& tf) {
  gpu::IPrimitiveSink* const sink = desktop.primitive_sink;
  // Which input primitives the program takes: patches for tessellation; the geometry stage's input primitive; the evaluation stage's output must be that too.
  const ExtraStage* gs = p.extra[kStageGeometry].get();
  const ExtraStage* tes = p.extra[kStageTessEval].get();
  if (tes ? mode != 0xE : mode == 0xE) { set_error(INVALID_OPERATION); return false; }
  if (gs) {
    const uint32_t in = gs->module->gs_input;
    uint32_t feeds;
    if (tes) feeds = tes->module->tes_point_mode ? 0 : (tes->module->tes_mode == 0x8E7A ? 1 : 4);
    else feeds = mode == 0 ? 0 : (mode <= 3 ? 1 : (mode <= 6 ? 4 : (mode <= 0xB ? 0xA : 0xC)));
    if (feeds != in) { set_error(INVALID_OPERATION); return false; }
  }
  struct Out final : IPrimitiveOut {
    gpu::IPrimitiveSink* sink;
    gpu::RasterState& rs;
    Pipe& pipe;
    EmitTriangle& tri;
    EmitLine& ln;
    TfRecorder& tf;
    Out(gpu::IPrimitiveSink* s, gpu::RasterState& r, Pipe& pp, EmitTriangle& t, EmitLine& l, TfRecorder& f) : sink(s), rs(r), pipe(pp), tri(t), ln(l), tf(f) {}
    void point(const gpu::RVertex& a) override {
      tf.primitive();
      pipe.next_primitive();
      pipe.set_layer(a.layer);
      if (sink) sink->point(a);
#ifdef TCOS_TEST_GL_CPU_REFERENCE
      else gpu::draw_point(rs, a, pipe);
#else
      else (void)rs;
#endif
    }
    void line(const gpu::RVertex& a, const gpu::RVertex& b, bool first_of_strip) override { ln(a, b, first_of_strip); }
    void triangle(const gpu::RVertex& a, const gpu::RVertex& b, const gpu::RVertex& c) override { tri(a, b, c); }
  } out(sink, rs, pipe, emit_triangle, emit_line, tf);
  StagePipeline stages(a_, p, desktop, this, out, tf);
  if (p.has_extra() && !stages.begin()) { set_error(0x505); return false; }
  const uint32_t slots = p.vs_record_slots;
  List<uint32_t> records(a_);
  if (!records.reserve(uint64_t{slots ? slots : 1} * 32)) [[unlikely]] { set_error(0x505); return false; }
  for (uint32_t i = 0; i < (slots ? slots : 1) * 32; ++i) records.push_back(0);
  bool ok = true;
  for (int32_t inst = 0; inst < instances && ok; ++inst) {
    auto vertex = [&](int32_t i) -> int64_t {
      if (!indexed) return first + i;
      const uint32_t v = fetch_index(idx, index_type, static_cast<uint32_t>(i));
      if (restart_ok && v == restart_val) return -1;
      const int64_t rebased = static_cast<int64_t>(v) + desktop.base_vertex;
      return rebased < 0 ? 0 : rebased;
    };
    uint32_t primitive_id = 0;
    pipe.reset_primitives();
    auto primitive = [&](const int32_t* pos, uint32_t n) {
      if (!ok) return;
      if (!p.has_extra()) {      // adjacency without a geometry stage: the primitive inside
        gpu::RVertex a, b, c;
        const bool lines = mode == 0xA || mode == 0xB;
        const int32_t i0 = pos[1], i1 = lines ? pos[2] : pos[2], i2 = pos[4];
        const int32_t first_pos = lines ? pos[1] : pos[0];
        if (lines) {
          ok = shade_vertex(static_cast<uint32_t>(vertex(i0)), static_cast<uint32_t>(vertex(i0)), static_cast<uint32_t>(inst), &a) &&
               shade_vertex(static_cast<uint32_t>(vertex(i1)), static_cast<uint32_t>(vertex(i1)), static_cast<uint32_t>(inst), &b);
          if (ok) emit_line(a, b, true);
        } else {
          ok = shade_vertex(static_cast<uint32_t>(vertex(first_pos)), static_cast<uint32_t>(vertex(first_pos)), static_cast<uint32_t>(inst), &a) &&
               shade_vertex(static_cast<uint32_t>(vertex(pos[2])), static_cast<uint32_t>(vertex(pos[2])), static_cast<uint32_t>(inst), &b) &&
               shade_vertex(static_cast<uint32_t>(vertex(i2)), static_cast<uint32_t>(vertex(i2)), static_cast<uint32_t>(inst), &c);
          if (ok) emit_triangle(a, b, c);
        }
        return;
      }
      // the vertex stage's records of the primitive's vertices
      const uint32_t* recs[32];
      for (uint32_t k = 0; k < n && k < 32; ++k) {
        const uint32_t ix = static_cast<uint32_t>(vertex(pos[k]));
        bool edge;
        if (!run_vertex(ix, ix, static_cast<uint32_t>(inst), &edge)) { ok = false; return; }
        uint32_t* rec = records.view().data() + uint64_t{k} * slots;
        const ArrayView<const uint32_t> src(p.vsm ? p.vmach->private_region() : nullptr, p.vsm->private_slots);
        for (const StageCopy& r : p.vs_record)
          for (uint32_t s = 0; s < r.count; ++s)
            if (r.src + s < src.size() && r.dst + s < slots) rec[r.dst + s] = src[r.src + s];
        recs[k] = rec;
      }
      if (tes) pipe.patch_primitive(primitive_id);      // (a tessellation stage's primitives: the patch's number)
      if (!stages.primitive(ArrayView<const uint32_t* const>(recs, n < 32 ? n : 32), primitive_id++)) ok = false;
    };
    assemble_primitives(mode, count, desktop.patch_vertices, vertex, primitive);
  }
  if (!ok) set_error(INVALID_OPERATION);
  return ok;
}

bool GlContext::run_draw(uint32_t mode, int32_t first, int32_t count, uint32_t index_type, uint64_t index_offset, int32_t instances, bool indexed) {
  using shader::Machine;
  if (lost_) return false;
  // (adjacency and patches: desktop GL)
  if (mode > 6 && !(desktop.active && mode >= 0xA && mode <= 0xE)) { set_error(INVALID_ENUM); return false; }
  if (count < 0 || instances < 0 || first < 0) { set_error(INVALID_VALUE); return false; }
  ProgramObj* p = program_at(program_);
  if (!p || !p->linked) { set_error(INVALID_OPERATION); return false; }
  if (count == 0 || instances == 0) return true;
  uint32_t status;
  if (!framebuffer_complete(draw_fb_, &status)) { set_error(INVALID_FRAMEBUFFER_OPERATION); return false; }
  Target target;
  resolve_target(draw_fb_, true, &target, 0, false);
  if (!target.ok) { set_error(INVALID_FRAMEBUFFER_OPERATION); return false; }
  if (draw_fb_ != 0) {
    bool any = false;
    for (auto* im : target.color) any = any || im;
    (void)any;
  }
  Vao* vao = current_vao_ptr();

  // indices
  const uint8_t* idx = nullptr;
  uint32_t max_index = 0;
  if (indexed) {
    if (index_type != 0x1401 && index_type != 0x1403 && !(index_type == 0x1405)) { set_error(INVALID_ENUM); return false; }
    const Buffer* eb = buffer_at(vao->element_buffer);
    if (!eb) { set_error(INVALID_OPERATION); return false; }
    const uint32_t sz = index_type == 0x1401 ? 1 : (index_type == 0x1403 ? 2 : 4);
    if (index_offset % sz) { set_error(INVALID_OPERATION); return false; }
    if (index_offset > eb->data.size() || uint64_t{static_cast<uint32_t>(count)} * sz > eb->data.size() - index_offset) [[unlikely]] { set_error(INVALID_OPERATION); return false; }
    idx = eb->data.view().data() + index_offset;
    const uint32_t fixed_restart = index_type == 0x1401 ? 0xFF : (index_type == 0x1403 ? 0xFFFF : 0xFFFFFFFFu);
    const bool restarts = !desktop.active || desktop.primitive_restart || desktop.primitive_restart_fixed;
    const uint32_t restart = !desktop.active || desktop.primitive_restart_fixed ? fixed_restart : desktop.restart_index;
    max_index = index_range(*eb, index_offset, static_cast<uint32_t>(count), index_type, restarts, restart).highest;      // (0 when there is none)
    if (desktop.base_vertex < 0 && max_index < static_cast<uint32_t>(-desktop.base_vertex)) max_index = 0;
    else max_index = static_cast<uint32_t>(static_cast<int64_t>(max_index) + desktop.base_vertex);
  } else {
    max_index = static_cast<uint32_t>(first + count - 1);
  }

  // machines
  if (!p->vmach) p->vmach = UniquePointer<Machine>::make(a_, *p->vsm, a_);
  if (!p->fmach) p->fmach = UniquePointer<Machine>::make(a_, *p->fsm, a_);
  if (!p->vmach || !p->vmach->valid() || !p->fmach || !p->fmach->valid()) { set_error(0x505); return false; }
  Machine& vm = *p->vmach;
  Machine& fm = *p->fmach;
  vm.set_shared(p->vs_shared.view().data());
  fm.set_shared(p->fs_shared.view().data());
  fm.set_texture_host(this);
  vm.set_texture_host(this);
  load_uniform_blocks(p);
  const shader::Module& vmod = *p->vsm;
  const shader::Module& fmod = *p->fsm;

  // check the attribute buffers reach far enough
  for (const auto& ai : p->attribs) {
    const uint32_t width = ai->type.cols > 1 ? ai->type.cols : 1;
    for (uint32_t col = 0; col < width; ++col) {
      const VertexAttrib& at = vao->attribs[ai->location + col];
      if (!at.enabled) continue;
      const Buffer* b = buffer_at(at.buffer);
      if (!b) { set_error(INVALID_OPERATION); return false; }
      const uint32_t esize = attrib_type_size(at.type) * at.size;
      const uint32_t stride = at.stride ? at.stride : esize;
      const uint64_t last = at.divisor ? (static_cast<uint64_t>(instances) - 1) / at.divisor + desktop.base_instance : max_index;
      if (at.offset + last * stride + (at.type == 0x8368 || at.type == 0x8D9F ? 4 : esize) > b->data.size()) [[unlikely]] { set_error(INVALID_OPERATION); return false; }
    }
  }

  // Conditional rendering that runs on the device leaves the draw to the stream predicate (Dxgkrnl evaluates the query result). Without one
  // (the CPU, or a query whose samples came from CPU draws) the result is evaluated here and a false condition discards the draw.
  if (conditional_render_active() && !conditional_on_device_ && conditional_discard()) return true;
  // The 3D hardware takes the draw. With an accelerator installed a refusal is final: the accelerator moves the context to the CPU-renderer
  // adapter (DxgAccelerator::ensure_fallback) and tries again; there is no per-draw CPU rasterizer fallback any more. Selection and transform
  // feedback still run the stage machines on the CPU, and the host tests keep the CPU path as their reference (TCOS_TEST_GL_CPU_REFERENCE).
#ifdef TCOS_TEST_GL_CPU_REFERENCE
  bool cpu_draw = false;
  if (!desktop.primitive_sink && (mode <= 6 || p->has_extra())) {
    if (hw_draw(*p, target, mode, first, count, index_type, idx, indexed, instances)) return true;
    if (conditional_render_active() && conditional_discard()) return true;
    cpu_draw = true;      // (the host tests compare against the CPU reference)
    if (!cpu_draw) {
      set_error(INVALID_OPERATION);
      return false;
    }
    hw_textures_changed();      // (the CPU draws: into images that may be textures)
    if (target.is_default) hw_cpu_write("a draw into the default framebuffer on the CPU");
  } else {
    if (conditional_render_active() && conditional_discard()) return true;
    cpu_draw = true;
    if (!cpu_draw) {
      ++hw_stats_.cpu_draws;
      hw_stats_.last_refusal = "adjacency or patches without a geometry or tessellation stage";
      hw_stats_.note("adjacency or patches without a geometry or tessellation stage");
      set_error(INVALID_OPERATION);
      return false;
    }
    if (target.is_default) hw_cpu_write("a draw into the default framebuffer on the CPU");      // (the CPU draws over the device's picture: it comes back first)
    hw_textures_changed();
    if (desktop.primitive_sink || tf_active_)
      hw_stats_.refused("selection or feedback");
    else
      hw_stats_.refused("adjacency or patches without a geometry or tessellation stage");
  }
  hw_sync_for_cpu_draw(target);
#else
  // The hardware takes ordinary draws. Transform feedback capture and selection/feedback run the shader machines on the CPU without a rasterizer.
  const bool capture_draw = tf_active_ || rasterizer_discard_;
  if (!desktop.primitive_sink && !capture_draw && (mode <= 6 || p->has_extra())) {
    if (hw_draw(*p, target, mode, first, count, index_type, idx, indexed, instances)) return true;
    if (conditional_render_active() && conditional_discard()) return true;
    set_error(INVALID_OPERATION);
    return false;
  }
  if (conditional_render_active() && conditional_discard()) return true;
  if (desktop.primitive_sink) {
    if (target.is_default) hw_cpu_write("a draw in selection or feedback mode");
    hw_textures_changed();
    hw_stats_.refused("selection or feedback");
  } else if (capture_draw) {
    hw_stats_.refused(tf_active_ ? "transform feedback capture" : "rasterizer discard");
  } else {
    hw_stats_.refused("adjacency or patches without a geometry or tessellation stage");
    set_error(INVALID_OPERATION);
    return false;
  }
#endif

  // varying flags for the rasterizer
  gpu::RasterState rs;
  const int32_t ss = static_cast<int32_t>(target.ss);
  rs.vp_x = vp_[0] * ss; rs.vp_y = vp_[1] * ss; rs.vp_w = vp_[2] * ss; rs.vp_h = vp_[3] * ss;
  rs.depth_near = depth_n_; rs.depth_far = depth_f_;
  if (scissor_test_) { rs.sc_x = sc_[0] * ss; rs.sc_y = sc_[1] * ss; rs.sc_w = sc_[2] * ss; rs.sc_h = sc_[3] * ss; }
  else { rs.sc_x = 0; rs.sc_y = 0; rs.sc_w = static_cast<int32_t>(target.w); rs.sc_h = static_cast<int32_t>(target.h); }
  rs.target_w = static_cast<int32_t>(target.w);
  rs.target_h = static_cast<int32_t>(target.h);
  rs.cull = cull_ ? (cull_mode_ == 0x404 ? 1 : (cull_mode_ == 0x405 ? 2 : 3)) : 0;
  rs.front_ccw = front_face_ == 0x0901;
  rs.offset = offset_fill_;
  rs.offset_factor = po_factor_;
  rs.offset_units = po_units_;
  rs.nvar = p->nvar;
  for (const VaryingLink& l : p->links)
    for (uint32_t k = 0; k < l.count; ++k) rs.flat[l.var_offset + k] = l.flat;
  rs.flat_first = false;
  rs.line_width = line_width_ < 1 ? 1 : (line_width_ > 16 ? 16 : line_width_);
  if (desktop.active) {
    if (desktop.flat_shade) for (uint32_t k = desktop.flat_first; k < desktop.flat_first + desktop.flat_count && k < gpu::kMaxVarying; ++k) rs.flat[k] = true;
    rs.flat_first = desktop.first_vertex_convention;
    rs.depth_clip = !desktop.depth_clamp;
    rs.max_point_size = desktop.point_max > 1 ? desktop.point_max : 1;
    rs.offset_lines = desktop.offset_line;
    rs.offset_points = desktop.offset_point;
  }

  bool deriv = fmod.uses_derivatives;
  if (!deriv && fmod.uses_implicit_lod) {
    for (const TextureUnit& u : units_) {
      const uint32_t ids[4] = {u.tex2d, u.cube, u.tex3d, u.array};
      for (uint32_t id : ids) {
        const Texture* tx = texture_at(id);
        if (tx && tx->min_filter >= 0x2700) deriv = true;
      }
      if (u.sampler && u.sampler <= objects_->samplers.count() && objects_->samplers[u.sampler - 1] && objects_->samplers[u.sampler - 1]->min_filter >= 0x2700) deriv = true;
    }
  }
  FragmentPipeline pipe(*this, *p, target, fm, deriv);
  uint32_t q = 0;
  for (int s = 0; s < 3 && !q; ++s) q = query_active_[s];
  if (q) pipe.occlusion = query_at(q);
  if (!pipe.take_initial()) { set_error(0x505); return false; }
  // (the same for the vertex stage)
  List<uint32_t> vinitial(a_);
  vm.reset_privates();
  if (!vinitial.reserve(vmod.private_slots)) [[unlikely]] { set_error(0x505); return false; }
  for (uint32_t i = 0; i < vmod.private_slots; ++i) vinitial.push_back(vm.private_region()[i]);

  // Transform feedback and the primitive queries; with feedback on, the draw's primitives must be what glBeginTransformFeedback said (desktop GL: of the last stage).
  TfRecorder tf(*this, *p);
  if (!tf.ok()) [[unlikely]] { set_error(0x505); return false; }
  if (tf_active_ && desktop.active) {
    const uint32_t made = p->tf_primitive != 0xFFFFFFFFu ? p->tf_primitive : (mode == 0 ? 0u : (mode <= 3 || mode == 0xA || mode == 0xB ? 1u : 4u));
    if (made != current_tf()->primitive) { set_error(INVALID_OPERATION); return false; }
  }
  // vertex shading
  const int32_t vpos_g = vmod.find_builtin_global(shader::kBvPosition), vps_g = vmod.find_builtin_global(shader::kBvPointSize);
  const int32_t vid_g = vmod.find_builtin_global(shader::kBvVertexIndex), iid_g = vmod.find_builtin_global(shader::kBvInstanceIndex);
  const uint32_t pos_slot = vpos_g >= 0 ? vmod.globals[static_cast<uint64_t>(vpos_g)]->slot : 0;
  const uint32_t ps_slot = vps_g >= 0 ? vmod.globals[static_cast<uint64_t>(vps_g)]->slot : 0;

  struct Cached { int64_t key; gpu::RVertex v; };
  List<Cached> cache(a_);
  constexpr uint32_t kCache = 64;
  if (!cache.reserve(kCache)) [[unlikely]] { set_error(0x505); return false; }
  for (uint32_t i = 0; i < kCache; ++i) { Cached e; e.key = -1; cache.push_back(e); }
  uint32_t cur_instance = 0xFFFFFFFFu;

  // Runs the vertex stage for a vertex; the results are in vm's private region.
  auto run_vertex = [&](uint32_t index, uint32_t vertex_id, uint32_t instance, bool* edge) -> bool {
    uint32_t* pr = vm.private_region();
    for (uint32_t i = 0; i < vmod.private_slots; ++i) pr[i] = vinitial[i];
    for (const auto& ai : p->attribs) {
      const uint32_t width = ai->type.cols > 1 ? ai->type.cols : 1;
      const uint32_t comps = ai->type.rows;
      const bool want_int = ai->type.base == shader::Base::Int || ai->type.base == shader::Base::Uint;
      for (uint32_t col = 0; col < width; ++col) {
        const VertexAttrib& at = vao->attribs[ai->location + col];
        uint32_t lanes[4];
        if (at.enabled) {
          const Buffer* b = buffer_at(at.buffer);
          const uint32_t esize = attrib_type_size(at.type) * at.size;
          const uint32_t stride = at.stride ? at.stride : esize;
          const uint64_t el = at.divisor ? instance / at.divisor + desktop.base_instance : index;
          read_attrib(at, b->data.view().data() + at.offset + el * stride, at.size, want_int, lanes);
        } else if (want_int) {
          for (int i = 0; i < 4; ++i) lanes[i] = static_cast<uint32_t>(at.cur_is_int ? at.cur_i[i] : static_cast<int32_t>(at.cur_f[i]));
        } else {
          for (int i = 0; i < 4; ++i) lanes[i] = f2u(at.cur_is_int ? static_cast<float>(at.cur_i[i]) : at.cur_f[i]);
        }
        for (uint32_t k = 0; k < comps; ++k) pr[ai->slot + col * comps + k] = lanes[k];
      }
    }
    if (desktop.active && desktop.edge_flag_attrib >= 0) {
      const VertexAttrib& ef = vao->attribs[desktop.edge_flag_attrib];
      *edge = ef.enabled && buffer_at(ef.buffer) ? buffer_at(ef.buffer)->data.view()[ef.offset + uint64_t{index} * (ef.stride ? ef.stride : 1)] != 0 : ef.cur_f[0] != 0;
    } else {
      *edge = true;
    }
    if (vid_g >= 0) pr[vmod.globals[static_cast<uint64_t>(vid_g)]->slot] = vertex_id;
    if (iid_g >= 0) pr[vmod.globals[static_cast<uint64_t>(iid_g)]->slot] = instance;
    return vm.start(vmod.main_function, ArrayView<const uint32_t* const>()) == Machine::Status::Done;
  };
  auto shade_vertex = [&](uint32_t index, uint32_t vertex_id, uint32_t instance, gpu::RVertex* out) -> bool {
    const int64_t key = static_cast<int64_t>(index);
    Cached& slot = cache[index % kCache];
    if (cur_instance != instance) {
      for (uint32_t i = 0; i < kCache; ++i) cache[i].key = -1;
      cur_instance = instance;
    }
    if (indexed && !tf_active_ && !desktop.primitive_sink && slot.key == key) {
      *out = slot.v;
      return true;
    }
    if (!run_vertex(index, vertex_id, instance, &out->edge)) return false;
    uint32_t* pr = vm.private_region();
    for (int i = 0; i < 4; ++i) out->pos[i] = u2f(pr[pos_slot + i]);
    out->point_size = vps_g >= 0 ? u2f(pr[ps_slot]) : 1.0f;
    for (const VaryingLink& l : p->links)
      for (uint32_t k = 0; k < l.count; ++k) out->var[l.var_offset + k] = clamp_varying(l, desktop.clamp_vertex_color, u2f(pr[l.vs_slot + k]));
    p->fill_clip_distances(pr, vmod.private_slots, desktop.clip_planes, out->var);
    p->fill_back_colors(pr, vmod.private_slots, desktop.clamp_vertex_color, out->var);
    tf.vertex(ArrayView<const uint32_t>(pr, vmod.private_slots));
    slot.key = key;
    slot.v = *out;
    return true;
  };

  const bool restart_ok = indexed && (!desktop.active || desktop.primitive_restart || desktop.primitive_restart_fixed);
  const uint32_t restart_val = desktop.active && !desktop.primitive_restart_fixed ? desktop.restart_index : (index_type == 0x1401 ? 0xFF : (index_type == 0x1403 ? 0xFFFF : 0xFFFFFFFFu));
  gpu::IPrimitiveSink* const sink = desktop.primitive_sink;
  const bool polygon_modes = desktop.polygon_mode_front != 0x1B02 || desktop.polygon_mode_back != 0x1B02;
  float stipple_at = 0;
  uint8_t tri_mask = 7;
  // A triangle by the polygon mode of the side it shows.
  auto emit_triangle = [&](const gpu::RVertex& a0, const gpu::RVertex& b0, const gpu::RVertex& c0) {
    tf.primitive();
    pipe.next_primitive();
    pipe.set_layer(a0.layer);
    // two-sided colour: a back-facing triangle's vertices with their back colours
    const bool two_side = desktop.active && desktop.two_side_color && p->back_count;
    const bool swapped = two_side && !triangle_front(rs, a0, b0, c0);
    gpu::RVertex sides[3];
    if (swapped) {
      sides[0] = a0;
      sides[1] = b0;
      sides[2] = c0;
      for (gpu::RVertex& v : sides) p->use_back_colors(v.var);
    }
    const gpu::RVertex& a = swapped ? sides[0] : a0;
    const gpu::RVertex& b = swapped ? sides[1] : b0;
    const gpu::RVertex& c = swapped ? sides[2] : c0;
    if (sink) { sink->triangle(a, b, c); return; }
#ifdef TCOS_TEST_GL_CPU_REFERENCE
    if (!polygon_modes) { gpu::draw_triangle(rs, a, b, c, pipe); return; }
    const bool front = triangle_front(rs, a, b, c);
    if ((rs.cull & 1) && front) return;
    if ((rs.cull & 2) && !front) return;
    const uint32_t pm = front ? desktop.polygon_mode_front : desktop.polygon_mode_back;
    if (pm == 0x1B02) {
      gpu::RasterState one = rs;
      one.cull = 0;
      if (front != one.front_ccw) one.front_ccw = !one.front_ccw;
      gpu::draw_triangle(one, a, b, c, pipe);
    } else if (pm == 0x1B01) {
      gpu::RasterState one = rs;
      if (desktop.offset_line) { one.offset = true; }
      if (a.edge && (tri_mask & 1)) gpu::draw_line(one, a, b, pipe);
      if (b.edge && (tri_mask & 2)) gpu::draw_line(one, b, c, pipe);
      if (c.edge && (tri_mask & 4)) gpu::draw_line(one, c, a, pipe);
    } else {
      if (a.edge && (tri_mask & 1)) gpu::draw_point(rs, a, pipe);
      if (b.edge && (tri_mask & 2)) gpu::draw_point(rs, b, pipe);
      if (c.edge && (tri_mask & 4)) gpu::draw_point(rs, c, pipe);
    }
#endif
  };
  auto emit_line = [&](const gpu::RVertex& a, const gpu::RVertex& b, bool first) {
    tf.primitive();
    pipe.next_primitive();
    pipe.set_layer(a.layer);
    if (sink) { sink->line(a, b, first); return; }
#ifdef TCOS_TEST_GL_CPU_REFERENCE
    if (first) stipple_at = 0;
    rs.line_start = stipple_at;
    stipple_at += gpu::draw_line(rs, a, b, pipe);
#else
    (void)first;
#endif
  };
#ifndef TCOS_TEST_GL_CPU_REFERENCE
  // After a CPU transform feedback capture, draw the same primitives on the hardware with its transform feedback state hidden.
  auto tf_hw_raster = [&]() -> bool {
    if (!tf_active_ || rasterizer_discard_ || desktop.primitive_sink) return true;
    uint32_t saved_prim[2][4];
    for (int k = 0; k < 2; ++k)
      for (int s = 0; s < 4; ++s) { saved_prim[k][s] = prim_queries_[k][s]; prim_queries_[k][s] = 0; }
    const bool was_tf = tf_active_;
    tf_active_ = false;
    const bool drawn = hw_draw(*p, target, mode, first, count, index_type, idx, indexed, instances);
    tf_active_ = was_tf;
    for (int k = 0; k < 2; ++k)
      for (int s = 0; s < 4; ++s) prim_queries_[k][s] = saved_prim[k][s];
    if (!drawn) { set_error(INVALID_OPERATION); return false; }
    return true;
  };
#endif
  bool ok = true;
  // Geometry and tessellation stages, adjacency and patches: GlStages.cpp.
  if (p->has_extra() || mode >= 0xA) {
    if (conditional_render_active() && conditional_discard()) return true;
    ok = draw_through_stages(*p, mode, count, instances, first, idx, index_type, indexed, restart_ok, restart_val, run_vertex, shade_vertex, emit_triangle, emit_line, rs, pipe, tf);
    if (pipe.occlusion) {
      if (pipe.occlusion->target == 0x8914) pipe.occlusion->result += pipe.samples;
      else if (pipe.samples) pipe.occlusion->result = 1;
    }
#ifndef TCOS_TEST_GL_CPU_REFERENCE
    if (ok && !tf_hw_raster()) return false;
#endif
    ++version_;
    return ok;
  }
  for (int32_t inst = 0; inst < instances && ok; ++inst) {
    pipe.reset_primitives();
    // the list of vertex indices of this draw (with restart markers)
    auto index_at = [&](int32_t i) -> int64_t {
      if (!indexed) return first + i;
      const uint32_t v = fetch_index(idx, index_type, static_cast<uint32_t>(i));
      if (restart_ok && v == restart_val) return -1;
      if (desktop.base_vertex != 0) {
        const int64_t rebased = static_cast<int64_t>(v) + desktop.base_vertex;
        return rebased < 0 ? 0 : rebased;
      }
      return v;
    };
    gpu::RVertex va, vb, vc;
    auto get = [&](int32_t i, gpu::RVertex* out) -> bool {
      const int64_t ix = index_at(i);
      if (ix < 0) return false;
      return shade_vertex(static_cast<uint32_t>(ix), static_cast<uint32_t>(ix), static_cast<uint32_t>(inst), out);
    };
    auto tri = [&](int32_t i0, int32_t i1, int32_t i2) {
      if (index_at(i0) < 0 || index_at(i1) < 0 || index_at(i2) < 0) return;
      if (!get(i0, &va) || !get(i1, &vb) || !get(i2, &vc)) { ok = false; return; }
      if (!desktop.triangle_edges.empty() && mode == 4) tri_mask = static_cast<uint64_t>(i0 / 3) < desktop.triangle_edges.size() ? desktop.triangle_edges[static_cast<uint64_t>(i0 / 3)] : 7;
      emit_triangle(va, vb, vc);
    };
    switch (mode) {
      case 0:
        for (int32_t i = 0; i < count && ok; ++i) {
          if (index_at(i) < 0) continue;
          if (!get(i, &va)) { ok = false; break; }
          tf.primitive();
          pipe.next_primitive();
          if (sink) sink->point(va);
#ifdef TCOS_TEST_GL_CPU_REFERENCE
          else gpu::draw_point(rs, va, pipe);
#else
          else (void)va;
#endif
        }
        break;
      case 1:
        for (int32_t i = 0; i + 1 < count && ok; i += 2) {
          if (index_at(i) < 0 || index_at(i + 1) < 0) continue;
          if (!get(i, &va) || !get(i + 1, &vb)) { ok = false; break; }
          emit_line(va, vb, true);
        }
        break;
      case 2: case 3: {
        int32_t start = 0;
        for (int32_t i = 0; i <= count && ok; ++i) {
          const bool brk = i == count || index_at(i) < 0;
          if (!brk) {
            if (i > start) {
              if (!get(i - 1, &va) || !get(i, &vb)) { ok = false; break; }
              emit_line(va, vb, i == start + 1);
            }
          } else {
            if (mode == 2 && i - start > 2) {
              if (!get(i - 1, &va) || !get(start, &vb)) { ok = false; break; }
              emit_line(va, vb, false);
            }
            start = i + 1;
          }
        }
        break;
      }
      case 4:
        for (int32_t i = 0; i + 2 < count && ok; i += 3) tri(i, i + 1, i + 2);
        break;
      case 5: {
        int32_t start = 0;
        for (int32_t i = 0; i <= count && ok; ++i) {
          if (i < count && index_at(i) >= 0) {
            if (i >= start + 2) {
              const int32_t k = i - start - 2;
              if (k & 1) tri(i - 1, i - 2, i);
              else tri(i - 2, i - 1, i);
            }
          } else {
            start = i + 1;
          }
        }
        break;
      }
      default: {
        int32_t start = 0;
        for (int32_t i = 0; i <= count && ok; ++i) {
          if (i < count && index_at(i) >= 0) {
            if (i >= start + 2) tri(start, i - 1, i);
          } else {
            start = i + 1;
          }
        }
        break;
      }
    }
  }
  if (!ok) set_error(INVALID_OPERATION);
#ifndef TCOS_TEST_GL_CPU_REFERENCE
  if (ok && !tf_hw_raster()) return false;
#endif
  if (pipe.occlusion) {
    if (pipe.occlusion->target == 0x8914) pipe.occlusion->result += pipe.samples;
    else if (pipe.samples) pipe.occlusion->result = 1;
  }
  ++version_;
  return ok;
}

void GlContext::draw_arrays(uint32_t mode, int32_t first, int32_t count, int32_t instances) { run_draw(mode, first, count, 0, 0, instances, false); }
void GlContext::draw_elements(uint32_t mode, int32_t count, uint32_t type, uint64_t offset, int32_t instances) { run_draw(mode, 0, count, type, offset, instances, true); }
void GlContext::draw_range_elements(uint32_t mode, uint32_t, uint32_t, int32_t count, uint32_t type, uint64_t offset) { run_draw(mode, 0, count, type, offset, 1, true); }

// --- Uniform blocks -----------------------------------------------------------------------------------------------------------------------------------

void GlContext::load_uniform_blocks(ProgramObj* p) {
  for (int s = 0; s < 5; ++s) {
    if (!p->stage_module(s)) continue;
    const shader::Module& m = *p->stage_module(s);
    uint32_t* shared = p->stage_shared(s);
    for (uint64_t b = 0; b < m.blocks.count(); ++b) {
      const int32_t merged = static_cast<int32_t>(get_uniform_block_index(static_cast<uint32_t>(program_), m.blocks[b]->name.view()));
      if (merged < 0 || static_cast<uint64_t>(merged) >= p->block_bindings.count()) continue;
      const int32_t binding = p->block_bindings[static_cast<uint64_t>(merged)];
      if (binding < 0 || binding >= static_cast<int32_t>(kMaxUniformBindings)) continue;
      const BufferBinding& bb = ubo_bindings_[binding];
      const Buffer* buf = buffer_at(bb.buffer);
      ConstByteView bytes = buf ? buf->data.view() : ConstByteView();
      if (buf && bb.size && bb.offset + bb.size <= bytes.size()) bytes = bytes.subview(0, bb.offset + bb.size);
      uint32_t off = 0;
      for (uint64_t g = 0; g < m.globals.count(); ++g) {
        const shader::Global& gv = *m.globals[g];
        if (gv.block != static_cast<int32_t>(b)) continue;
        uint32_t al, sz;
        shader::layout_of(m, gv.type, shader::Layout::Std140, &al, &sz);
        off = (off + al - 1) / al * al;
        if (buf) shader::load_layout(m, gv.type, shader::Layout::Std140, bytes, (bb.offset) + off, shared + gv.slot);
        off += sz;
      }
    }
  }
}

// --- Clears -------------------------------------------------------------------------------------------------------------------------------------------------

void GlContext::clear(uint32_t mask) {
  if (lost_) return;
  if (mask & ~(0x100u | 0x400u | 0x4000u)) { set_error(INVALID_VALUE); return; }
  uint32_t status;
  if (!framebuffer_complete(draw_fb_, &status)) { set_error(INVALID_FRAMEBUFFER_OPERATION); return; }
  Target t;
  resolve_target(draw_fb_, true, &t, 0, false);
  if (!t.ok) return;
  // A clear discarded by conditional rendering changes nothing (the CPU's pending clears that hw_apply_pending_clears replays ran before it).
  if (!hw_clearing_cpu_ && conditional_render_active() && conditional_discard()) return;
  int32_t x0 = 0, y0 = 0, x1 = static_cast<int32_t>(t.w), y1 = static_cast<int32_t>(t.h);
  if (scissor_test_) {
    const int32_t k = static_cast<int32_t>(t.ss);
    x0 = sc_[0] * k > x0 ? sc_[0] * k : x0;
    y0 = sc_[1] * k > y0 ? sc_[1] * k : y0;
    x1 = (sc_[0] + sc_[2]) * k < x1 ? (sc_[0] + sc_[2]) * k : x1;
    y1 = (sc_[1] + sc_[3]) * k < y1 ? (sc_[1] + sc_[3]) * k : y1;
  }
  if (x0 >= x1 || y0 >= y1) return;
  const bool whole = x0 == 0 && y0 == 0 && x1 == static_cast<int32_t>(t.w) && y1 == static_cast<int32_t>(t.h);
  // The colour mask of a draw buffer: its own where there is one for each (glColorMaski), else the one of them all.
  const auto writes = [this](uint32_t buffer, int k) {
    return desktop.active && desktop.per_buffer_masks ? ((desktop.color_mask[buffer] >> k) & 1) != 0 : cmask_[k];
  };
  if (!t.is_default) {
    // A framebuffer object's clear on the device when it can (its images stay there); else its images come back and the CPU clears them.
    if (whole && hw_fbo_clear(mask, t)) {
      ++version_;
      return;
    }
    if (!whole) hw_stats_.note("a clear of part of a framebuffer object (on the CPU)");
    hw_textures_changed();      // (the CPU clears images that may be textures)
    hw_sync_target(t);
  }
  if (t.is_default) {
    // A clear of the whole drawing buffer that the 3D hardware can do is done there only: the picture is then the device's, the CPU's colour comes back with
    // hw_sync() when something needs it, and its depth and stencil are cleared then (hw_apply_pending_clears) - a frame drawn on the device never touches them.
    if (whole && hw_fast_clear(mask)) {
      ++version_;
      return;
    }
    // The CPU clear below builds on the picture that is there - unless it replaces all of it.
    if ((mask & 0x4000) && whole && writes(0, 0) && writes(0, 1) && writes(0, 2) && writes(0, 3)) {
      hw_ahead_ = false;
      hw_apply_pending_clears();
    } else {
      hw_sync();
    }
  }
  // (a layered framebuffer: every layer)
  const uint32_t layers = t.layered ? t.layers : 1;
  for (uint32_t layer = 0; layer < layers; ++layer) {
  if (layer) resolve_target(draw_fb_, true, &t, layer);
  if (mask & 0x4000) {
    for (uint32_t bi = 0; bi < kMaxDrawBuffers; ++bi) {
      Image* im = t.color[bi];
      if (!im) continue;
      const FormatInfo* fi = im->info;
      for (int32_t y = y0; y < y1; ++y)
        for (int32_t x = x0; x < x1; ++x) {
          uint32_t raw[4];
          read_texel(*im, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.layer[bi], raw);
          uint32_t w4[4];
          for (int k = 0; k < 4; ++k) {
            if (!writes(bi, k)) { w4[k] = raw[k]; continue; }
            float v = clear_color_[k];
            switch (fi->store) {
              case Store::U8x4:
                if (fi->srgb && k < 3) v = linear_to_srgb(v);
                if (!attrs_.alpha && t.is_default && k == 3) v = 1;
                w4[k] = to_u8(v);
                break;
              case Store::F32x4: w4[k] = f2u(v); break;
              default: w4[k] = static_cast<uint32_t>(static_cast<int32_t>(v)); break;
            }
          }
          if (fi->base == 0x1907 || fi->base == 0x8227 || fi->base == 0x1903) { if (fi->store == Store::U8x4) w4[3] = 255; }
          write_texel(*im, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.layer[bi], w4);
        }
    }
    if (t.is_default && t.color[0]) { dirty_.add(x0, y0); dirty_.add(x1 - 1, y1 - 1); }
  }
  if ((mask & 0x100) && t.depth && dmask_) {
    for (int32_t y = y0; y < y1; ++y)
      for (int32_t x = x0; x < x1; ++x) {
        uint32_t raw[4];
        read_texel(*t.depth, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
        raw[0] = f2u(clamp01(clear_depth_));
        write_texel(*t.depth, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
      }
  }
  if ((mask & 0x400) && t.stencil && t.stencil->info->store == Store::DepthStencil) {
    for (int32_t y = y0; y < y1; ++y)
      for (int32_t x = x0; x < x1; ++x) {
        uint32_t raw[4];
        read_texel(*t.stencil, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
        const uint32_t wm = swmask_[0] & 255;
        raw[1] = (raw[1] & ~wm) | (static_cast<uint32_t>(clear_stencil_) & wm & 255);
        write_texel(*t.stencil, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
      }
  }
  }
  if (t.is_default && !hw_clearing_cpu_) hw_after_clear(mask, whole);
  ++version_;
}

void GlContext::clear_buffer(uint32_t buffer, int32_t drawbuffer, const uint32_t value[4], uint32_t kind) {
  uint32_t status;
  if (!framebuffer_complete(draw_fb_, &status)) { set_error(INVALID_FRAMEBUFFER_OPERATION); return; }
  Target t;
  resolve_target(draw_fb_, true, &t);
  if (!t.ok) return;
  if (conditional_render_active() && conditional_discard()) return;
  if (t.is_default) hw_cpu_write();
  int32_t x0 = 0, y0 = 0, x1 = static_cast<int32_t>(t.w), y1 = static_cast<int32_t>(t.h);
  if (scissor_test_) {
    const int32_t k = static_cast<int32_t>(t.ss);
    x0 = sc_[0] * k > x0 ? sc_[0] * k : x0;
    y0 = sc_[1] * k > y0 ? sc_[1] * k : y0;
    x1 = (sc_[0] + sc_[2]) * k < x1 ? (sc_[0] + sc_[2]) * k : x1;
    y1 = (sc_[1] + sc_[3]) * k < y1 ? (sc_[1] + sc_[3]) * k : y1;
  }
  const uint32_t layers = t.layered ? t.layers : 1;
  for (uint32_t layer = 0; layer < layers; ++layer) {      // (a layered framebuffer: every layer)
  if (layer) resolve_target(draw_fb_, true, &t, layer);
  if (buffer == 0x1800) {
    if (drawbuffer < 0 || drawbuffer >= static_cast<int32_t>(kMaxDrawBuffers)) { set_error(INVALID_VALUE); return; }
    Image* im = t.color[drawbuffer];
    if (!im) return;
    const FormatInfo* fi = im->info;
    for (int32_t y = y0; y < y1; ++y)
      for (int32_t x = x0; x < x1; ++x) {
        uint32_t raw[4], w4[4];
        read_texel(*im, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.layer[drawbuffer], raw);
        for (int k = 0; k < 4; ++k) {
          if (!(desktop.active && desktop.per_buffer_masks ? ((desktop.color_mask[drawbuffer] >> k) & 1) != 0 : cmask_[k])) { w4[k] = raw[k]; continue; }
          if (fi->store == Store::U8x4) { float v = u2f(value[k]); if (fi->srgb && k < 3) v = linear_to_srgb(v); w4[k] = to_u8(v); }
          else if (fi->store == Store::F32x4) w4[k] = kind == 0 ? value[k] : f2u(static_cast<float>(static_cast<int32_t>(value[k])));
          else w4[k] = kind == 0 ? static_cast<uint32_t>(static_cast<int32_t>(u2f(value[k]))) : value[k];
        }
        write_texel(*im, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.layer[drawbuffer], w4);
      }
    if (t.is_default && drawbuffer == 0) { dirty_.add(x0, y0); dirty_.add(x1 - 1, y1 - 1); }
  } else if (buffer == 0x1801 && t.depth && dmask_) {
    for (int32_t y = y0; y < y1; ++y)
      for (int32_t x = x0; x < x1; ++x) {
        uint32_t raw[4];
        read_texel(*t.depth, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
        raw[0] = f2u(clamp01(u2f(value[0])));
        write_texel(*t.depth, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
      }
  } else if (buffer == 0x1802 && t.stencil && t.stencil->info->store == Store::DepthStencil) {
    for (int32_t y = y0; y < y1; ++y)
      for (int32_t x = x0; x < x1; ++x) {
        uint32_t raw[4];
        read_texel(*t.stencil, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
        const uint32_t wm = swmask_[0] & 255;
        raw[1] = (raw[1] & ~wm) | (value[0] & wm & 255);
        write_texel(*t.stencil, static_cast<uint32_t>(x), static_cast<uint32_t>(y), t.depth_layer, raw);
      }
  } else if (buffer != 0x1800 && buffer != 0x1801 && buffer != 0x1802) {
    set_error(INVALID_ENUM);
    return;
  }
  }
  ++version_;
}

void GlContext::clear_buffer_fi(int32_t, float depth, int32_t stencil) {
  const float saved_d = clear_depth_;
  const int32_t saved_s = clear_stencil_;
  clear_depth_ = depth;
  clear_stencil_ = stencil;
  clear(0x100 | 0x400);
  clear_depth_ = saved_d;
  clear_stencil_ = saved_s;
}

// --- Reads and copies --------------------------------------------------------------------------------------------------------------------------------

void GlContext::read_pixels(int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t format, uint32_t type, ByteView out) {
  if (read_fb_ == 0) hw_sync();
  uint32_t status;
  if (!framebuffer_complete(read_fb_, &status)) { set_error(INVALID_FRAMEBUFFER_OPERATION); return; }
  Target t;
  resolve_target(read_fb_, false, &t);
  if (!t.ok) return;
  Image* src = nullptr;
  uint32_t layer = 0;
  if (read_fb_ == 0) src = default_read_back_ ? dread_ : nullptr;
  else for (uint32_t i = 0; i < kMaxDrawBuffers && !src; ++i) if (t.color[i]) { src = t.color[i]; layer = t.layer[i]; }
  Image resolved(a_);
  if (src && src->ss > 1 && read_fb_ == 0) {   // the default framebuffer is resolved implicitly
    if (!resolve_samples(*src, 0, &resolved)) { set_error(0x505); return; }
    src = &resolved;
  }
  if (!src || src->ss > 1) { set_error(INVALID_OPERATION); return; }
  uint32_t err = 0;
  // zero the destination first (pixels outside the framebuffer read as zero)
  if (out.size()) __builtin_memset(out.data(), 0, out.size());
  if (!pack_pixels(*src, x, y, w, h, layer, format, type, out, pack, &err)) set_error(err);
}

void GlContext::copy_tex_image_2d(uint32_t target, int32_t level, uint32_t internal, int32_t x, int32_t y, uint32_t w, uint32_t h, int32_t border) {
  if (read_fb_ == 0) hw_sync();
  uint32_t face;
  Texture* tx = bound_texture_for(target, &face);
  if (!tx) return;
  const FormatInfo* fi = find_format(internal);
  if (!fi || border != 0) { set_error(fi ? INVALID_VALUE : INVALID_ENUM); return; }
  Target rt;
  resolve_target(read_fb_, false, &rt);
  if (!rt.ok) { set_error(INVALID_FRAMEBUFFER_OPERATION); return; }
  Image* src = read_fb_ == 0 ? dread_ : nullptr;
  uint32_t layer = 0;
  if (!src) for (uint32_t i = 0; i < kMaxDrawBuffers && !src; ++i) if (rt.color[i]) { src = rt.color[i]; layer = rt.layer[i]; }
  Image resolved(a_);
  if (src && src->ss > 1) {
    if (read_fb_ != 0 || !resolve_samples(*src, 0, &resolved)) { set_error(INVALID_OPERATION); return; }
    src = &resolved;
  }
  if (!src) { set_error(INVALID_OPERATION); return; }
  Image* im = make_texture_image(tx, target, level);
  if (!im || !im->allocate(fi, w, h, 1)) { set_error(INVALID_OPERATION); return; }
  for (uint32_t yy = 0; yy < h; ++yy)
    for (uint32_t xx = 0; xx < w; ++xx) {
      const int32_t sx = x + static_cast<int32_t>(xx), sy = y + static_cast<int32_t>(yy);
      if (sx < 0 || sy < 0 || sx >= static_cast<int32_t>(src->w) || sy >= static_cast<int32_t>(src->h)) continue;
      uint32_t raw[4], lanes[4], out[4];
      read_texel(*src, static_cast<uint32_t>(sx), static_cast<uint32_t>(sy), layer, raw);
      for (int k = 0; k < 4; ++k) lanes[k] = src->info->store == Store::U8x4 ? f2u(raw[k] / 255.0f) : raw[k];
      store_lanes(fi, lanes, src->info->store == Store::I32x4 || src->info->store == Store::U32x4, false, out);
      write_texel(*im, xx, yy, 0, out);
    }
  ++version_;
}

void GlContext::copy_tex_sub_image(uint32_t target, int32_t level, int32_t xo, int32_t yo, int32_t zo, int32_t x, int32_t y, uint32_t w, uint32_t h) {
  if (read_fb_ == 0) hw_sync();
  uint32_t face;
  Texture* tx = bound_texture_for(target, &face);
  if (!tx) return;
  Image* im = texture_image(tx, target, level);
  if (!im || im->compressed) { set_error(INVALID_OPERATION); return; }
  Target rt;
  resolve_target(read_fb_, false, &rt);
  if (!rt.ok) { set_error(INVALID_FRAMEBUFFER_OPERATION); return; }
  Image* src = read_fb_ == 0 ? dread_ : nullptr;
  uint32_t layer = 0;
  if (!src) for (uint32_t i = 0; i < kMaxDrawBuffers && !src; ++i) if (rt.color[i]) { src = rt.color[i]; layer = rt.layer[i]; }
  Image resolved(a_);
  if (src && src->ss > 1) {
    if (read_fb_ != 0 || !resolve_samples(*src, 0, &resolved)) { set_error(INVALID_OPERATION); return; }
    src = &resolved;
  }
  if (!src) { set_error(INVALID_OPERATION); return; }
  if (xo < 0 || yo < 0 || zo < 0 || static_cast<uint64_t>(xo) + w > im->w || static_cast<uint64_t>(yo) + h > im->h || static_cast<uint32_t>(zo) >= im->d) { set_error(INVALID_VALUE); return; }
  for (uint32_t yy = 0; yy < h; ++yy)
    for (uint32_t xx = 0; xx < w; ++xx) {
      const int32_t sx = x + static_cast<int32_t>(xx), sy = y + static_cast<int32_t>(yy);
      if (sx < 0 || sy < 0 || sx >= static_cast<int32_t>(src->w) || sy >= static_cast<int32_t>(src->h)) continue;
      uint32_t raw[4], lanes[4], out[4];
      read_texel(*src, static_cast<uint32_t>(sx), static_cast<uint32_t>(sy), layer, raw);
      for (int k = 0; k < 4; ++k) lanes[k] = src->info->store == Store::U8x4 ? f2u(raw[k] / 255.0f) : raw[k];
      store_lanes(im->info, lanes, src->info->store == Store::I32x4 || src->info->store == Store::U32x4, false, out);
      write_texel(*im, static_cast<uint32_t>(xo) + xx, static_cast<uint32_t>(yo) + yy, static_cast<uint32_t>(zo), out);
    }
  ++version_;
}

void GlContext::blit_framebuffer(int32_t sx0, int32_t sy0, int32_t sx1, int32_t sy1, int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1, uint32_t mask, uint32_t filter) {
  if (read_fb_ == 0 || draw_fb_ == 0) hw_cpu_write("a blit from or to the default framebuffer (on the CPU)");   // (conservative: a blit between two other framebuffers is not touched)
  Target rt, dt;
  resolve_target(read_fb_, false, &rt);
  resolve_target(draw_fb_, true, &dt);
  if (!rt.ok || !dt.ok) { set_error(INVALID_FRAMEBUFFER_OPERATION); return; }
  if (dt.ss > 1 && rt.ss == 1) { dx0 *= dt.ss; dx1 *= dt.ss; dy0 *= dt.ss; dy1 *= dt.ss; }
  const int32_t sw = sx1 - sx0, sh = sy1 - sy0, dw = dx1 - dx0, dh = dy1 - dy0;
  if (sw == 0 || sh == 0 || dw == 0 || dh == 0) return;
  const int32_t ddx0 = dx0 < dx1 ? dx0 : dx1, ddx1 = dx0 < dx1 ? dx1 : dx0, ddy0 = dy0 < dy1 ? dy0 : dy1, ddy1 = dy0 < dy1 ? dy1 : dy0;
  auto copy = [&](Image* src, uint32_t sl, Image* dst, uint32_t dl, bool color) {
    if (!src || !dst) return;
    for (int32_t y = ddy0; y < ddy1; ++y)
      for (int32_t x = ddx0; x < ddx1; ++x) {
        if (x < 0 || y < 0 || x >= static_cast<int32_t>(dst->w) || y >= static_cast<int32_t>(dst->h)) continue;
        if (scissor_test_ && (x < sc_[0] || y < sc_[1] || x >= sc_[0] + sc_[2] || y >= sc_[1] + sc_[3])) continue;
        // source position of the pixel centre
        const float fu = ((static_cast<float>(x - dx0) + 0.5f) / static_cast<float>(dw)) * static_cast<float>(sw) + static_cast<float>(sx0);
        const float fv = ((static_cast<float>(y - dy0) + 0.5f) / static_cast<float>(dh)) * static_cast<float>(sh) + static_cast<float>(sy0);
        auto at = [&](int32_t px, int32_t py, uint32_t out[4]) {
          px = px < 0 ? 0 : (px >= static_cast<int32_t>(src->w) ? static_cast<int32_t>(src->w) - 1 : px);
          py = py < 0 ? 0 : (py >= static_cast<int32_t>(src->h) ? static_cast<int32_t>(src->h) - 1 : py);
          read_texel(*src, static_cast<uint32_t>(px), static_cast<uint32_t>(py), sl, out);
        };
        uint32_t out[4];
        if (color && filter == 0x2601 && (src->info->store == Store::U8x4 || src->info->store == Store::F32x4)) {
          const int32_t i0 = static_cast<int32_t>(shader::ffloor(fu - 0.5f)), j0 = static_cast<int32_t>(shader::ffloor(fv - 0.5f));
          const float a = fu - 0.5f - static_cast<float>(i0), b = fv - 0.5f - static_cast<float>(j0);
          float acc[4] = {0, 0, 0, 0};
          for (int jy = 0; jy < 2; ++jy)
            for (int ix = 0; ix < 2; ++ix) {
              uint32_t raw[4];
              at(i0 + ix, j0 + jy, raw);
              const float wgt = (ix ? a : 1 - a) * (jy ? b : 1 - b);
              for (int k = 0; k < 4; ++k) acc[k] += wgt * (src->info->store == Store::U8x4 ? static_cast<float>(raw[k]) : u2f(raw[k]));
            }
          for (int k = 0; k < 4; ++k) out[k] = dst->info->store == Store::U8x4 ? (src->info->store == Store::U8x4 ? static_cast<uint32_t>(acc[k] + 0.5f) : to_u8(acc[k])) : f2u(src->info->store == Store::U8x4 ? acc[k] / 255.0f : acc[k]);
        } else {
          at(static_cast<int32_t>(shader::ffloor(fu)), static_cast<int32_t>(shader::ffloor(fv)), out);
          if (src->info->store != dst->info->store) {
            uint32_t lanes[4];
            for (int k = 0; k < 4; ++k) lanes[k] = src->info->store == Store::U8x4 ? f2u(out[k] / 255.0f) : out[k];
            store_lanes(dst->info, lanes, src->info->store == Store::I32x4 || src->info->store == Store::U32x4, false, out);
          }
        }
        write_texel(*dst, static_cast<uint32_t>(x), static_cast<uint32_t>(y), dl, out);
      }
  };
  if (mask & 0x4000) {
    Image* src = nullptr;
    uint32_t sl = 0;
    if (read_fb_ == 0) src = dread_;
    else for (uint32_t i = 0; i < kMaxDrawBuffers && !src; ++i) if (rt.color[i]) { src = rt.color[i]; sl = rt.layer[i]; }
    Image resolved(a_);
    if (src && src->ss > 1) {
      if (dt.ss > 1) { set_error(INVALID_OPERATION); return; }
      if (!resolve_samples(*src, sl, &resolved)) { set_error(0x505); return; }
      src = &resolved;
      sl = 0;
    }
    for (uint32_t i = 0; i < kMaxDrawBuffers; ++i)
      if (dt.color[i]) copy(src, sl, dt.color[i], dt.layer[i], true);
    if (dt.is_default && dt.color[0]) { dirty_.add(ddx0, ddy0); dirty_.add(ddx1 - 1, ddy1 - 1); }
  }
  if ((mask & 0x100) && rt.depth && dt.depth) {
    Image resolved(a_);
    Image* ds = rt.depth;
    uint32_t dl = rt.depth_layer;
    if (ds->ss > 1) {
      if (dt.ss > 1 || !resolve_samples(*ds, dl, &resolved)) { set_error(INVALID_OPERATION); return; }
      ds = &resolved;
      dl = 0;
    }
    copy(ds, dl, dt.depth, dt.depth_layer, false);
  }
  ++version_;
}

// --- Presenting --------------------------------------------------------------------------------------------------------------------------------------

bool GlContext::present(uint32_t* dst, uint32_t pitch, gpu::TouchBox* changed, bool force_all) {
  hw_sync();
  if (!dcolor_->defined()) return false;
  const int32_t k = static_cast<int32_t>(dcolor_->ss);
  int32_t x0 = 0, y0 = 0, x1 = static_cast<int32_t>(width_) - 1, y1 = static_cast<int32_t>(height_) - 1;
  if (!force_all && !all_dirty_ && dirty_.empty()) return false;
  if (!force_all && !all_dirty_ && !whole_pending_) {
    x0 = dirty_.x0 < 0 ? 0 : dirty_.x0 / k;
    y0 = dirty_.y0 < 0 ? 0 : dirty_.y0 / k;
    x1 = dirty_.x1 / k >= static_cast<int32_t>(width_) ? static_cast<int32_t>(width_) - 1 : dirty_.x1 / k;
    y1 = dirty_.y1 / k >= static_cast<int32_t>(height_) ? static_cast<int32_t>(height_) - 1 : dirty_.y1 / k;
  }
  const uint8_t* px = dcolor_->px.view().data();
  const uint64_t stride = uint64_t{dcolor_->w} * 4;
  for (int32_t gy = y0; gy <= y1; ++gy) {
    const int32_t row = static_cast<int32_t>(height_) - 1 - gy;   // GL rows run bottom to top
    uint32_t* d = dst + static_cast<uint64_t>(row) * pitch;
    for (int32_t x = x0; x <= x1; ++x) {
      uint32_t sum[4] = {0, 0, 0, 0};   // the samples of the pixel, averaged
      for (int32_t j = 0; j < k; ++j)
        for (int32_t i = 0; i < k; ++i) {
          const uint8_t* s = px + static_cast<uint64_t>(gy * k + j) * stride + static_cast<uint64_t>(x * k + i) * 4;
          for (int c = 0; c < 4; ++c) sum[c] += s[c];
        }
      const uint32_t n = static_cast<uint32_t>(k * k);
      uint32_t r = (sum[0] + n / 2) / n, g = (sum[1] + n / 2) / n, b = (sum[2] + n / 2) / n, a = attrs_.alpha ? (sum[3] + n / 2) / n : 255;
      if (attrs_.alpha && attrs_.premultiplied) {   // the canvas keeps straight alpha
        if (a == 0) { r = g = b = 0; }
        else if (a < 255) {
          r = r * 255 / a; g = g * 255 / a; b = b * 255 / a;
          if (r > 255) r = 255;
          if (g > 255) g = 255;
          if (b > 255) b = 255;
        }
      }
      d[x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  if (changed) {
    changed->x0 = x0;
    changed->x1 = x1;
    changed->y0 = static_cast<int32_t>(height_) - 1 - y1;
    changed->y1 = static_cast<int32_t>(height_) - 1 - y0;
  }
  dirty_ = gpu::TouchBox();
  all_dirty_ = false;
  whole_pending_ = false;
  return true;
}

// What the accelerated path (GlAccel.cpp) shares with the software one.
void read_vertex_attrib(const VertexAttrib& at, const uint8_t* element, uint32_t out[4]) { read_attrib(at, element, at.size, false, out); }
void read_vertex_attrib_int(const VertexAttrib& at, const uint8_t* element, uint32_t out[4]) { read_attrib(at, element, at.size, true, out); }
uint32_t vertex_attrib_element_bytes(const VertexAttrib& at) { return attrib_type_size(at.type) * at.size; }
uint32_t read_index_value(const uint8_t* p, uint32_t type) { return read_index(p, type); }

}  // namespace webgl
