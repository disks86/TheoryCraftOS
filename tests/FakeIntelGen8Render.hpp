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

// A model of the Broadwell 3D pipeline for host tests (checklist G7): it walks a render batch the way the command streamer would, keeps
// the state each command of docs/Hardware/Intel/Gen8Broadwell.md section 11 (fields from the Commands and Structures companions, through
// the generated IntelGen8Packets.hpp) sets, and at each 3DPRIMITIVE runs the draw through the fixed functions and the kernels, writing
// pixels into GPU (GGTT) memory:
//  - STATE_BASE_ADDRESS (surface, dynamic and instruction bases), PIPELINE_SELECT (3D only), INSTPM bit 6 through MI_LOAD_REGISTER_IMM
//    (11.2 step 4: buffer 0 of 3DSTATE_CONSTANT_xS absolute, else an offset from the dynamic state base);
//  - vertex fetch: VERTEX_BUFFER_STATE (pitch, size: zeros past it), VERTEX_ELEMENT_STATE with the component controls, the formats
//    R32 to R32G32B32A32 FLOAT / UINT / SINT and R8G8B8A8_UNORM, 3DSTATE_VF_INSTANCING (step rate), 3DSTATE_VF_SGVS (VertexID: the
//    vertex's index after the base vertex; InstanceID: the instance number from 0, an assumption the status file records), the index
//    buffer (byte, word, dword), the base vertex, 3DSTATE_VF_TOPOLOGY (lists, strips and fans of triangles);
//  - the vertex stage: the SIMD8 VS kernel (ExecutionUnitIsa 11.12.1: r0, r1 the URB handles, the push constants from the dispatch GRF
//    start, then four registers per element) on the EU model of FakeIntelEuShaderMachine.hpp, the VUE from its URB writes (slot 0 the
//    header, slot 1 the position), 3DSTATE_URB_VS checked to hold the entry the VS writes;
//  - CLIP (trivial reject against the clip volume, D3D or OpenGL z; a primitive with a vertex at W <= 0 that is not rejected fails the
//    model: real clipping is not modelled), the perspective divide, the SF_CLIP_VIEWPORT transform; clipping to the viewport extents (the
//    XY clip test), the depth clip of 3DSTATE_RASTER and the depth clamp to the CC_VIEWPORT range as per-pixel tests (what geometric
//    clipping leaves for W > 0);
//  - culling by RASTER's cull mode and front winding, the winding judged in window coordinates with row 0 at the top;
//  - the rasteriser: pixel centres at +0.5, the top-left rule, the drawing rectangle, the scissor rectangle (inclusive);
//  - SBE and SBE_SWIZ: the read offset, each attribute's source (relative to the read offset) or its constant override (0000, 0001,
//    1110, 1111), constant interpolation from the provoking vertex of SF;
//  - the pixel stage: SIMD8 PS kernels, two subspans a thread (the payload of 11.12.5: r0, r1 with the subspans and the pixel mask, the
//    barycentric registers of the perspective and linear pixel modes, source depth and W, push constants at the dispatch GRF start, then
//    two setup registers per attribute), with a sampler for the SIMD8 sample, sample_b and sample_l messages that reads the bound
//    RENDER_SURFACE_STATE and SAMPLER_STATE (linear, X and Y tiling, the mip layout of the Formats companion with HALIGN/VALIGN 4,
//    nearest and linear filters and mip filters, the wrap modes, the float border colour, the LOD from the subspan's derivatives);
//  - the output merger: the render target write's binding table entry and BLEND_STATE entry, the blend factors and functions, the colour
//    clamps and write disables, COLOR_CALC_STATE's constant colour, B8G8R8A8 / R8G8B8A8 UNORM (and their sRGB forms) in linear, X- or
//    Y-tiled memory;
//  - depth: a Y-tiled D32_FLOAT buffer in memory, the test and the write of 3DSTATE_WM_DEPTH_STENCIL, early unless the kernel kills or
//    computes depth.
// Everything else that would change a pixel (stencil, multisampling, the HS/DS/GS stages, stream output, lines and points, SIMD16 and
// SIMD32 pixel kernels, logic ops, dual-source blending, alpha test and alpha to coverage, HiZ) fails the run with a message.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "FakeIntelEuShaderMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Packets.hpp"

namespace fake_gen8_render {

using fake_intel_eu_shader::Machine;
using fake_intel_eu_shader::Placed;
namespace eu = hardware::intel_eu;
namespace g8 = hardware::intel_gen8;
namespace pkt = hardware::intel_gen8::pkt;
namespace fmt = hardware::intel_gen8::fmt;

inline float as_float(uint32_t bits) {
  float f;
  memcpy(&f, &bits, 4);
  return f;
}
inline uint32_t as_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
inline float linear_to_srgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f; }

struct Vec4 {
  float v[4] = {0, 0, 0, 0};
};

// Byte offsets in tiled memory (Gen8: no bit-6 swizzling). Tile modes as RENDER_SURFACE_STATE names them: 0 linear, 2 X, 3 Y.
inline bool tiled_offset(uint32_t tile_mode, uint32_t pitch, uint32_t x_bytes, uint32_t y, uint64_t* out) {
  if (tile_mode == 0) {
    *out = uint64_t(y) * pitch + x_bytes;
    return true;
  }
  if (tile_mode == 2) {   // X: 512 bytes x 8 rows, rows of bytes
    if (pitch % 512u) return false;
    *out = (uint64_t(y / 8u) * (pitch / 512u) + x_bytes / 512u) * 4096u + (y % 8u) * 512u + x_bytes % 512u;
    return true;
  }
  if (tile_mode == 3) {   // Y: 128 bytes x 32 rows, columns of 16-byte OWords
    if (pitch % 128u) return false;
    *out = (uint64_t(y / 32u) * (pitch / 128u) + x_bytes / 128u) * 4096u + ((x_bytes % 128u) / 16u) * 512u + (y % 32u) * 16u + x_bytes % 16u;
    return true;
  }
  return false;
}

class Render {
 public:
  // The host bytes of a GGTT address, valid to the end of its 4 KiB page; nullptr where nothing is mapped.
  using Host = std::function<uint8_t*(uint64_t)>;
  explicit Render(Host host) : host_(std::move(host)), m_(eu::Generation::Gen8) { traits_ = eu::default_device_traits(eu::Generation::Gen8); }

  std::string error;
  struct Stats {
    uint32_t draws = 0, vs_threads = 0, ps_threads = 0, pixels = 0, depth_rejected = 0, culled = 0, clip_rejected = 0, samples = 0;
    uint32_t pipe_controls = 0;
  } stats;

  // A whole batch (for tests that run the frame encoder without the GT model): until MI_BATCH_BUFFER_END.
  bool run_batch(uint64_t address, uint32_t max_dwords = 1u << 20) {
    uint64_t at = address;
    for (uint32_t used = 0; used < max_dwords;) {
      uint32_t dw0 = 0;
      if (!read(at, &dw0, 4)) return fail("the batch is not mapped");
      if (dw0 == 0x05000000u) return true;
      const uint32_t n = length_of(dw0);
      if (!command(at, n)) return false;
      at += 4u * n;
      used += n;
    }
    return fail("the batch does not end");
  }

  static uint32_t length_of(uint32_t dw0) {
    const uint32_t type = dw0 >> 29;
    if (type == 0) {
      const uint32_t opcode = (dw0 >> 23) & 0x3F;
      if (opcode < 0x10) return 1u;
      return (dw0 & (opcode == 0x22 ? 0xFFu : 0x3Fu)) + 2u;
    }
    if (type == 3 && ((dw0 >> 24) == 0x68 || (dw0 >> 24) == 0x69)) return 1;   // the single-dword commands: VF_STATISTICS, PIPELINE_SELECT
    return (dw0 & 0xFFu) + 2u;
  }

  // One command of `n` dwords at `at`.
  bool command(uint64_t at, uint32_t n) {
    std::vector<uint32_t> c(n);
    if (!read(at, c.data(), 4u * n)) return fail("a command outside GPU memory");
    const uint32_t type = c[0] >> 29;
    if (type == 0) {
      const uint32_t opcode = (c[0] >> 23) & 0x3F;
      if (opcode == 0x22)
        for (uint32_t i = 1; i + 1 < n; i += 2)
          if (c[i] == 0x20C0u) instpm_ = (instpm_ & ~(c[i + 1] >> 16)) | (c[i + 1] & (c[i + 1] >> 16));
      return true;
    }
    if (type != 3) return fail("a command of a type the render engine does not take");
    const uint32_t key = c[0] >> 16;
    if (key == 0x680b) return true;   // statistics
    if (key == 0x6904) {
      if ((c[0] & 3u) != 0) return fail("a pipeline other than 3D (GPGPU and media are not modelled)");
      return true;
    }
    if (key == 0x6101) return base_address(c);
    if (key == 0x7a00) {
      ++stats.pipe_controls;
      return true;
    }
    if (key == (pkt::c3dprimitive::kDw0 >> 16)) return draw(c);
    if (key == (pkt::c3dstate_vf_instancing::kDw0 >> 16)) {   // one element each: kept per element
      if (n != 3) return fail("3DSTATE_VF_INSTANCING of the wrong length");
      instancing_cmds_[uint32_t(field(ArrayView<const uint32_t>(c.data(), n), pkt::c3dstate_vf_instancing::kVertexElementIndex))] = c;
      return true;
    }
    state_[key] = std::move(c);
    return true;
  }

  // GPU memory, for the tests.
  bool read(uint64_t address, void* out, uint32_t bytes) {
    uint8_t* o = static_cast<uint8_t*>(out);
    while (bytes) {
      uint8_t* h = host_(address);
      if (!h) return false;
      const uint32_t in_page = 4096u - uint32_t(address & 4095u), n = bytes < in_page ? bytes : in_page;
      memcpy(o, h, n);
      o += n;
      address += n;
      bytes -= n;
    }
    return true;
  }
  bool write(uint64_t address, const void* in, uint32_t bytes) {
    const uint8_t* s = static_cast<const uint8_t*>(in);
    while (bytes) {
      uint8_t* h = host_(address);
      if (!h) return false;
      const uint32_t in_page = 4096u - uint32_t(address & 4095u), n = bytes < in_page ? bytes : in_page;
      memcpy(h, s, n);
      s += n;
      address += n;
      bytes -= n;
    }
    return true;
  }

 private:
  bool fail(const std::string& why) {
    if (error.empty()) error = why;
    return false;
  }

  // ---------------------------------------------------------------- state
  ArrayView<const uint32_t> st(uint32_t dw0) const {
    const auto f = state_.find(dw0 >> 16);
    if (f == state_.end()) return ArrayView<const uint32_t>();
    return ArrayView<const uint32_t>(f->second.data(), f->second.size());
  }
  bool has(uint32_t dw0) const { return state_.count(dw0 >> 16) != 0; }
  static uint64_t field(ArrayView<const uint32_t> d, pkt::Field f, uint32_t base = 0) {
    if (uint64_t(base) + f.bit + f.width > uint64_t(d.size()) * 32u) return 0;
    return g8::gen8_field(d, f, base);
  }
  static uint64_t address(ArrayView<const uint32_t> d, pkt::Field f, uint32_t base = 0) {
    if (uint64_t(base) + f.bit + f.width > uint64_t(d.size()) * 32u) return 0;
    return g8::gen8_field_address(d, pkt::Field{static_cast<uint16_t>(f.bit + base), f.width, f.kind, f.fraction});
  }
  static float ffield(ArrayView<const uint32_t> d, pkt::Field f, uint32_t base = 0) { return as_float(uint32_t(field(d, f, base))); }
  static double fixed(ArrayView<const uint32_t> d, pkt::Field f) {
    const uint64_t raw = field(d, f);
    if (f.kind == pkt::Kind::SFixed) {
      const int64_t s = int64_t(raw << (64 - f.width)) >> (64 - f.width);
      return double(s) / double(1u << f.fraction);
    }
    return double(raw) / double(1u << f.fraction);
  }
  bool dwords_at(uint64_t address, uint32_t n, std::vector<uint32_t>* out) {
    out->assign(n, 0);
    if (!read(address, out->data(), 4u * n)) return fail("state outside GPU memory");
    return true;
  }

  bool base_address(const std::vector<uint32_t>& c) {
    namespace s = pkt::state_base_address;
    const ArrayView<const uint32_t> d(c.data(), c.size());
    if (c.size() != 16) return fail("STATE_BASE_ADDRESS of the wrong length");
    if (field(d, s::kSurfaceStateBaseAddressModifyEnable)) surface_base_ = address(d, s::kSurfaceStateBaseAddress);
    if (field(d, s::kDynamicStateBaseAddressModifyEnable)) dynamic_base_ = address(d, s::kDynamicStateBaseAddress);
    if (field(d, s::kInstructionBaseAddressModifyEnable)) instruction_base_ = address(d, s::kInstructionBaseAddress);
    bases_ = true;
    return true;
  }

  // ---------------------------------------------------------------- kernels
  struct Kernel {
    std::vector<Placed> code;
    std::vector<int32_t> index;
  };
  const Kernel* kernel(uint64_t address) {
    auto found = kernels_.find(address);
    if (found != kernels_.end()) return &found->second;
    Kernel k;
    uint32_t at = 0;
    int64_t reach = 0;
    while (at < 64 * 1024) {
      uint64_t first = 0;
      if (!read(address + at, &first, 8)) {
        fail("a kernel outside GPU memory");
        return nullptr;
      }
      Placed p;
      p.offset = at;
      eu::Word128 w;
      if ((first >> 29) & 1u) {
        if (eu::expand(traits_, first, w) != eu::ExpandStatus::Ok) {
          fail("a compacted instruction that does not expand");
          return nullptr;
        }
        p.size = 8;
      } else {
        w.qw[0] = first;
        if (!read(address + at + 8, &w.qw[1], 8)) {
          fail("a kernel outside GPU memory");
          return nullptr;
        }
        p.size = 16;
      }
      if (eu::decode(traits_, w, p.inst) != eu::DecodeStatus::Ok) {
        fail("an instruction that does not decode");
        return nullptr;
      }
      const eu::Mnemonic op = p.inst.op;
      if (op == eu::Mnemonic::If || op == eu::Mnemonic::Else || op == eu::Mnemonic::Endif || op == eu::Mnemonic::Jmpi ||
          op == eu::Mnemonic::While) {
        const int64_t j = int64_t(at) + p.inst.jip, u = int64_t(at) + p.inst.uip;
        reach = j > reach ? j : reach;
        reach = u > reach ? u : reach;
      }
      k.code.push_back(p);
      at += p.size;
      const bool send = op == eu::Mnemonic::Send || op == eu::Mnemonic::Sendc;
      if (send && p.inst.send.eot && int64_t(at) > reach) break;
    }
    k.index.assign(at / 8u + 1u, -1);
    for (size_t i = 0; i < k.code.size(); ++i) k.index[k.code[i].offset / 8u] = int32_t(i);
    return &kernels_.emplace(address, std::move(k)).first->second;
  }

  void reset_machine() {
    Machine& m = m_;
    memset(m.grf, 0, sizeof(m.grf));
    memset(m.flag, 0, sizeof(m.flag));
    memset(m.acc, 0, sizeof(m.acc));
    memset(m.address, 0, sizeof(m.address));
    m.mask_stack.clear();
    m.dispatch = 0;
    m.rt_has_depth = false;
    m.jumps = 0;
    m.error = nullptr;
    m.executed = 0;
    m.fault = nullptr;
    m.ended = false;
    m.urb_count = m.rt_count = m.sampler_count = 0;
  }

  struct Stage {
    uint64_t binding_table = 0, samplers = 0;   // absolute
  };

  // The EU model's thread loop (Machine::run's Gen8 flow control), with the sampler messages answered from memory.
  bool run_thread(const Kernel& k, const Stage& stage, const char* what) {
    Machine& m = m_;
    for (uint32_t& w : m.wait) w = Machine::kActive;
    uint32_t ip = 0;
    while (!m.ended) {
      if (++m.executed > 200000) return fail(std::string(what) + ": the kernel does not end");
      const uint32_t slot = ip / 8u;
      if ((ip & 7u) != 0 || slot >= k.index.size() || k.index[slot] < 0) return fail(std::string(what) + ": execution left the kernel");
      const Placed& p = k.code[size_t(k.index[slot])];
      for (uint32_t c = 0; c < Machine::kChannels; ++c)
        if (m.wait[c] == ip) m.wait[c] = Machine::kActive;
      const eu::Instruction& in = p.inst;
      m.fault = &in;
      uint32_t next = ip + p.size;
      bool any = false;
      switch (in.op) {
        case eu::Mnemonic::Nop: case eu::Mnemonic::Sync: break;
        case eu::Mnemonic::If:
          for (uint32_t c = 0; c < Machine::kChannels; ++c) {
            if (!m.active(c)) continue;
            const bool pred = in.pred_control ? (m.flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv) : true;
            if (!pred) m.wait[c] = ip + uint32_t(in.jip);
            else any = true;
          }
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case eu::Mnemonic::Else:
          for (uint32_t c = 0; c < Machine::kChannels; ++c)
            if (m.active(c)) m.wait[c] = ip + uint32_t(in.uip);
          for (uint32_t c = 0; c < Machine::kChannels; ++c) any = any || (((m.dispatch >> c) & 1u) && m.wait[c] == next);
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case eu::Mnemonic::Endif:
          for (uint32_t c = 0; c < Machine::kChannels; ++c) any = any || m.active(c);
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case eu::Mnemonic::Send: case eu::Mnemonic::Sendc: {
          bool live[Machine::kChannels] = {};
          for (uint32_t c = 0; c < Machine::kChannels; ++c) live[c] = m.active(c);
          if (!m.send(in)) break;
          if (in.send.sfid == 2 && !sample(in, stage, live)) return false;
          break;
        }
        case eu::Mnemonic::Jmpi: {
          if (in.exec_size != 1 || in.pred_control > 1) return fail(std::string(what) + ": a JMPI other than one channel");
          const bool pred = in.pred_control ? (m.flag_bit(in.flag_nr, in.flag_subnr, m.first_channel(in)) != in.pred_inv) : true;
          if (pred) next = ip + uint32_t(in.jip);
          break;
        }
        default: (void)m.alu(in); break;
      }
      if (m.error) return fail(std::string(what) + ": " + m.error);
      ip = next;
    }
    for (uint32_t c = 0; c < Machine::kChannels; ++c)
      if (((m.dispatch >> c) & 1u) && m.wait[c] != Machine::kActive) return fail(std::string(what) + ": a channel still disabled at the end");
    return true;
  }

  // ---------------------------------------------------------------- surfaces and the sampler
  struct Surface {
    uint32_t type = 7, format = 0, tile = 0, width = 1, height = 1, pitch = 0, levels = 1, qpitch = 0;
    uint32_t halign = 4, valign = 4;
    uint64_t base = 0;
    uint32_t select[4] = {4, 5, 6, 7};
  };
  bool surface(uint64_t binding_table, uint32_t bti, Surface* out) {
    uint32_t entry = 0;
    if (!read(binding_table + 4u * bti, &entry, 4)) return fail("a binding table outside GPU memory");
    std::vector<uint32_t> d;
    if (!dwords_at(surface_base_ + (entry & ~63u), 16, &d)) return false;
    namespace rs = pkt::render_surface_state;
    const ArrayView<const uint32_t> v(d.data(), d.size());
    out->type = uint32_t(field(v, rs::kSurfaceType));
    out->format = uint32_t(field(v, rs::kSurfaceFormat));
    out->tile = uint32_t(field(v, rs::kTileMode));
    out->width = uint32_t(field(v, rs::kWidth)) + 1u;
    out->height = uint32_t(field(v, rs::kHeight)) + 1u;
    out->pitch = uint32_t(field(v, rs::kSurfacePitch)) + 1u;
    out->levels = uint32_t(field(v, rs::kMipCountLod)) + 1u;
    out->qpitch = uint32_t(field(v, rs::kSurfaceQPitch)) * 4u;
    out->base = address(v, rs::kSurfaceBaseAddress);
    const uint32_t ha = uint32_t(field(v, rs::kSurfaceHorizontalAlignment)), va = uint32_t(field(v, rs::kSurfaceVerticalAlignment));
    out->halign = 4u << ha;   // HALIGN 4, 8, 16
    out->valign = 4u << va;   // VALIGN 4, 8, 16
    out->select[0] = uint32_t(field(v, rs::kShaderChannelSelectRed));
    out->select[1] = uint32_t(field(v, rs::kShaderChannelSelectGreen));
    out->select[2] = uint32_t(field(v, rs::kShaderChannelSelectBlue));
    out->select[3] = uint32_t(field(v, rs::kShaderChannelSelectAlpha));
    if (field(v, rs::kSurfaceArray) || field(v, rs::kDepth) || field(v, rs::kNumberOfMultisamples) || field(v, rs::kAuxiliarySurfaceMode))
      return fail("an array, multisampled or auxiliary surface (not modelled)");
    if (out->type != 1 && out->type != 7) return fail("a surface type other than 2D or null (not modelled)");
    return true;
  }
  static uint32_t bytes_per_pixel(uint32_t format) {
    switch (format) {
      case fmt::kB8g8r8a8Unorm: case fmt::kB8g8r8a8UnormSrgb: case fmt::kR8g8b8a8Unorm: case fmt::kR8g8b8a8UnormSrgb: return 4;
      case fmt::kR32g32b32a32Float: return 16;
      default: return 0;
    }
  }
  // The origin of mip level `level` in the Formats companion's 2D layout: level 1 below level 0, levels 2 and on to the right of
  // level 1, every size padded to the alignment.
  static void level_origin(const Surface& s, uint32_t level, uint32_t* x, uint32_t* y) {
    const auto pad = [](uint32_t v, uint32_t a) { return (v + a - 1u) / a * a; };
    *x = 0;
    *y = 0;
    if (level == 0) return;
    *y = pad(s.height, s.valign);
    uint32_t w1 = s.width >> 1 ? s.width >> 1 : 1u;
    for (uint32_t l = 2; l <= level; ++l) {
      if (l == 2) *x = pad(w1, s.halign);
      else {
        const uint32_t h = (s.height >> (l - 1)) ? (s.height >> (l - 1)) : 1u;
        *y += pad(h, s.valign);
      }
    }
  }
  bool texel_address(const Surface& s, uint32_t level, uint32_t x, uint32_t y, uint64_t* out) {
    uint32_t ox = 0, oy = 0;
    level_origin(s, level, &ox, &oy);
    uint64_t off = 0;
    if (!tiled_offset(s.tile, s.pitch, (ox + x) * bytes_per_pixel(s.format), oy + y, &off)) return fail("a tiled surface with a bad pitch");
    *out = s.base + off;
    return true;
  }
  bool load_pixel(const Surface& s, uint32_t level, uint32_t x, uint32_t y, Vec4* out) {
    uint64_t a = 0;
    if (!texel_address(s, level, x, y, &a)) return false;
    if (s.format == fmt::kR32g32b32a32Float) {
      float f[4];
      if (!read(a, f, 16)) return fail("a texel outside GPU memory");
      for (uint32_t c = 0; c < 4; ++c) out->v[c] = f[c];
      return true;
    }
    uint8_t b[4];
    if (!read(a, b, 4)) return fail("a texel outside GPU memory");
    const bool bgra = s.format == fmt::kB8g8r8a8Unorm || s.format == fmt::kB8g8r8a8UnormSrgb;
    const bool srgb = s.format == fmt::kB8g8r8a8UnormSrgb || s.format == fmt::kR8g8b8a8UnormSrgb;
    const uint8_t r = bgra ? b[2] : b[0], bl = bgra ? b[0] : b[2];
    const float rgba[4] = {r / 255.0f, b[1] / 255.0f, bl / 255.0f, b[3] / 255.0f};
    for (uint32_t c = 0; c < 4; ++c) out->v[c] = srgb && c < 3 ? srgb_to_linear(rgba[c]) : rgba[c];
    return true;
  }
  bool store_pixel(const Surface& s, uint32_t x, uint32_t y, const float* rgba) {
    uint64_t a = 0;
    if (!texel_address(s, 0, x, y, &a)) return false;
    const bool bgra = s.format == fmt::kB8g8r8a8Unorm || s.format == fmt::kB8g8r8a8UnormSrgb;
    const bool srgb = s.format == fmt::kB8g8r8a8UnormSrgb || s.format == fmt::kR8g8b8a8UnormSrgb;
    uint8_t q[4];
    for (uint32_t c = 0; c < 4; ++c) {
      const float v = srgb && c < 3 ? linear_to_srgb(clamp01(rgba[c])) : clamp01(rgba[c]);
      q[c] = static_cast<uint8_t>(floorf(v * 255.0f + 0.5f));
    }
    const uint8_t b[4] = {bgra ? q[2] : q[0], q[1], bgra ? q[0] : q[2], q[3]};
    if (!write(a, b, 4)) return fail("a render target outside GPU memory");
    return true;
  }

  struct SamplerState {
    uint32_t min = 0, mag = 0, mip = 0, wrap[3] = {};
    float bias = 0, min_lod = 0, max_lod = 14;
    Vec4 border;
  };
  bool sampler_state(uint64_t table, uint32_t index, SamplerState* out) {
    namespace s = pkt::sampler_state;
    std::vector<uint32_t> d;
    if (!dwords_at(table + 16u * index, 4, &d)) return false;
    const ArrayView<const uint32_t> v(d.data(), 4);
    if (field(v, s::kSamplerDisable)) return fail("a disabled sampler");
    out->min = uint32_t(field(v, s::kMinModeFilter));
    out->mag = uint32_t(field(v, s::kMagModeFilter));
    out->mip = uint32_t(field(v, s::kMipModeFilter));
    if (out->min > 1 || out->mag > 1) return fail("an anisotropic or mono filter (not modelled)");
    out->wrap[0] = uint32_t(field(v, s::kTcxAddressControlMode));
    out->wrap[1] = uint32_t(field(v, s::kTcyAddressControlMode));
    out->wrap[2] = uint32_t(field(v, s::kTczAddressControlMode));
    out->bias = float(fixed(v, s::kTextureLodBias));
    out->min_lod = float(fixed(v, s::kMinLod));
    out->max_lod = float(fixed(v, s::kMaxLod));
    const uint64_t border = address(v, s::kBorderColorPointer);
    std::vector<uint32_t> b;
    if (!dwords_at(dynamic_base_ + border, 4, &b)) return false;
    for (uint32_t c = 0; c < 4; ++c) out->border.v[c] = as_float(b[c]);
    return true;
  }
  // Coordinate `i` on an axis of `size` texels under a wrap mode; false: the border colour.
  bool wrap(uint32_t mode, int32_t i, uint32_t size, uint32_t* out) {
    const int32_t n = int32_t(size);
    switch (mode) {
      case 0: *out = uint32_t(((i % n) + n) % n); return true;                                    // WRAP
      case 1: {                                                                                       // MIRROR
        const int32_t p = ((i % (2 * n)) + 2 * n) % (2 * n);
        *out = uint32_t(p < n ? p : 2 * n - 1 - p);
        return true;
      }
      case 2: *out = uint32_t(i < 0 ? 0 : (i >= n ? n - 1 : i)); return true;                     // CLAMP
      case 4: if (i < 0 || i >= n) return false; *out = uint32_t(i); return true;                 // CLAMP_BORDER
      case 5: {                                                                                       // MIRROR_ONCE
        const int32_t a = i < 0 ? -i - 1 : i;
        *out = uint32_t(a >= n ? n - 1 : a);
        return true;
      }
      default: fail("a texture coordinate mode the model does not have"); return false;
    }
  }
  bool texel(const Surface& s, const SamplerState& ss, uint32_t level, int32_t x, int32_t y, Vec4* out) {
    const uint32_t w = (s.width >> level) ? (s.width >> level) : 1u, h = (s.height >> level) ? (s.height >> level) : 1u;
    uint32_t tx = 0, ty = 0;
    if (!wrap(ss.wrap[0], x, w, &tx) || !wrap(ss.wrap[1], y, h, &ty)) {
      if (!error.empty()) return false;
      *out = ss.border;
      return true;
    }
    return load_pixel(s, level, tx, ty, out);
  }
  bool filter_level(const Surface& s, const SamplerState& ss, uint32_t level, bool linear, float u, float v, Vec4* out) {
    const uint32_t w = (s.width >> level) ? (s.width >> level) : 1u, h = (s.height >> level) ? (s.height >> level) : 1u;
    const float x = u * float(w), y = v * float(h);
    if (!linear) return texel(s, ss, level, int32_t(floorf(x)), int32_t(floorf(y)), out);
    const float fx = x - 0.5f, fy = y - 0.5f;
    const int32_t x0 = int32_t(floorf(fx)), y0 = int32_t(floorf(fy));
    const float ax = fx - float(x0), ay = fy - float(y0);
    Vec4 t[4];
    if (!texel(s, ss, level, x0, y0, &t[0]) || !texel(s, ss, level, x0 + 1, y0, &t[1]) || !texel(s, ss, level, x0, y0 + 1, &t[2]) ||
        !texel(s, ss, level, x0 + 1, y0 + 1, &t[3]))
      return false;
    for (uint32_t c = 0; c < 4; ++c) {
      const float top = t[0].v[c] + (t[1].v[c] - t[0].v[c]) * ax, bottom = t[2].v[c] + (t[3].v[c] - t[2].v[c]) * ax;
      out->v[c] = top + (bottom - top) * ay;
    }
    return true;
  }
  bool sample_one(const Surface& s, const SamplerState& ss, float u, float v, float lod, Vec4* out) {
    lod += ss.bias;
    lod = lod < ss.min_lod ? ss.min_lod : lod;
    lod = lod > ss.max_lod ? ss.max_lod : lod;
    const bool magnify = lod <= 0.0f;
    const bool linear = magnify ? ss.mag == 1 : ss.min == 1;
    const float top = float(s.levels - 1u);
    const float l = lod < 0 ? 0.0f : (lod > top ? top : lod);
    Vec4 raw;
    if (ss.mip == 0 || magnify) {
      if (!filter_level(s, ss, 0, linear, u, v, &raw)) return false;
    } else if (ss.mip == 1) {
      if (!filter_level(s, ss, uint32_t(floorf(l + 0.5f)), linear, u, v, &raw)) return false;
    } else if (ss.mip == 3) {
      const uint32_t a = uint32_t(floorf(l)), b = a + 1u <= uint32_t(top) ? a + 1u : a;
      Vec4 ta, tb;
      if (!filter_level(s, ss, a, linear, u, v, &ta) || !filter_level(s, ss, b, linear, u, v, &tb)) return false;
      const float f = l - float(a);
      for (uint32_t c = 0; c < 4; ++c) raw.v[c] = ta.v[c] + (tb.v[c] - ta.v[c]) * f;
    } else {
      return fail("a reserved mip filter");
    }
    // The shader channel selects of the surface.
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t sel = s.select[c];
      out->v[c] = sel == 0 ? 0.0f : sel == 1 ? 1.0f : (sel >= 4 && sel <= 7) ? raw.v[sel - 4] : 0.0f;
    }
    return true;
  }
  // A SIMD8 sampler message (ExecutionUnitIsa 11.11.2, Gen7 and later parameter orders): sample (u, v), sample_b (bias, u, v),
  // sample_l (lod, u, v); the answer of the EU model replaced by the texels.
  bool sample(const eu::Instruction& in, const Stage& stage, const bool* live) {
    Machine& m = m_;
    const uint32_t desc = in.send.desc;
    const uint32_t bti = desc & 0xFFu, sampler = (desc >> 8) & 0xFu, type = (desc >> 12) & 0x1Fu, mode = (desc >> 17) & 3u;
    const bool header = (desc >> 19) & 1u;
    if (mode != 1) return fail("a sampler message other than SIMD8");
    if (type > 2) return fail("a sampler message type the model does not have");
    Surface s;
    if (!surface(stage.binding_table, bti, &s)) return false;
    if (s.type != 1 || !bytes_per_pixel(s.format)) return fail("sampling a surface the model cannot read");
    SamplerState ss;
    if (!sampler_state(stage.samplers, sampler, &ss)) return false;
    const uint32_t first = in.src[0].nr + (header ? 1u : 0u);
    const uint32_t ucol = type == 0 ? 0u : 1u;
    float u[8], v[8], extra[8];
    for (uint32_t c = 0; c < 8; ++c) {
      u[c] = m.fl(first + ucol, c);
      v[c] = m.fl(first + ucol + 1, c);
      extra[c] = type == 0 ? 0.0f : m.fl(first, c);
    }
    // The LOD of a fragment message from the subspan's differences (channels 4s to 4s+3: TL, TR, BL, BR).
    float lod[8];
    for (uint32_t c = 0; c < 8; ++c) {
      if (type == 2) {
        lod[c] = extra[c];
        continue;
      }
      const uint32_t b = c & ~3u;
      const float dux = (u[b + 1] - u[b]) * float(s.width), dvx = (v[b + 1] - v[b]) * float(s.height);
      const float duy = (u[b + 2] - u[b]) * float(s.width), dvy = (v[b + 2] - v[b]) * float(s.height);
      const float px = dux * dux + dvx * dvx, py = duy * duy + dvy * dvy;
      const float rho2 = px > py ? px : py;
      lod[c] = (rho2 > 0 ? 0.5f * log2f(rho2) : -100.0f) + (type == 1 ? extra[c] : 0.0f);
    }
    for (uint32_t c = 0; c < 8; ++c) {
      if (!live[c]) continue;
      Vec4 t;
      if (!sample_one(s, ss, u[c], v[c], lod[c], &t)) return false;
      for (uint32_t k = 0; k < 4; ++k) m.set_fl(in.dst.nr + k, c, t.v[k]);
    }
    ++stats.samples;
    return true;
  }

  // ---------------------------------------------------------------- vertex fetch and the vertex stage
  struct Vertex {
    float clip[4] = {};   // the VUE position
    float x = 0, y = 0, z = 0, inv_w = 1;
    std::vector<Vec4> slots;   // the VUE from slot 0
  };

  bool fetch_element(ArrayView<const uint32_t> ve, uint32_t e, uint32_t index, uint32_t instance, uint32_t vertex_id,
                     uint32_t* out) {
    namespace v = pkt::vertex_element_state;
    const uint32_t base = pkt::c3dstate_vertex_elements::kArray.first_dword * 32u + e * pkt::c3dstate_vertex_elements::kArray.element_bits;
    if (!field(ve, v::kValid, base)) return fail("an invalid vertex element");
    const uint32_t vb = uint32_t(field(ve, v::kVertexBufferIndex, base)), format = uint32_t(field(ve, v::kSourceElementFormat, base));
    const uint32_t offset = uint32_t(field(ve, v::kSourceElementOffset, base));
    const pkt::Field controls[4] = {v::kComponent0Control, v::kComponent1Control, v::kComponent2Control, v::kComponent3Control};
    // The source: instanced elements step with the instance.
    uint32_t src[4] = {0, 0, 0, 0};
    uint32_t count = 0;
    bool any_src = false;
    for (const pkt::Field& f : controls) any_src = any_src || field(ve, f, base) == 1;
    if (any_src) {
      const auto vb_found = buffers_.find(vb);
      if (vb_found == buffers_.end()) return fail("a vertex element of an unbound vertex buffer");
      const BufferState& b = vb_found->second;
      uint32_t at_index = index;
      const auto inst = instancing_.find(e);
      if (inst != instancing_.end() && inst->second.first) {
        if (inst->second.second == 0) return fail("an instanced element with step rate 0 (not modelled)");
        at_index = start_instance_ + instance / inst->second.second;
      }
      uint32_t bytes = 0;
      switch (format) {
        case fmt::kR32Float: case fmt::kR32Uint: case fmt::kR32Sint: count = 1; bytes = 4; break;
        case fmt::kR32g32Float: case fmt::kR32g32Uint: case fmt::kR32g32Sint: count = 2; bytes = 8; break;
        case fmt::kR32g32b32Float: case fmt::kR32g32b32Uint: case fmt::kR32g32b32Sint: count = 3; bytes = 12; break;
        case fmt::kR32g32b32a32Float: case fmt::kR32g32b32a32Uint: case fmt::kR32g32b32a32Sint: count = 4; bytes = 16; break;
        case fmt::kR8g8b8a8Unorm: count = 4; bytes = 4; break;
        default: return fail("a vertex format the model does not have");
      }
      const uint64_t at = uint64_t(at_index) * b.pitch + offset;
      if (at + bytes <= b.size) {
        if (format == fmt::kR8g8b8a8Unorm) {
          uint8_t q[4];
          if (!read(b.address + at, q, 4)) return fail("a vertex outside GPU memory");
          for (uint32_t c = 0; c < 4; ++c) src[c] = as_bits(q[c] / 255.0f);
        } else if (!read(b.address + at, src, bytes)) {
          return fail("a vertex outside GPU memory");
        }
      } else {
        ++out_of_bounds;   // past the buffer's size: zeros
      }
    }
    const bool integer = format == fmt::kR32Uint || format == fmt::kR32Sint || format == fmt::kR32g32Uint || format == fmt::kR32g32Sint ||
                         format == fmt::kR32g32b32Uint || format == fmt::kR32g32b32Sint || format == fmt::kR32g32b32a32Uint ||
                         format == fmt::kR32g32b32a32Sint;
    for (uint32_t c = 0; c < 4; ++c) {
      switch (field(ve, controls[c], base)) {
        case 1: out[c] = c < count ? src[c] : (c == 3 ? (integer ? 1u : as_bits(1.0f)) : 0u); break;   // STORE_SRC (missing: 0, 0, 1)
        case 2: out[c] = 0; break;
        case 3: out[c] = as_bits(1.0f); break;
        case 4: out[c] = 1; break;
        case 0: out[c] = 0; break;
        default: return fail("a component control the model does not have");
      }
    }
    // VertexID and InstanceID (3DSTATE_VF_SGVS).
    namespace sg = pkt::c3dstate_vf_sgvs;
    const ArrayView<const uint32_t> sgvs = st(sg::kDw0);
    if (field(sgvs, sg::kVertexIDEnable) && field(sgvs, sg::kVertexIDElementOffset) == e) out[field(sgvs, sg::kVertexIDComponentNumber)] = vertex_id;
    if (field(sgvs, sg::kInstanceIDEnable) && field(sgvs, sg::kInstanceIDElementOffset) == e)
      out[field(sgvs, sg::kInstanceIDComponentNumber)] = instance;
    return true;
  }

  bool vertex_stage(const std::vector<uint32_t>& indices, const std::vector<uint32_t>& ids, uint32_t instance, std::vector<Vertex>& out) {
    namespace v = pkt::c3dstate_vs;
    const ArrayView<const uint32_t> vs = st(v::kDw0);
    if (!field(vs, v::kEnable) || !field(vs, v::kSimd8DispatchEnable)) return fail("a vertex stage that is off or not SIMD8 (not modelled)");
    const ArrayView<const uint32_t> ve = st(pkt::c3dstate_vertex_elements::kDw0);
    if (ve.size() < 3) return fail("no vertex elements");
    const uint32_t elements = uint32_t((ve.size() - 1u) / 2u);
    const uint32_t read_length = uint32_t(field(vs, v::kVertexUrbEntryReadLength)), grf = uint32_t(field(vs, v::kDispatchGrfStartRegisterForUrbData));
    if (field(vs, v::kVertexUrbEntryReadOffset) != 0) return fail("a VS URB read offset (not modelled)");
    if (2u * read_length < elements || 2u * read_length > elements + 1u) return fail("the VS read length does not match the vertex elements");
    const Kernel* k = kernel(instruction_base_ + address(vs, v::kKernelStartPointer));
    if (!k) return false;
    Constants consts;
    if (!constants(pkt::c3dstate_constant_vs::kDw0, &consts)) return false;
    const uint32_t out_length = uint32_t(field(vs, v::kVertexUrbEntryOutputLength));
    // The URB must hold the entry: (out_length + output read offset) pairs of slots at least.
    namespace u = pkt::c3dstate_urb_vs;
    const ArrayView<const uint32_t> urb = st(u::kDw0);
    const uint32_t entry_64 = uint32_t(field(urb, u::kVsUrbEntryAllocationSize)) + 1u;
    if (!field(urb, u::kVsNumberOfUrbEntries)) return fail("no VS URB entries");
    Stage stage{surface_base_ + binding_table(pkt::c3dstate_binding_table_pointers_vs::kDw0),
                dynamic_base_ + sampler_table(pkt::c3dstate_sampler_state_pointers_vs::kDw0)};
    for (size_t first = 0; first < indices.size(); first += 8) {
      const uint32_t count = indices.size() - first >= 8 ? 8u : uint32_t(indices.size() - first);
      reset_machine();
      Machine& m = m_;
      m.dispatch = (1u << count) - 1u;
      m.set_dword(0, 5, uint32_t(address(vs, v::kScratchSpaceBasePointer)));
      for (uint32_t c = 0; c < 8; ++c) m.set_dword(1, c, 0x100u + c);
      for (uint32_t r = 0; r < consts.registers; ++r)
        for (uint32_t j = 0; j < 8; ++j) m.set_dword(grf + r, j, consts.data[8 * r + j]);
      const uint32_t data = grf + consts.registers;
      if (data + 4u * elements > 128) return fail("the VS payload leaves the GRF");
      for (uint32_t c = 0; c < count; ++c) {
        for (uint32_t e = 0; e < elements; ++e) {
          uint32_t value[4];
          if (!fetch_element(ve, e, indices[first + c], instance, ids[first + c], value)) return false;
          for (uint32_t comp = 0; comp < 4; ++comp) m.set_dword(data + 4 * e + comp, c, value[comp]);
        }
      }
      ++stats.vs_threads;
      if (!run_thread(*k, stage, "VS")) return false;
      for (uint32_t c = 0; c < count; ++c) {
        Vertex vx;
        vx.slots.assign(2u + 2u * out_length, Vec4{});
        bool position = false;
        for (uint32_t i = 0; i < m.urb_count; ++i) {
          const fake_intel_eu_shader::UrbWrite& w = m.urb[i];
          if (w.handle != 0x100u + c) continue;
          if (w.slot >= vx.slots.size()) {
            if (w.slot >= 2u * entry_64 * 2u) return fail("a URB write past the VS entry");
            vx.slots.resize(w.slot + 1u);
          }
          for (uint32_t comp = 0; comp < 4; ++comp) vx.slots[w.slot].v[comp] = w.v[comp];
          position = position || w.slot == 1;
        }
        if (!position) return fail("a vertex without a position");
        if (vx.slots.size() > 2u * entry_64 * 2u) return fail("the VUE is larger than the URB entry");
        for (uint32_t comp = 0; comp < 4; ++comp) vx.clip[comp] = vx.slots[1].v[comp];
        out.push_back(std::move(vx));
      }
    }
    return true;
  }

  struct Constants {
    uint32_t registers = 0;
    std::vector<uint32_t> data;
  };
  bool constants(uint32_t dw0, Constants* out) {
    const ArrayView<const uint32_t> c = st(dw0);
    out->registers = 0;
    if (c.size() < 11) return true;
    namespace body = pkt::c3dstate_constant_body;
    const uint32_t at = pkt::c3dstate_constant_vs::kConstantBody.bit;
    for (uint32_t b = 1; b < 4; ++b)
      if (field(c, body::element0::kReadLength, at + b * body::kArray0.element_bits)) return fail("constant buffers 1 to 3 (not modelled)");
    const uint32_t length = uint32_t(field(c, body::element0::kReadLength, at));
    if (!length) return true;
    uint64_t a = address(c, body::element1::kBuffer, at + body::kArray1.first_dword * 32u);
    if (!(instpm_ & (1u << 6))) a += dynamic_base_;   // 11.2 step 4
    out->registers = length;
    std::vector<uint32_t> d;
    if (!dwords_at(a, 8u * length, &d)) return false;
    out->data = d;
    return true;
  }
  uint64_t binding_table(uint32_t dw0) {
    const ArrayView<const uint32_t> c = st(dw0);
    return c.size() >= 2 ? (c[1] & 0xFFE0u) : 0u;
  }
  uint64_t sampler_table(uint32_t dw0) {
    const ArrayView<const uint32_t> c = st(dw0);
    return c.size() >= 2 ? (c[1] & ~31u) : 0u;
  }

  // ---------------------------------------------------------------- the draw
  struct BufferState {
    uint64_t address = 0;
    uint32_t pitch = 0, size = 0;
  };
  bool vertex_buffers() {
    buffers_.clear();
    const ArrayView<const uint32_t> c = st(pkt::c3dstate_vertex_buffers::kDw0);
    namespace vb = pkt::vertex_buffer_state;
    for (uint32_t at = 1; at + 4 <= c.size(); at += 4) {
      const uint32_t base = at * 32u;
      if (!field(c, vb::kAddressModifyEnable, base)) return fail("a vertex buffer without address modify enable");
      if (field(c, vb::kNullVertexBuffer, base)) continue;
      BufferState b;
      b.pitch = uint32_t(field(c, vb::kBufferPitch, base));
      b.address = address(c, vb::kBufferStartingAddress, base);
      b.size = uint32_t(field(c, vb::kBufferSize, base));
      buffers_[uint32_t(field(c, vb::kVertexBufferIndex, base))] = b;
    }
    return true;
  }

  bool draw(const std::vector<uint32_t>& c) {
    namespace p = pkt::c3dprimitive;
    const ArrayView<const uint32_t> d(c.data(), c.size());
    if (!bases_) return fail("a draw before STATE_BASE_ADDRESS");
    if (c.size() != 7) return fail("3DPRIMITIVE of the wrong length");
    if (field(d, p::kIndirectParameterEnable) || field(d, p::kPredicateEnable)) return fail("an indirect or predicated draw (not modelled)");
    ++stats.draws;
    if (!vertex_buffers()) return false;
    // The instancing state of each element (the last command for that element wins).
    instancing_.clear();
    for (const auto& [element, cmd] : instancing_cmds_) {
      const ArrayView<const uint32_t> v(cmd.data(), cmd.size());
      namespace vi = pkt::c3dstate_vf_instancing;
      instancing_[element] = {field(v, vi::kInstancingEnable) != 0, uint32_t(field(v, vi::kInstanceDataStepRate))};
    }
    if (field(st(pkt::c3dstate_hs::kDw0), pkt::c3dstate_hs::kEnable) || field(st(pkt::c3dstate_ds::kDw0), pkt::c3dstate_ds::kEnable) ||
        field(st(pkt::c3dstate_gs::kDw0), pkt::c3dstate_gs::kEnable) ||
        field(st(pkt::c3dstate_streamout::kDw0), pkt::c3dstate_streamout::kSoFunctionEnable))
      return fail("a tessellation, geometry or stream output stage (not modelled)");
    const uint32_t topology = uint32_t(field(st(pkt::c3dstate_vf_topology::kDw0), pkt::c3dstate_vf_topology::kPrimitiveTopologyType));
    namespace tp = pkt::enums::c3d_prim_topo_type;
    if (topology != tp::kTrilist && topology != tp::kTristrip && topology != tp::kTrifan)
      return fail("a topology other than triangle lists, strips and fans (not modelled)");
    const bool indexed = field(d, p::kVertexAccessType) != 0;
    const uint32_t count = uint32_t(field(d, p::kVertexCountPerInstance)), start = uint32_t(field(d, p::kStartVertexLocation));
    const uint32_t instances = uint32_t(field(d, p::kInstanceCount));
    start_instance_ = uint32_t(field(d, p::kStartInstanceLocation));
    const int32_t base_vertex = int32_t(uint32_t(field(d, p::kBaseVertexLocation)));
    std::vector<uint32_t> indices, ids;
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t index = start + i;
      if (indexed) {
        namespace ib = pkt::c3dstate_index_buffer;
        const ArrayView<const uint32_t> b = st(ib::kDw0);
        if (b.size() < 5) return fail("an indexed draw without an index buffer");
        const uint32_t format = uint32_t(field(b, ib::kIndexFormat)), size = 1u << format;
        if (format > 2) return fail("a reserved index format");
        const uint64_t at = uint64_t(start + i) * size;
        uint32_t value = 0;
        if (at + size <= field(b, ib::kBufferSize)) {
          if (!read(address(b, ib::kBufferStartingAddress) + at, &value, size)) return fail("an index outside GPU memory");
        }
        if (field(st(pkt::c3dstate_vf::kDw0), pkt::c3dstate_vf::kIndexedDrawCutIndexEnable)) return fail("primitive restart (not modelled)");
        index = uint32_t(int32_t(value) + base_vertex);
      }
      indices.push_back(index);
      ids.push_back(index);
    }
    for (uint32_t instance = 0; instance < instances; ++instance) {
      std::vector<Vertex> verts;
      if (!vertex_stage(indices, ids, instance, verts)) return false;
      if (!assemble(topology, verts)) return false;
    }
    return true;
  }
 private:
  bool assemble(uint32_t topology, std::vector<Vertex>& v) {
    namespace tp = pkt::enums::c3d_prim_topo_type;
    namespace sf = pkt::c3dstate_sf;
    const ArrayView<const uint32_t> s = st(sf::kDw0);
    const uint32_t list_pv = uint32_t(field(s, sf::kTriangleStripListProvokingVertexSelect));
    const uint32_t fan_pv = uint32_t(field(s, sf::kTriangleFanProvokingVertexSelect));
    if (topology == tp::kTrilist) {
      for (size_t i = 0; i + 2 < v.size(); i += 3)
        if (!primitive(&v[i], &v[i + 1], &v[i + 2], list_pv)) return false;
    } else if (topology == tp::kTristrip) {
      for (size_t i = 0; i + 2 < v.size(); ++i) {
        // Odd triangles swap their first two vertices to keep the winding.
        if (i & 1) {
          if (!primitive(&v[i + 1], &v[i], &v[i + 2], list_pv)) return false;
        } else if (!primitive(&v[i], &v[i + 1], &v[i + 2], list_pv)) {
          return false;
        }
      }
    } else {
      for (size_t i = 1; i + 1 < v.size(); ++i)
        if (!primitive(&v[i], &v[i + 1], &v[0], fan_pv)) return false;
    }
    return true;
  }

  bool transform(Vertex& v) {
    namespace sv = pkt::sf_clip_viewport;
    const ArrayView<const uint32_t> vp(viewport_.data(), viewport_.size());
    const float w = v.clip[3];
    const float x = v.clip[0] / w, y = v.clip[1] / w, z = v.clip[2] / w;
    if (!field(st(pkt::c3dstate_sf::kDw0), pkt::c3dstate_sf::kViewportTransformEnable)) return fail("SF without the viewport transform (not modelled)");
    v.x = ffield(vp, sv::kViewportMatrixElementM00) * x + ffield(vp, sv::kViewportMatrixElementM30);
    v.y = ffield(vp, sv::kViewportMatrixElementM11) * y + ffield(vp, sv::kViewportMatrixElementM31);
    v.z = ffield(vp, sv::kViewportMatrixElementM22) * z + ffield(vp, sv::kViewportMatrixElementM32);
    v.inv_w = 1.0f / w;
    return true;
  }

  struct Raster {
    const Vertex* v[3] = {};
    uint32_t provoking = 0;
    bool back = false;
  };

  bool primitive(Vertex* a, Vertex* b, Vertex* c, uint32_t provoking) {
    Vertex* tri[3] = {a, b, c};
    // CLIP: trivial reject against the clip volume (z from 0, or from -w in the OpenGL API mode).
    namespace cl = pkt::c3dstate_clip;
    const ArrayView<const uint32_t> clip = st(cl::kDw0);
    if (!field(clip, cl::kClipEnable)) return fail("the clipper off (not modelled)");
    const bool d3d = field(clip, cl::kApiMode) == cl::kApiModeApimodeD3d;
    if (field(clip, cl::kUserClipDistanceClipTestEnableBitmask) || field(clip, cl::kPerspectiveDivideDisable))
      return fail("user clip distances or no perspective divide (not modelled)");
    uint32_t outside_all = 0x3Fu;
    bool behind = false;
    for (const Vertex* v : tri) {
      const float x = v->clip[0], y = v->clip[1], z = v->clip[2], w = v->clip[3];
      const uint32_t o = (x < -w ? 1u : 0u) | (x > w ? 2u : 0u) | (y < -w ? 4u : 0u) | (y > w ? 8u : 0u) |
                         (z < (d3d ? 0.0f : -w) ? 16u : 0u) | (z > w ? 32u : 0u);
      outside_all &= o;
      behind = behind || !(w > 0.0f);
    }
    if (outside_all) {
      ++stats.clip_rejected;
      return true;
    }
    if (behind) return fail("a primitive that needs clipping at W <= 0 (not modelled)");
    // The viewport state of this draw.
    namespace vp = pkt::c3dstate_viewport_state_pointers_sf_clip;
    const ArrayView<const uint32_t> vpp = st(vp::kDw0);
    if (vpp.size() < 2) return fail("no SF_CLIP_VIEWPORT");
    if (!dwords_at(dynamic_base_ + address(vpp, vp::kSfClipViewportPointer), 16, &viewport_)) return false;
    for (Vertex* v : tri)
      if (!transform(*v)) return false;
    // Culling by the winding as it appears with row 0 at the top.
    namespace ra = pkt::c3dstate_raster;
    const ArrayView<const uint32_t> raster = st(ra::kDw0);
    const float area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
    if (area == 0) return true;
    const bool ccw = area < 0;
    const bool front = field(raster, ra::kFrontWinding) == ra::kFrontWindingCounterClockwise ? ccw : !ccw;
    if (field(raster, ra::kFrontFaceFillMode) || field(raster, ra::kBackFaceFillMode)) return fail("wireframe or point fill (not modelled)");
    if (field(raster, ra::kAntialiasingEnable) || field(raster, ra::kDxMultisampleRasterizationEnable) || field(raster, ra::kForceMultisampling))
      return fail("antialiasing or multisampling (not modelled)");
    if (field(raster, ra::kGlobalDepthOffsetEnableSolid)) return fail("depth offset (not modelled)");
    const uint64_t cull = field(raster, ra::kCullMode);
    if (cull == ra::kCullModeBoth || (cull == ra::kCullModeFront && front) || (cull == ra::kCullModeBack && !front)) {
      ++stats.culled;
      return true;
    }
    Raster r;
    r.v[0] = a;
    r.v[1] = b;
    r.v[2] = c;
    r.provoking = provoking;
    r.back = !front;
    return rasterize(r);
  }

  struct Covered {
    int32_t x = 0, y = 0;
    float l[3] = {};   // screen-space weights of the three vertices
  };
  static float edge(float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); }
  static bool top_left(float ax, float ay, float bx, float by, bool cw) {
    // In a clockwise (y down) triangle, a top edge is horizontal going right, a left edge goes up.
    const float dx = bx - ax, dy = by - ay;
    if (!cw) return top_left(bx, by, ax, ay, true);
    return (dy == 0 && dx > 0) || dy < 0;
  }
  bool weights_at(const Raster& r, float px, float py, float* l) const {
    const Vertex& a = *r.v[0];
    const Vertex& b = *r.v[1];
    const Vertex& c = *r.v[2];
    const float area = edge(a.x, a.y, b.x, b.y, c.x, c.y);
    if (area == 0) return false;
    l[0] = edge(b.x, b.y, c.x, c.y, px, py) / area;
    l[1] = edge(c.x, c.y, a.x, a.y, px, py) / area;
    l[2] = 1.0f - l[0] - l[1];
    return true;
  }
  bool rasterize(const Raster& r) {
    const Vertex& a = *r.v[0];
    const Vertex& b = *r.v[1];
    const Vertex& c = *r.v[2];
    // The pixel box: the drawing rectangle, the viewport extents (the XY clip test), the scissor.
    namespace dr = pkt::c3dstate_drawing_rectangle;
    const ArrayView<const uint32_t> rect = st(dr::kDw0);
    if (rect.size() < 4) return fail("no drawing rectangle");
    if (field(rect, dr::kDrawingRectangleOriginX) || field(rect, dr::kDrawingRectangleOriginY)) return fail("a drawing rectangle origin (not modelled)");
    float x0 = float(field(rect, dr::kClippedDrawingRectangleXMin)), y0 = float(field(rect, dr::kClippedDrawingRectangleYMin));
    float x1 = float(field(rect, dr::kClippedDrawingRectangleXMax)), y1 = float(field(rect, dr::kClippedDrawingRectangleYMax));
    const ArrayView<const uint32_t> vp(viewport_.data(), viewport_.size());
    namespace sv = pkt::sf_clip_viewport;
    if (field(st(pkt::c3dstate_clip::kDw0), pkt::c3dstate_clip::kViewportXyClipTestEnable)) {
      const float vx0 = ffield(vp, sv::kXMinViewPort), vx1 = ffield(vp, sv::kXMaxViewPort);
      const float vy0 = ffield(vp, sv::kYMinViewPort), vy1 = ffield(vp, sv::kYMaxViewPort);
      x0 = vx0 > x0 ? vx0 : x0;
      y0 = vy0 > y0 ? vy0 : y0;
      x1 = vx1 < x1 ? vx1 : x1;
      y1 = vy1 < y1 ? vy1 : y1;
    } else {
      return fail("the viewport XY clip test off with geometry outside the guard band (not modelled)");
    }
    namespace ra = pkt::c3dstate_raster;
    if (field(st(ra::kDw0), ra::kScissorRectangleEnable)) {
      const ArrayView<const uint32_t> sp = st(pkt::c3dstate_scissor_state_pointers::kDw0);
      if (sp.size() < 2) return fail("the scissor on without SCISSOR_RECT");
      std::vector<uint32_t> s;
      if (!dwords_at(dynamic_base_ + address(sp, pkt::c3dstate_scissor_state_pointers::kScissorRectPointer), 2, &s)) return false;
      const ArrayView<const uint32_t> sv2(s.data(), 2);
      namespace sr = pkt::scissor_rect;
      const float sx0 = float(field(sv2, sr::kScissorRectangleXMin)), sy0 = float(field(sv2, sr::kScissorRectangleYMin));
      const float sx1 = float(field(sv2, sr::kScissorRectangleXMax)), sy1 = float(field(sv2, sr::kScissorRectangleYMax));
      x0 = sx0 > x0 ? sx0 : x0;
      y0 = sy0 > y0 ? sy0 : y0;
      x1 = sx1 < x1 ? sx1 : x1;
      y1 = sy1 < y1 ? sy1 : y1;
    }
    if (x1 < x0 || y1 < y0) return true;
    float bx0 = fminf(a.x, fminf(b.x, c.x)), bx1 = fmaxf(a.x, fmaxf(b.x, c.x));
    float by0 = fminf(a.y, fminf(b.y, c.y)), by1 = fmaxf(a.y, fmaxf(b.y, c.y));
    const int32_t px0 = int32_t(fmaxf(ceilf(x0), floorf(bx0))), px1 = int32_t(fminf(floorf(x1), ceilf(bx1)));
    const int32_t py0 = int32_t(fmaxf(ceilf(y0), floorf(by0))), py1 = int32_t(fminf(floorf(y1), ceilf(by1)));
    const float area = edge(a.x, a.y, b.x, b.y, c.x, c.y);
    const bool cw = area > 0;
    const bool tl0 = top_left(b.x, b.y, c.x, c.y, cw), tl1 = top_left(c.x, c.y, a.x, a.y, cw), tl2 = top_left(a.x, a.y, b.x, b.y, cw);
    std::vector<Covered> pixels;
    for (int32_t y = py0; y <= py1; ++y)
      for (int32_t x = px0; x <= px1; ++x) {
        const float cx = float(x) + 0.5f, cy = float(y) + 0.5f;
        float e0 = edge(b.x, b.y, c.x, c.y, cx, cy), e1 = edge(c.x, c.y, a.x, a.y, cx, cy), e2 = edge(a.x, a.y, b.x, b.y, cx, cy);
        if (!cw) {
          e0 = -e0;
          e1 = -e1;
          e2 = -e2;
        }
        const bool in0 = e0 > 0 || (e0 == 0 && tl0), in1 = e1 > 0 || (e1 == 0 && tl1), in2 = e2 > 0 || (e2 == 0 && tl2);
        if (!(in0 && in1 && in2)) continue;
        Covered p;
        p.x = x;
        p.y = y;
        if (!weights_at(r, cx, cy, p.l)) continue;
        pixels.push_back(p);
      }
    return shade(r, pixels);
  }

  // ---------------------------------------------------------------- attributes, depth and the pixel stage
  struct Attribute {
    Vec4 value[3];   // at the three vertices
    bool flat = false;
  };
  bool attributes(const Raster& r, std::vector<Attribute>* out) {
    namespace sb = pkt::c3dstate_sbe;
    namespace ad = pkt::sf_output_attribute_detail;
    const ArrayView<const uint32_t> sbe = st(sb::kDw0), swiz = st(pkt::c3dstate_sbe_swiz::kDw0);
    const uint32_t count = uint32_t(field(sbe, sb::kNumberOfSfOutputAttributes));
    const uint32_t offset = uint32_t(field(sbe, sb::kVertexUrbEntryReadOffset)), length = uint32_t(field(sbe, sb::kVertexUrbEntryReadLength));
    const bool swizzle = field(sbe, sb::kAttributeSwizzleEnable) != 0;
    const uint32_t flats = uint32_t(field(sbe, sb::kConstantInterpolationEnable));
    if (count > 16 && swizzle) return fail("more than sixteen swizzled attributes (not modelled)");
    if (field(sbe, sb::kPointSpriteTextureCoordinateEnable) || field(sbe, sb::kPrimitiveIdOverrideComponentX))
      return fail("point sprites or the primitive ID override (not modelled)");
    out->assign(count, Attribute{});
    for (uint32_t i = 0; i < count; ++i) {
      Attribute& at = (*out)[i];
      at.flat = (flats >> i) & 1u;
      uint32_t source = i;
      bool constant = false;
      uint32_t constant_kind = 0, overrides = 0;
      if (swizzle) {
        const uint32_t base = pkt::c3dstate_sbe_swiz::kArray0.first_dword * 32u + i * pkt::c3dstate_sbe_swiz::kArray0.element_bits;
        source = uint32_t(field(swiz, ad::kSourceAttribute, base));
        if (field(swiz, ad::kSwizzleSelect, base) != ad::kSwizzleSelectInputattr) return fail("an attribute swizzle select (not modelled)");
        overrides = (field(swiz, ad::kComponentOverrideX, base) ? 1u : 0u) | (field(swiz, ad::kComponentOverrideY, base) ? 2u : 0u) |
                    (field(swiz, ad::kComponentOverrideZ, base) ? 4u : 0u) | (field(swiz, ad::kComponentOverrideW, base) ? 8u : 0u);
        constant_kind = uint32_t(field(swiz, ad::kConstantSource, base));
        constant = overrides != 0;
      }
      if (!constant && source >= 2u * length) return fail("an attribute past the SBE read length");
      const uint32_t slot = 2u * offset + source;
      for (uint32_t v = 0; v < 3; ++v)
        for (uint32_t c = 0; c < 4; ++c) {
          float value = slot < r.v[v]->slots.size() ? r.v[v]->slots[slot].v[c] : 0.0f;
          if ((overrides >> c) & 1u) {
            // CONST_0000, CONST_0001_FLOAT, CONST_1111_FLOAT, PRIM_ID
            if (constant_kind == 0) value = 0;
            else if (constant_kind == 1) value = c == 3 ? 1.0f : 0.0f;
            else if (constant_kind == 2) value = 1.0f;
            else return fail("the primitive ID constant source (not modelled)");
          }
          at.value[v].v[c] = value;
        }
    }
    return true;
  }

  struct DepthState {
    bool test = false, write = false;
    uint32_t function = 0;
    bool buffer = false;
    uint64_t address = 0;
    uint32_t pitch = 0, width = 0, height = 0;
    bool z_clip = true;
    float min = 0, max = 1;
  };
  bool depth_state(DepthState* out) {
    namespace z = pkt::c3dstate_wm_depth_stencil;
    namespace db = pkt::c3dstate_depth_buffer;
    const ArrayView<const uint32_t> wds = st(z::kDw0), dbs = st(db::kDw0);
    if (field(wds, z::kStencilTestEnable) || field(wds, z::kStencilBufferWriteEnable)) return fail("stencil (not modelled)");
    out->test = field(wds, z::kDepthTestEnable) != 0;
    out->write = field(wds, z::kDepthBufferWriteEnable) != 0;
    out->function = uint32_t(field(wds, z::kDepthTestFunction));
    const uint32_t type = uint32_t(field(dbs, db::kSurfaceType));
    out->buffer = dbs.size() >= 8 && type != 7;
    if (out->buffer) {
      if (type != 1 || field(dbs, db::kSurfaceFormat) != 1) return fail("a depth buffer other than 2D D32_FLOAT (not modelled)");
      if (field(dbs, db::kHierarchicalDepthBufferEnable)) return fail("HiZ (not modelled)");
      out->address = address(dbs, db::kSurfaceBaseAddress);
      out->pitch = uint32_t(field(dbs, db::kSurfacePitch)) + 1u;
      out->width = uint32_t(field(dbs, db::kWidth)) + 1u;
      out->height = uint32_t(field(dbs, db::kHeight)) + 1u;
      if (out->write && !field(dbs, db::kDepthWriteEnable)) return fail("depth writes with the depth buffer's write enable clear");
    } else if (out->test || out->write) {
      out->test = out->write = false;   // no depth buffer: the test passes, nothing is written
    }
    out->z_clip = field(st(pkt::c3dstate_raster::kDw0), pkt::c3dstate_raster::kViewportZClipTestEnable) != 0;
    const ArrayView<const uint32_t> ccp = st(pkt::c3dstate_viewport_state_pointers_cc::kDw0);
    if (ccp.size() < 2) return fail("no CC_VIEWPORT");
    std::vector<uint32_t> cc;
    if (!dwords_at(dynamic_base_ + address(ccp, pkt::c3dstate_viewport_state_pointers_cc::kCcViewportPointer), 2, &cc)) return false;
    out->min = as_float(cc[0]);
    out->max = as_float(cc[1]);
    return true;
  }
  static bool compare(uint32_t f, float src, float dst) {
    switch (f) {
      case 0: return true;
      case 1: return false;
      case 2: return src < dst;
      case 3: return src == dst;
      case 4: return src <= dst;
      case 5: return src > dst;
      case 6: return src != dst;
      default: return src >= dst;
    }
  }
  bool depth_pass(const DepthState& ds, int32_t x, int32_t y, float z, bool write, bool* pass) {
    *pass = true;
    if (!ds.buffer || (!ds.test && !ds.write)) return true;
    if (uint32_t(x) >= ds.width || uint32_t(y) >= ds.height) return fail("a pixel outside the depth buffer");
    uint64_t off = 0;
    if (!tiled_offset(3, ds.pitch, uint32_t(x) * 4u, uint32_t(y), &off)) return fail("a depth buffer pitch that is not a multiple of 128");
    float dst = 0;
    if (!read(ds.address + off, &dst, 4)) return fail("a depth buffer outside GPU memory");
    if (ds.test && !compare(ds.function, z, dst)) {
      *pass = false;
      ++stats.depth_rejected;
      return true;
    }
    if (ds.write && write && !write_depth(ds.address + off, z)) return false;
    return true;
  }
  bool write_depth(uint64_t at, float z) {
    if (!write(at, &z, 4)) return fail("a depth buffer outside GPU memory");
    return true;
  }
  float interpolated_z(const Raster& r, const float* l) const { return l[0] * r.v[0]->z + l[1] * r.v[1]->z + l[2] * r.v[2]->z; }

  bool shade(const Raster& r, std::vector<Covered>& pixels) {
    if (pixels.empty()) return true;
    namespace w = pkt::c3dstate_wm;
    namespace x = pkt::c3dstate_ps_extra;
    const ArrayView<const uint32_t> wm = st(w::kDw0), extra = st(x::kDw0);
    if (field(wm, w::kLineStippleEnable) || field(wm, w::kPolygonStippleEnable) || field(wm, w::kForceKillPixelEnable) ||
        field(wm, w::kForceThreadDispatchEnable) || field(wm, w::kLegacyDepthBufferClearEnable) || field(wm, w::kLegacyDepthBufferResolveEnable) ||
        field(wm, w::kLegacyHierarchicalDepthBufferResolveEnable))
      return fail("stipples, forced kill or dispatch, or a legacy depth operation (not modelled)");
    if (field(extra, x::kOMaskPresentToRenderTarget) || field(extra, x::kPixelShaderIsPerSample) || field(extra, x::kPixelShaderUsesInputCoverageMask) ||
        field(extra, x::kPixelShaderHasUav) || field(extra, x::kForceComputedDepth))
      return fail("oMask, per-sample shading, coverage input or UAVs (not modelled)");
    DepthState ds;
    if (!depth_state(&ds)) return false;
    std::vector<Attribute> attrs;
    if (!attributes(r, &attrs)) return false;
    const bool valid = field(extra, x::kPixelShaderValid) != 0;
    const bool kills = field(extra, x::kPixelShaderKillsPixel) != 0;
    const bool computed = field(extra, x::kPixelShaderComputedDepthMode) != 0;
    const bool early = !kills && !computed;
    std::map<uint64_t, Covered> lit;
    for (const Covered& p : pixels) {
      float z = interpolated_z(r, p.l);
      if (ds.z_clip && (z < 0.0f || z > 1.0f)) continue;   // what the near and far planes of the clipper leave out
      z = z < ds.min ? ds.min : (z > ds.max ? ds.max : z);
      bool pass = true;
      if (early && !depth_pass(ds, p.x, p.y, z, true, &pass)) return false;
      if (!pass || p.x < 0 || p.y < 0) continue;
      lit[(uint64_t(uint32_t(p.y)) << 32) | uint32_t(p.x)] = p;
    }
    if (!valid) return true;
    std::map<uint64_t, uint32_t> subspans;
    for (const auto& [key, p] : lit) {
      const uint64_t k = (uint64_t(uint32_t(p.y) / 2u) << 32) | (uint32_t(p.x) / 2u);
      subspans[k] |= 1u << (((uint32_t(p.y) & 1u) << 1) | (uint32_t(p.x) & 1u));
    }
    std::vector<std::pair<uint64_t, uint32_t>> list(subspans.begin(), subspans.end());
    for (size_t i = 0; i < list.size(); i += 2) {
      const uint32_t in_thread = list.size() - i >= 2 ? 2u : 1u;
      if (!pixel_thread(r, ds, attrs, lit, &list[i], in_thread, early)) return false;
    }
    return true;
  }

  bool pixel_thread(const Raster& r, const DepthState& ds, const std::vector<Attribute>& attrs, const std::map<uint64_t, Covered>& lit,
                    const std::pair<uint64_t, uint32_t>* subs, uint32_t count, bool early) {
    namespace p = pkt::c3dstate_ps;
    namespace w = pkt::c3dstate_wm;
    namespace x = pkt::c3dstate_ps_extra;
    const ArrayView<const uint32_t> ps = st(p::kDw0), wm = st(w::kDw0), extra = st(x::kDw0);
    if (!field(ps, p::k8PixelDispatchEnable) || field(ps, p::k16PixelDispatchEnable) || field(ps, p::k32PixelDispatchEnable))
      return fail("a pixel stage other than SIMD8 alone (SIMD16 and SIMD32 not modelled)");
    if (field(ps, p::kPositionXyOffsetSelect)) return fail("a position XY offset (not modelled)");
    const Kernel* k = kernel(instruction_base_ + address(ps, p::kKernelStartPointer0));
    if (!k) return false;
    Machine& m = m_;
    reset_machine();
    m.rt_has_depth = field(extra, x::kPixelShaderComputedDepthMode) != 0;
    int32_t px[8] = {}, py[8] = {};
    const Covered* cov[8] = {};
    uint32_t mask = 0, dispatch = 0;
    for (uint32_t s = 0; s < count; ++s) {
      const uint32_t sx = uint32_t(subs[s].first & 0xFFFFFFFFu) * 2u, sy = uint32_t(subs[s].first >> 32) * 2u;
      m.set_word(1, 4 + 2 * s, static_cast<uint16_t>(sx));
      m.set_word(1, 5 + 2 * s, static_cast<uint16_t>(sy));
      dispatch |= 0xFu << (4 * s);
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t ch = 4 * s + i;
        px[ch] = int32_t(sx + (i & 1u));
        py[ch] = int32_t(sy + (i >> 1));
        auto it = lit.find((uint64_t(uint32_t(py[ch])) << 32) | uint32_t(px[ch]));
        if (it != lit.end()) {
          cov[ch] = &it->second;
          mask |= 1u << ch;
        }
      }
    }
    Covered helpers[8];
    for (uint32_t ch = 0; ch < 4 * count; ++ch) {
      if (cov[ch]) continue;
      helpers[ch].x = px[ch];
      helpers[ch].y = py[ch];
      if (!weights_at(r, float(px[ch]) + 0.5f, float(py[ch]) + 0.5f, helpers[ch].l)) return fail("helper pixel weights");
      cov[ch] = &helpers[ch];
    }
    m.dispatch = dispatch;
    m.set_dword(0, 0, r.back ? 1u << 15 : 0u);
    m.set_dword(0, 5, uint32_t(address(ps, p::kScratchSpaceBasePointer)));
    m.set_dword(1, 7, mask);
    const uint32_t modes = uint32_t(field(wm, w::kBarycentricInterpolationMode));
    if (modes & ~0x9u) return fail("a centroid or sample barycentric mode (not modelled)");
    uint32_t reg = 2;
    float bary_p[8][2] = {}, bary_l[8][2] = {}, depth[8] = {}, wv[8] = {};
    for (uint32_t ch = 0; ch < 8; ++ch) {
      if (!cov[ch]) continue;
      const float* l = cov[ch]->l;
      float q[3] = {};
      float sum = 0;
      for (uint32_t v = 0; v < 3; ++v) {
        q[v] = l[v] * r.v[v]->inv_w;
        sum += q[v];
      }
      bary_l[ch][0] = l[1];
      bary_l[ch][1] = l[2];
      bary_p[ch][0] = sum != 0 ? q[1] / sum : 0;
      bary_p[ch][1] = sum != 0 ? q[2] / sum : 0;
      float z = interpolated_z(r, l);
      z = z < ds.min ? ds.min : (z > ds.max ? ds.max : z);
      depth[ch] = z;
      wv[ch] = sum != 0 ? 1.0f / sum : 1.0f;
    }
    for (uint32_t bit = 0; bit < 6; ++bit) {
      if (!((modes >> bit) & 1u)) continue;
      const bool perspective = bit < 3;
      for (uint32_t ch = 0; ch < 8; ++ch) {
        m.set_vfl(reg, ch, perspective ? bary_p[ch][0] : bary_l[ch][0]);
        m.set_vfl(reg + 1, ch, perspective ? bary_p[ch][1] : bary_l[ch][1]);
      }
      reg += 2;
    }
    if (field(extra, x::kPixelShaderUsesSourceDepth)) {
      for (uint32_t ch = 0; ch < 8; ++ch) m.set_vfl(reg, ch, depth[ch]);
      ++reg;
    }
    if (field(extra, x::kPixelShaderUsesSourceW)) {
      for (uint32_t ch = 0; ch < 8; ++ch) m.set_vfl(reg, ch, wv[ch]);
      ++reg;
    }
    const uint32_t grf = uint32_t(field(ps, p::kDispatchGrfStartRegisterForConstantSetupData0));
    if (grf < reg) return fail("the PS dispatch GRF start lies inside the fixed payload");
    Constants consts;
    if (field(ps, p::kPushConstantEnable)) {
      if (!constants(pkt::c3dstate_constant_ps::kDw0, &consts)) return false;
    }
    for (uint32_t i = 0; i < consts.registers; ++i)
      for (uint32_t j = 0; j < 8; ++j) m.set_dword(grf + i, j, consts.data[8 * i + j]);
    const uint32_t setup = grf + consts.registers;
    if (!field(extra, x::kAttributeEnable) && !attrs.empty()) return fail("attributes with PS_EXTRA's attribute enable clear");
    if (setup + 2u * attrs.size() > 128) return fail("the setup data leaves the GRF");
    for (uint32_t i = 0; i < attrs.size(); ++i) {
      for (uint32_t c = 0; c < 4; ++c) {
        const float a0 = attrs[i].value[0].v[c];
        float d1 = attrs[i].value[1].v[c] - a0, d2 = attrs[i].value[2].v[c] - a0, k0 = a0;
        if (attrs[i].flat) {
          d1 = d2 = 0;
          k0 = attrs[i].value[r.provoking].v[c];
        }
        const uint32_t rg = setup + 2 * i + c / 2, dw = 4 * (c % 2);
        m.set_fl(rg, dw, d1);
        m.set_fl(rg, dw + 1, d2);
        m.set_fl(rg, dw + 3, k0);
      }
    }
    ++stats.ps_threads;
    const Stage stage{surface_base_ + binding_table(pkt::c3dstate_binding_table_pointers_ps::kDw0),
                      dynamic_base_ + sampler_table(pkt::c3dstate_sampler_state_pointers_ps::kDw0)};
    if (!run_thread(*k, stage, "PS")) return false;
    for (uint32_t i = 0; i < m.rt_count; ++i) {
      const fake_intel_eu_shader::RtWrite& wr = m.rt[i];
      if (wr.channel >= 8 || !((mask >> wr.channel) & 1u)) continue;
      const int32_t x0 = px[wr.channel], y0 = py[wr.channel];
      const float z = m.rt_has_depth ? wr.depth : depth[wr.channel];
      if (!early) {
        bool pass = true;
        if (!depth_pass(ds, x0, y0, z, false, &pass)) return false;
        if (!pass) continue;
      }
      if (!wr.null_target && !output_merge(stage, wr, x0, y0)) return false;
      if (!early) {
        bool pass = true;
        if (!depth_pass(ds, x0, y0, z, true, &pass)) return false;
      }
    }
    return true;
  }

  static float factor(uint32_t f, uint32_t c, const float* s, const float* d, const float* k) {
    namespace bf = pkt::enums::c3d_color_buffer_blend_factor;
    switch (f) {
      case bf::kOne: return 1;
      case bf::kSrcColor: return s[c];
      case bf::kSrcAlpha: return s[3];
      case bf::kDstAlpha: return d[3];
      case bf::kDstColor: return d[c];
      case bf::kSrcAlphaSaturate: return c == 3 ? 1.0f : fminf(s[3], 1.0f - d[3]);
      case bf::kConstColor: return k[c];
      case bf::kConstAlpha: return k[3];
      case bf::kZero: return 0;
      case bf::kInvSrcColor: return 1 - s[c];
      case bf::kInvSrcAlpha: return 1 - s[3];
      case bf::kInvDstAlpha: return 1 - d[3];
      case bf::kInvDstColor: return 1 - d[c];
      case bf::kInvConstColor: return 1 - k[c];
      case bf::kInvConstAlpha: return 1 - k[3];
      default: return NAN;
    }
  }
  static float combine(uint32_t fn, float s, float fs, float d, float fd) {
    switch (fn) {
      case 0: return s * fs + d * fd;
      case 1: return s * fs - d * fd;
      case 2: return d * fd - s * fs;
      case 3: return fminf(s, d);
      case 4: return fmaxf(s, d);
      default: return NAN;
    }
  }
  bool output_merge(const Stage& stage, const fake_intel_eu_shader::RtWrite& wr, int32_t x, int32_t y) {
    Surface s;
    if (!surface(stage.binding_table, wr.bti, &s)) return false;
    if (s.type == 7) return true;
    if (s.format != fmt::kB8g8r8a8Unorm && s.format != fmt::kB8g8r8a8UnormSrgb && s.format != fmt::kR8g8b8a8Unorm &&
        s.format != fmt::kR8g8b8a8UnormSrgb)
      return fail("a render target format the model does not write");
    if (uint32_t(x) >= s.width || uint32_t(y) >= s.height) return fail("a pixel outside the render target");
    // BLEND_STATE entry of the write's render target index.
    const ArrayView<const uint32_t> bp = st(pkt::c3dstate_blend_state_pointers::kDw0);
    if (bp.size() < 2 || !field(bp, pkt::c3dstate_blend_state_pointers::kBlendStatePointerValid)) return fail("no BLEND_STATE");
    std::vector<uint32_t> b;
    if (!dwords_at(dynamic_base_ + address(bp, pkt::c3dstate_blend_state_pointers::kBlendStatePointer), 1u + 2u * (wr.index + 1u), &b)) return false;
    const ArrayView<const uint32_t> bv(b.data(), b.size());
    namespace bs = pkt::blend_state;
    namespace be = pkt::blend_state_entry;
    if (field(bv, bs::kAlphaTestEnable) || field(bv, bs::kAlphaToCoverageEnable) || field(bv, bs::kAlphaToOneEnable) || field(bv, bs::kColorDitherEnable))
      return fail("alpha test, alpha to coverage or one, or dithering (not modelled)");
    const uint32_t base = bs::kArray.first_dword * 32u + wr.index * bs::kArray.element_bits;
    if (field(bv, be::kLogicOpEnable, base)) return fail("logic ops (not modelled)");
    float src[4];
    for (uint32_t c = 0; c < 4; ++c) src[c] = wr.rgba[c];
    if (field(bv, be::kPreBlendColorClampEnable, base) || field(bv, be::kPreBlendSourceOnlyClampEnable, base))
      for (float& v : src) v = clamp01(v);
    Vec4 dst;
    if (!load_pixel(s, 0, uint32_t(x), uint32_t(y), &dst)) return false;
    float out[4];
    if (field(bv, be::kColorBufferBlendEnable, base)) {
      const ArrayView<const uint32_t> ccp = st(pkt::c3dstate_cc_state_pointers::kDw0);
      float konst[4] = {0, 0, 0, 0};
      if (ccp.size() >= 2 && field(ccp, pkt::c3dstate_cc_state_pointers::kColorCalcStatePointerValid)) {
        std::vector<uint32_t> cc;
        if (!dwords_at(dynamic_base_ + address(ccp, pkt::c3dstate_cc_state_pointers::kColorCalcStatePointer), pkt::color_calc_state::kLength, &cc))
          return false;
        const ArrayView<const uint32_t> cv(cc.data(), cc.size());
        namespace ccs = pkt::color_calc_state;
        konst[0] = ffield(cv, ccs::kBlendConstantColorRed);
        konst[1] = ffield(cv, ccs::kBlendConstantColorGreen);
        konst[2] = ffield(cv, ccs::kBlendConstantColorBlue);
        konst[3] = ffield(cv, ccs::kBlendConstantColorAlpha);
      }
      const bool independent = field(bv, bs::kIndependentAlphaBlendEnable) != 0;
      const uint32_t sf = uint32_t(field(bv, be::kSourceBlendFactor, base)), df = uint32_t(field(bv, be::kDestinationBlendFactor, base));
      const uint32_t fn = uint32_t(field(bv, be::kColorBlendFunction, base));
      const uint32_t saf = independent ? uint32_t(field(bv, be::kSourceAlphaBlendFactor, base)) : sf;
      const uint32_t daf = independent ? uint32_t(field(bv, be::kDestinationAlphaBlendFactor, base)) : df;
      const uint32_t afn = independent ? uint32_t(field(bv, be::kAlphaBlendFunction, base)) : fn;
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t fs = c < 3 ? sf : saf, fd = c < 3 ? df : daf, f = c < 3 ? fn : afn;
        out[c] = combine(f, src[c], factor(fs, c, src, dst.v, konst), dst.v[c], factor(fd, c, src, dst.v, konst));
        if (out[c] != out[c]) return fail("a blend factor or function the model does not have (dual source?)");
      }
    } else {
      for (uint32_t c = 0; c < 4; ++c) out[c] = src[c];
    }
    if (field(bv, be::kPostBlendColorClampEnable, base))
      for (float& v : out) v = clamp01(v);
    // Write disables: channels kept from the destination.
    const bool keep[4] = {field(bv, be::kWriteDisableRed, base) != 0, field(bv, be::kWriteDisableGreen, base) != 0,
                          field(bv, be::kWriteDisableBlue, base) != 0, field(bv, be::kWriteDisableAlpha, base) != 0};
    for (uint32_t c = 0; c < 4; ++c)
      if (keep[c]) out[c] = dst.v[c];
    ++stats.pixels;
    return store_pixel(s, uint32_t(x), uint32_t(y), out);
  }

  Host host_;
  Machine m_;
  eu::DeviceTraits traits_;
  std::map<uint32_t, std::vector<uint32_t>> state_;
  std::map<uint32_t, std::vector<uint32_t>> instancing_cmds_;
  std::map<uint32_t, std::pair<bool, uint32_t>> instancing_;
  std::map<uint32_t, BufferState> buffers_;
  std::map<uint64_t, Kernel> kernels_;
  std::vector<uint32_t> viewport_;
  uint64_t surface_base_ = 0, dynamic_base_ = 0, instruction_base_ = 0;
  bool bases_ = false;
  uint32_t instpm_ = 0;
  uint32_t start_instance_ = 0;

 public:
  uint32_t out_of_bounds = 0;
};

}  // namespace fake_gen8_render
