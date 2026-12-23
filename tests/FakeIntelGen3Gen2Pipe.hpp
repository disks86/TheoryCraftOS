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

// A model of the Gen2 fixed-function 3D engine, written from docs/Hardware/Intel/Gen3.Gen2Render.md (not from the driver): it walks a
// command stream with the packet lengths of section 3, keeps the state of sections 4.1 to 4.7 by the documented bit positions, and draws
// inline rectangle lists into a byte array that stands for the GGTT. What it models and assumes:
//
// - Rectangle lists only (three vertices: bottom-right, bottom-left, top-left, 7), with pixel centres at +0.5 and the rectangle
//   [x1, x2) x [y1, y2) in drawing-rectangle coordinates, clipped to the drawing rectangle. Texture coordinates are interpolated
//   linearly across the rectangle; the diffuse colour is the first vertex's.
// - Nearest sampling of linear (untiled) maps, normalised or texel coordinates, wrap / clamp to edge / clamp to border; the formats of
//   section 5 classes 1, 2 (565, 1555, 4444, AY88) and 3 (ARGB/ABGR/XRGB/XBGR 8888).
// - The blend stages of 4.4 (both the packets and the compact immediate-2 words) with the operations whose formulas section 4.4 gives,
//   evaluated in floats with each stage's result clamped to 0..1 and scaled; the last-stage bit ends the chain.
// - Colour write enable (Enables 2 or S8, whichever came last) and the channel write mask; colour blending, depth, stencil, fog and
//   alpha test are not modelled: a draw with any of them enabled sets `unmodelled`.
// - Colour buffers of ARGB8888, RGB565, ARGB1555 and ARGB4444, linear.
// Anything the model does not know (an unknown packet, a vertex format it cannot read) sets `error` with a message.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace fake_gen2 {

struct Color {
  float r = 0, g = 0, b = 0, a = 0;
};

inline Color unpack_argb(uint32_t v) {
  return {((v >> 16) & 0xff) / 255.0f, ((v >> 8) & 0xff) / 255.0f, (v & 0xff) / 255.0f, ((v >> 24) & 0xff) / 255.0f};
}
inline uint32_t to8(float x) {
  if (!(x >= 0)) x = 0;
  if (x > 1) x = 1;
  return static_cast<uint32_t>(x * 255.0f + 0.5f);
}
inline uint32_t pack_argb(const Color& c) { return (to8(c.a) << 24) | (to8(c.r) << 16) | (to8(c.g) << 8) | to8(c.b); }

struct Arg {
  uint32_t source = 0;
  bool invert = false, replicate = false;
};
struct PipeState {
  uint32_t op = 1, scale = 0;
  bool accumulate = false;
  Arg arg[4];   // index = the packets' slot: 0 = ARG0, 1 = ARG1, 2 = ARG2
};
struct StageState {
  PipeState pipe[2];   // colour, alpha
  bool last = false;
};

struct Map {
  uint32_t s[5] = {};
  bool loaded = false;
};
struct CoordState {
  bool normalized = true;
  uint32_t type = 0, u = 0, v = 0;
};

class Gen2Pipe {
 public:
  explicit Gen2Pipe(uint64_t bytes) : memory(bytes, 0) {}

  std::vector<uint8_t> memory;
  bool error = false, unmodelled = false;
  std::string message;
  uint32_t rectangles = 0, pixels = 0;

  // State (public for the tests to look at).
  uint32_t color_address = 0, color_pitch = 0, color_info = 0;
  bool have_color = false;
  uint32_t dest_vars = 0;
  uint32_t rect_min_x = 0, rect_min_y = 0, rect_max_x = 0, rect_max_y = 0, origin_x = 0, origin_y = 0;
  uint32_t coord_count = 0, position = 1;
  bool has_point_width = false, has_diffuse = false, has_spec = false;
  uint32_t vft1 = 0;
  bool color_write = true;
  uint32_t write_mask = 0;   // Enables 2 bits 7:4, 1 = do not write
  bool blend = false, depth_test = false, alpha_test = false, fog = false, stencil = false, logic_op = false;
  uint32_t global_factor = 0, stage_factor[4] = {};
  StageState stage[4];
  Map map[4];
  CoordState coord[4];

  uint32_t read32(uint64_t a) const {
    if (a + 4 > memory.size()) return 0;
    uint32_t v;
    memcpy(&v, &memory[a], 4);
    return v;
  }
  uint16_t read16(uint64_t a) const {
    if (a + 2 > memory.size()) return 0;
    uint16_t v;
    memcpy(&v, &memory[a], 2);
    return v;
  }
  void write32(uint64_t a, uint32_t v) {
    if (a + 4 > memory.size()) return fail("write outside memory");
    memcpy(&memory[a], &v, 4);
  }
  void write16(uint64_t a, uint16_t v) {
    if (a + 2 > memory.size()) return fail("write outside memory");
    memcpy(&memory[a], &v, 2);
  }

  void fail(const std::string& m) {
    if (!error) message = m;
    error = true;
  }

  void run(const std::vector<uint32_t>& cs) {
    size_t i = 0;
    while (i < cs.size() && !error) {
      const uint32_t d = cs[i];
      const uint32_t client = d >> 29;
      if (client == 0) {   // MI
        const uint32_t op = (d >> 23) & 0x3f;
        if (op == 0 || op == 4 || op == 0x0a) {   // MI_NOOP, MI_FLUSH, MI_BATCH_BUFFER_END
          ++i;
          continue;
        }
        return fail("unknown MI command");
      }
      if (client != 3) return fail("unknown client");
      const uint32_t opcode = (d >> 24) & 0x1f;
      size_t len = 1;
      if (opcode == 0x1d) {
        const uint32_t sub = (d >> 16) & 0xff;
        const uint32_t l = sub == 0x03 ? (d & 0x3f) : sub == 0x04 ? (d & 0xf) : (d & 0xff);
        len = l + 2;
      } else if (opcode == 0x1f) {
        len = (d & 0x3ffff) + 2;
      }
      if (i + len > cs.size()) return fail("packet runs past the stream");
      packet(&cs[i], len);
      i += len;
    }
  }

 private:
  static bool bit(uint32_t d, int b) { return (d >> b) & 1u; }
  // A pair of 4.1: modify enable at `hi`, value at `hi - 1`. Returns whether it was modified; sets *v.
  static void pair(uint32_t d, int hi, bool* v) {
    if (bit(d, hi)) *v = bit(d, hi - 1);
  }

  void vertex_bits_s3(uint32_t s3) {
    has_point_width = bit(s3, 12);
    has_spec = bit(s3, 11);
    has_diffuse = bit(s3, 10);
    if (bit(s3, 9)) fail("depth offset in the vertex");
    position = (s3 >> 6) & 7;
  }

  void blend_op_packet(uint32_t d) {
    const uint32_t st = (d >> 20) & 3, pipe = (d >> 18) & 3;
    if (pipe == 2) return;   // the kill pipe is not modelled; nothing in the tests draws with it
    PipeState& p = stage[st].pipe[pipe];
    if (bit(d, 17)) p.accumulate = bit(d, 15);
    if (bit(d, 8)) {
      p.scale = (d >> 9) & 3;
      stage[st].last = bit(d, 7);
      p.op = d & 0x1f;   // "low bits"
      if (pipe == 0) stage[st].last = bit(d, 7);
    }
  }
  void blend_arg_packet(uint32_t d) {
    const uint32_t st = (d >> 20) & 3, pipe = (d >> 18) & 3;
    if (pipe == 2 || !bit(d, 6)) return;
    Arg& a = stage[st].pipe[pipe].arg[(d >> 15) & 3];
    a.replicate = bit(d, 5);
    a.invert = bit(d, 4);
    a.source = d & 0xf;
  }
  // The compact words (4.3).
  void compact_stage(uint32_t n, uint32_t c, uint32_t a) {
    StageState& s = stage[n];
    s.last = bit(c, 31);
    PipeState& pc = s.pipe[0];
    pc.scale = (c >> 29) & 3;
    pc.op = (c >> 25) & 0xf;
    pc.accumulate = bit(c, 24);
    pc.arg[2] = {(c >> 12) & 0xf, bit(c, 16), bit(c, 17)};
    pc.arg[1] = {(c >> 6) & 0xf, bit(c, 10), bit(c, 11)};
    PipeState& pa = s.pipe[1];
    if (bit(a, 31)) fail("counter stage");
    pa.scale = (a >> 29) & 3;
    pa.op = (a >> 25) & 0xf;
    pa.accumulate = bit(a, 24);
    pa.arg[2] = {(a >> 12) & 0xf, bit(a, 16), false};
    pa.arg[1] = {(a >> 6) & 0xf, bit(a, 10), false};
  }

  void packet(const uint32_t* p, size_t len) {
    const uint32_t d = p[0];
    const uint32_t opcode = (d >> 24) & 0x1f;
    switch (opcode) {
      case 0x02:   // Modes 3
      case 0x05:   // VFT0
        if (opcode == 0x05) {
          has_point_width = bit(d, 12);
          coord_count = (d >> 8) & 7;
          has_spec = bit(d, 7);
          has_diffuse = bit(d, 6);
          if (bit(d, 5)) fail("depth offset in the vertex");
          position = (d >> 1) & 7;
        }
        return;
      case 0x03:   // Enables 1
        pair(d, 23, &logic_op);
        pair(d, 21, &stencil);
        pair(d, 7, &fog);
        pair(d, 5, &alpha_test);
        pair(d, 3, &blend);
        pair(d, 1, &depth_test);
        return;
      case 0x04:   // Enables 2
        if (bit(d, 10)) write_mask = (d >> 4) & 0xf;
        pair(d, 3, &color_write);
        return;
      case 0x06: case 0x07: case 0x08: case 0x09: case 0x0b: case 0x0c: case 0x0f: case 0x15: case 0x16: return;
      case 0x0a: vft1 = d & 0xff; return;
      case 0x0d: blend_op_packet(d); return;
      case 0x0e: blend_arg_packet(d); return;
      case 0x1c: {
        const uint32_t sub = (d >> 19) & 0x1f;
        if (sub == 0x01) {
          CoordState& c = coord[(d >> 16) & 7 & 3];
          if (bit(d, 15)) {
            c.normalized = bit(d, 14);
            c.type = (d >> 11) & 7;
          }
          if (bit(d, 7)) c.v = (d >> 4) & 7;
          if (bit(d, 3)) c.u = d & 7;
        } else if (sub != 0x05 && sub != 0x0a && sub != 0x10) {
          fail("unknown 0x1c packet");
        }
        return;
      }
      case 0x1d: return state_packet(p, len);
      case 0x1f: return primitive(p, len);
      default: return fail("unknown 3D packet");
    }
  }

  void state_packet(const uint32_t* p, size_t len) {
    const uint32_t sub = (p[0] >> 16) & 0xff;
    switch (sub) {
      case 0x01: global_factor = p[1]; return;
      case 0x02: case 0x80 + 3: case 0x88: case 0x89: case 0x8b: case 0x8c: case 0x8d: case 0x98: case 0x99: case 0x9a: case 0x81: return;
      case 0x80:   // drawing rectangle (Gen3 layout)
        rect_min_x = p[2] & 0xffff;
        rect_min_y = p[2] >> 16;
        rect_max_x = p[3] & 0xffff;
        rect_max_y = p[3] >> 16;
        origin_x = p[4] & 0xffff;
        origin_y = p[4] >> 16;
        return;
      case 0x85: dest_vars = p[1]; return;
      case 0x8e:
        if (((p[1] >> 24) & 0xf) == 3) {
          color_info = p[1];
          color_address = p[2];
          color_pitch = p[1] & 0x3ffc;
          have_color = true;
        }
        return;
      case 0x90: case 0x91: case 0x92: case 0x93: stage_factor[sub - 0x90] = p[1]; return;
      case 0x04: {   // S2, S3, S7, S8
        size_t k = 1;
        for (uint32_t n = 0; n < 9; ++n) {
          if (!bit(p[0], 4 + n)) continue;
          if (k >= len) return fail("immediate 1 shorter than its mask");
          const uint32_t s = p[k++];
          if (n == 2) coord_count = (s >> 12) & 7;
          else if (n == 3) vertex_bits_s3(s);
          else if (n == 7) logic_op = bit(s, 0);
          else if (n == 8) {
            alpha_test = bit(s, 31);
            depth_test = bit(s, 19);
            blend = bit(s, 15);
            color_write = bit(s, 2);
          } else return fail("immediate 1 word not used on Gen2");
        }
        if (k != len) fail("immediate 1 length does not match its mask");
        return;
      }
      case 0x03: {
        size_t k = 1;
        if (bit(p[0], 6)) global_factor = p[k++];
        for (uint32_t n = 0; n < 4; ++n)
          if (bit(p[0], 7 + n)) {
            if (k + 2 > len) return fail("immediate 2 shorter than its mask");
            compact_stage(n, p[k], p[k + 1]);
            k += 2;
          }
        for (uint32_t n = 0; n < 4; ++n)
          if (bit(p[0], 11 + n)) {
            if (k + 5 > len) return fail("immediate 2 shorter than its mask");
            for (uint32_t j = 0; j < 5; ++j) map[n].s[j] = p[k + j];
            map[n].loaded = true;
            k += 5;
          }
        if (k != len) fail("immediate 2 length does not match its mask");
        return;
      }
      default: return fail("unknown 0x1d packet");
    }
  }

  // ---- drawing ----
  Color sample(uint32_t unit, float u, float v) {
    const Map& m = map[unit];
    if (!m.loaded) {
      fail("sampling a map that was not loaded");
      return {};
    }
    const uint32_t width = ((m.s[1] >> 10) & 0x7ff) + 1, height = ((m.s[1] >> 21) & 0x7ff) + 1;
    const uint32_t pitch = ((m.s[2] >> 21) + 1) * 4;
    const uint32_t surface = (m.s[1] >> 6) & 7, texel = (m.s[1] >> 3) & 7;
    if (m.s[1] & 2u) {
      fail("tiled maps are not modelled");
      return {};
    }
    const CoordState& c = coord[unit];
    float x = c.normalized ? u * width : u, y = c.normalized ? v * height : v;
    int32_t ix = static_cast<int32_t>(floorf(x)), iy = static_cast<int32_t>(floorf(y));
    auto address = [&](int32_t* i, uint32_t size, uint32_t mode) -> bool {
      if (*i >= 0 && *i < static_cast<int32_t>(size)) return true;
      switch (mode) {
        case 0: *i = ((*i % static_cast<int32_t>(size)) + static_cast<int32_t>(size)) % static_cast<int32_t>(size); return true;
        case 2: *i = *i < 0 ? 0 : static_cast<int32_t>(size) - 1; return true;
        case 4: return false;   // border
        default: fail("address mode not modelled"); return false;
      }
    };
    if (!address(&ix, width, c.u) || !address(&iy, height, c.v)) return unpack_argb(m.s[4]);
    const uint64_t base = m.s[0] & ~3u;
    if (surface == 3) {
      const uint32_t t = read32(base + uint64_t(iy) * pitch + uint64_t(ix) * 4);
      switch (texel) {
        case 0: return unpack_argb(t);
        case 1: return unpack_argb((t & 0xff00ff00u) | ((t & 0xff) << 16) | ((t >> 16) & 0xff));
        case 2: return unpack_argb(t | 0xff000000u);
        case 3: return unpack_argb((t & 0x0000ff00u) | ((t & 0xff) << 16) | ((t >> 16) & 0xff) | 0xff000000u);
        default: break;
      }
    } else if (surface == 2) {
      const uint32_t t = read16(base + uint64_t(iy) * pitch + uint64_t(ix) * 2);
      switch (texel) {
        case 0: return {((t >> 11) & 31) / 31.0f, ((t >> 5) & 63) / 63.0f, (t & 31) / 31.0f, 1.0f};
        case 1: return {((t >> 10) & 31) / 31.0f, ((t >> 5) & 31) / 31.0f, (t & 31) / 31.0f, (t >> 15) ? 1.0f : 0.0f};
        case 2: return {((t >> 8) & 15) / 15.0f, ((t >> 4) & 15) / 15.0f, (t & 15) / 15.0f, ((t >> 12) & 15) / 15.0f};
        case 3: return {(t & 0xff) / 255.0f, (t & 0xff) / 255.0f, (t & 0xff) / 255.0f, (t >> 8) / 255.0f};
        default: break;
      }
    } else if (surface == 1) {
      const float t = memory[base + uint64_t(iy) * pitch + uint64_t(ix)] / 255.0f;
      switch (texel) {
        case 0: return {t, t, t, t};
        case 1: return {t, t, t, 1.0f};
        case 4: return {0, 0, 0, t};
        default: break;
      }
    }
    fail("texel format not modelled");
    return {};
  }

  float arg_value(const Arg& a, bool alpha_pipe, int channel, const Color& diffuse, const Color& current, const Color (&texels)[4],
                  uint32_t st) {
    Color c;
    switch (a.source) {
      case 0: c = {1, 1, 1, 1}; break;
      case 1: c = unpack_argb(global_factor); break;
      case 3: c = diffuse; break;
      case 4: c = {0, 0, 0, 0}; break;   // no specular in the modelled draws
      case 5: c = current; break;
      case 6: case 7: case 8: case 9: c = texels[a.source - 6]; break;
      case 0xe: c = unpack_argb(stage_factor[st]); break;
      default: fail("blend source not modelled"); break;
    }
    float v = alpha_pipe || a.replicate ? c.a : (channel == 0 ? c.r : channel == 1 ? c.g : c.b);
    return a.invert ? 1.0f - v : v;
  }

  float combine(const PipeState& p, bool alpha_pipe, int channel, const Color& diffuse, const Color& current, const Color (&texels)[4],
                uint32_t st, const float (*dot)) {
    auto A = [&](int slot) { return arg_value(p.arg[slot], alpha_pipe, channel, diffuse, current, texels, st); };
    float r = 0;
    switch (p.op) {
      case 1: r = A(1); break;
      case 2: r = A(2); break;
      case 3: r = A(1) * A(2); break;
      case 6: r = A(1) + A(2); break;
      case 7: r = A(1) + A(2) - 0.5f; break;
      case 8: r = A(1) * A(0) + A(2) * (1.0f - A(0)); break;
      case 0xa: r = A(1) - A(2); break;
      case 0xb: case 0xc: r = *dot; break;
      default: fail("blend operation without a formula"); break;
    }
    r *= static_cast<float>(1u << p.scale);
    return r < 0 ? 0 : r > 1 ? 1 : r;
  }

  float dot_of(const PipeState& p, bool alpha_pipe, const Color& diffuse, const Color& current, const Color (&texels)[4], uint32_t st) {
    const int channels = p.op == 0xc ? 4 : 3;
    float sum = 0;
    for (int ch = 0; ch < channels; ++ch) {
      // Channel 3 is alpha: read the arguments' alpha.
      Arg a1 = p.arg[1], a2 = p.arg[2];
      if (ch == 3) a1.replicate = a2.replicate = true;
      const int c = ch == 3 ? 0 : ch;
      sum += (arg_value(a1, alpha_pipe, c, diffuse, current, texels, st) - 0.5f) *
             (arg_value(a2, alpha_pipe, c, diffuse, current, texels, st) - 0.5f);
    }
    return 4.0f * sum;
  }

 public:
  // The colour the stages produce for one fragment.
  Color shade(const Color& diffuse, const Color (&texels)[4]) {
    Color current = diffuse;
    for (uint32_t st = 0; st < 4; ++st) {
      const StageState& s = stage[st];
      Color out;
      float cdot = 0, adot = 0;
      if (s.pipe[0].op == 0xb || s.pipe[0].op == 0xc) cdot = dot_of(s.pipe[0], false, diffuse, current, texels, st);
      if (s.pipe[1].op == 0xb || s.pipe[1].op == 0xc) adot = dot_of(s.pipe[1], true, diffuse, current, texels, st);
      out.r = combine(s.pipe[0], false, 0, diffuse, current, texels, st, &cdot);
      out.g = combine(s.pipe[0], false, 1, diffuse, current, texels, st, &cdot);
      out.b = combine(s.pipe[0], false, 2, diffuse, current, texels, st, &cdot);
      out.a = combine(s.pipe[1], true, 3, diffuse, current, texels, st, &adot);
      if (s.pipe[0].accumulate || s.pipe[1].accumulate) fail("accumulator not modelled");
      current = out;
      if (s.last) return current;
    }
    fail("no last stage");
    return current;
  }

 private:
  void write_pixel(uint32_t x, uint32_t y, const Color& c) {
    const uint32_t format = (dest_vars >> 8) & 0xf;
    if (color_info & (1u << 22)) return fail("tiled colour buffers are not modelled");
    uint32_t keep_mask = 0;   // bits of the old pixel to keep
    uint32_t value = 0;
    switch (format) {
      case 3: {
        value = pack_argb(c);
        if (write_mask & 8) keep_mask |= 0xff000000u;
        if (write_mask & 4) keep_mask |= 0x00ff0000u;
        if (write_mask & 2) keep_mask |= 0x0000ff00u;
        if (write_mask & 1) keep_mask |= 0x000000ffu;
        const uint64_t a = uint64_t(color_address) + uint64_t(y) * color_pitch + uint64_t(x) * 4;
        return write32(a, (read32(a) & keep_mask) | (value & ~keep_mask));
      }
      case 2: case 8: case 9: {
        auto q = [](float v, uint32_t max) { return static_cast<uint32_t>((v < 0 ? 0 : v > 1 ? 1 : v) * max + 0.5f); };
        if (format == 2) value = (q(c.r, 31) << 11) | (q(c.g, 63) << 5) | q(c.b, 31);
        if (format == 9) value = (q(c.a, 1) << 15) | (q(c.r, 31) << 10) | (q(c.g, 31) << 5) | q(c.b, 31);
        if (format == 8) value = (q(c.a, 15) << 12) | (q(c.r, 15) << 8) | (q(c.g, 15) << 4) | q(c.b, 15);
        if (write_mask != 0) return fail("write mask on 16-bit buffers not modelled");
        return write16(uint64_t(color_address) + uint64_t(y) * color_pitch + uint64_t(x) * 2, static_cast<uint16_t>(value));
      }
      default: return fail("colour format not modelled");
    }
  }

  void primitive(const uint32_t* p, size_t len) {
    const uint32_t type = (p[0] >> 18) & 0x1f;
    if (type != 7) return fail("only rectangle lists are modelled");
    if (blend || depth_test || alpha_test || fog || stencil || logic_op) unmodelled = true;
    if (!have_color) return fail("no colour buffer");
    if (position != 3) return fail("only XY positions are modelled");
    uint32_t vdw = 2 + has_point_width + has_diffuse + has_spec;
    uint32_t coord_dw[4] = {};
    for (uint32_t k = 0; k < coord_count; ++k) {
      const uint32_t f = (vft1 >> (2 * k)) & 3;
      coord_dw[k] = f == 0 ? 2 : f == 1 ? 3 : f == 2 ? 4 : 1;
      vdw += coord_dw[k];
    }
    const size_t n = len - 1;
    if (n % (3 * vdw) != 0) return fail("vertex data is not whole rectangles");
    for (size_t r = 0; r < n / (3 * vdw); ++r) {
      const uint32_t* v = p + 1 + r * 3 * vdw;
      auto f = [](uint32_t u) {
        float x;
        memcpy(&x, &u, 4);
        return x;
      };
      struct V {
        float x, y;
        uint32_t diffuse;
        float t[4][4];
      } vx[3] = {};
      for (int k = 0; k < 3; ++k) {
        const uint32_t* q = v + k * vdw;
        uint32_t i = 0;
        vx[k].x = f(q[i++]);
        vx[k].y = f(q[i++]);
        if (has_point_width) ++i;
        if (has_diffuse) vx[k].diffuse = q[i++];
        if (has_spec) ++i;
        for (uint32_t s = 0; s < coord_count; ++s)
          for (uint32_t c = 0; c < coord_dw[s]; ++c) vx[k].t[s][c] = f(q[i++]);
      }
      // 7: v0 bottom-right, v1 bottom-left, v2 top-left.
      const float x1 = vx[1].x, x2 = vx[0].x, y1 = vx[2].y, y2 = vx[0].y;
      if (vx[2].x != x1 || vx[1].y != y2) return fail("not an axis-aligned rectangle");
      ++rectangles;
      const Color diffuse = unpack_argb(vx[0].diffuse);
      for (uint32_t py = rect_min_y; py <= rect_max_y; ++py)
        for (uint32_t px = rect_min_x; px <= rect_max_x; ++px) {
          const float cx = static_cast<float>(px) - static_cast<float>(origin_x) + 0.5f;
          const float cy = static_cast<float>(py) - static_cast<float>(origin_y) + 0.5f;
          if (cx < x1 || cx >= x2 || cy < y1 || cy >= y2) continue;
          Color texels[4];
          for (uint32_t s = 0; s < coord_count && s < 4; ++s) {
            const float fx = (cx - x1) / (x2 - x1), fy = (cy - y1) / (y2 - y1);
            const float u = vx[1].t[s][0] + fx * (vx[0].t[s][0] - vx[1].t[s][0]);
            const float vv = vx[2].t[s][1] + fy * (vx[0].t[s][1] - vx[2].t[s][1]);
            texels[s] = sample(s, u, vv);
          }
          const Color c = shade(diffuse, texels);
          if (color_write) write_pixel(px, py, c);
          ++pixels;
        }
    }
  }
};

}  // namespace fake_gen2
