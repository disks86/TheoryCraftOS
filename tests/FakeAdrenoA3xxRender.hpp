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

// Host tests only: a model of the A3xx 3D pipe that runs a job's command stream the way docs/Hardware/Qualcomm/AdrenoA3xx.md section 11 describes it,
// so that a test can compare the pixels a GraphicsDevice job leaves in memory with the expected ones. GPU addresses are host addresses (DmaArena
// memory below 4 GiB). Hooked into FakeAdrenoA3xxGpu::run_ib, it takes each IB the ring calls:
//
//   - type-0 writes go to the register file; CP_REG_RMW, CP_MEM_WRITE, CP_SET_BIN and CP_INDIRECT_BUFFER(_PFD) (nested) do what they say;
//   - CP_LOAD_STATE keeps shader code (BUFFER mode, from memory), constants (direct or indirect) and the FS texture state (samplers, descriptors, mip
//     addresses) of 11.5 and 11.8;
//   - CP_DRAW_INDX in RB_TILING_PASS (the binning pass) runs the vertex shader of every vertex (the binning program) and counts the draw; in
//     RB_RESOLVE_PASS it copies the bin (CP_SET_BIN, clipped to the window scissor) from GMEM to RB_COPY_DEST, applying RB_COPY_DEST_INFO.SWAP to
//     colour; in RB_RENDERING_PASS it fetches the vertices (VFD_FETCH / VFD_DECODE, with CONSTFILL supplying 0, 0, 1 for components the format
//     lacks), runs the vertex shader (A3xxShaderInterpreter), maps the outputs through SP_VS_OUT / SP_VS_VPC_DST to varying locations, transforms
//     by GRAS_CL_VPORT (pixel centres at integer window coordinates, the -0.5 is in the offsets), culls by GRAS_SU_MODE_CONTROL (winding judged in
//     window coordinates, y down: an assumption, the document does not say), rasterizes triangle lists (top-left rule) or a RECTLIST of two
//     opposite corners (varying component x interpolated along x, y along y), keeps the pixels inside the window and the screen scissor, runs the
//     fragment shader (bary.f reads the perspective-correct varying), tests and writes depth (RB_DEPTH_CONTROL, Z32F or Z24 in RB_DEPTH_INFO's
//     GMEM buffer), and blends and writes each target (RB_MRT_CONTROL / BLEND_CONTROL / RB_BLEND_*, RGBA8 with RB_MRT_BUF_INFO.COLOR_SWAP) to GMEM
//     at the pixel minus RB_WINDOW_OFFSET, or with RB_MODE_CONTROL.GMEM_BYPASS straight to memory at RB_MRT_BUF_BASE.
//
// GMEM is linear per buffer (TILE_32X32's swizzle is not documented, 19). Anything the model cannot follow (an unknown opcode, an unsupported
// format or instruction, an access outside GMEM) goes into `errors`, so a test fails rather than passing on a guess.
#pragma once
#include <math.h>
#include <algorithm>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeAdrenoA3xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace drivertest {

namespace a3r = hardware::adreno_a3xx;

class A3xxRenderModel {
 public:
  explicit A3xxRenderModel(uint32_t gmem_bytes) : gmem(gmem_bytes, 0xcd) {}

  std::map<uint32_t, uint32_t> regs;
  std::vector<uint8_t> gmem;
  std::vector<std::string> errors;
  uint32_t bin[4] = {};
  uint32_t ibs = 0, rendered_draws = 0, binning_draws = 0, binning_vertices = 0, resolves = 0, workaround_draws = 0;
  uint64_t fragments = 0, culled = 0;

  // Runs an IB of `dwords` at `address` (FakeAdrenoA3xxGpu::run_ib). False only when the stream itself is malformed.
  bool run(uint32_t address, uint32_t dwords, int level = 0) {
    ++ibs;
    if (level > 3) return error("IBs nested too deep"), false;
    uint32_t at = 0;
    while (at < dwords) {
      const uint32_t h = rd32(address + 4 * at);
      const uint32_t type = h >> 30;
      if (type == 2) {
        ++at;
        continue;
      }
      const uint32_t count = ((h >> 16) & 0x3fff) + 1;
      if (type == 1 || at + 1 + count > dwords || (type == 3 && (h & 0x8000))) return error("malformed packet"), false;
      std::vector<uint32_t> p(count);
      for (uint32_t i = 0; i < count; ++i) p[i] = rd32(address + 4 * (at + 1 + i));
      if (type == 0) {
        const uint32_t reg = h & 0x7fff;
        const bool same = (h >> 15) & 1;
        for (uint32_t i = 0; i < count; ++i) regs[same ? reg : reg + i] = p[i];
      } else if (!packet(static_cast<uint8_t>((h >> 8) & 0x7f), p, level)) {
        return false;
      }
      at += 1 + count;
    }
    return true;
  }

  uint32_t reg(uint32_t r) const { return regs.count(r) ? regs.at(r) : 0; }

 private:
  // --- memory ---
  static uint8_t* host(uint32_t address) { return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(address)); }
  static uint32_t rd32(uint32_t address) {
    uint32_t v;
    memcpy(&v, host(address), 4);
    return v;
  }
  static void wr32(uint32_t address, uint32_t v) { memcpy(host(address), &v, 4); }
  uint8_t* gmem_at(uint32_t offset, uint32_t bytes) {
    if (uint64_t{offset} + bytes > gmem.size()) {
      error("GMEM access out of range");
      return nullptr;
    }
    return gmem.data() + offset;
  }
  void error(const std::string& what) {
    if (errors.size() < 32) errors.push_back(what);
  }

  // --- state ---
  std::vector<uint64_t> code_[2];                 // VS, FS: the last CP_LOAD_STATE of each shader block
  uint32_t constants_[2][256 * 4] = {};
  uint32_t tex_samp_[32][2] = {}, tex_const_[32][4] = {}, tex_mip_[32 * 14] = {};

  bool packet(uint8_t opcode, const std::vector<uint32_t>& p, int level) {
    namespace pk = a3r::pkt;
    switch (opcode) {
      case pk::kOpNop:
      case pk::kOpWaitForIdle:
      case pk::kOpInvalidateState:
      case pk::kOpSetBinData:
      case pk::kOpEventWrite: return true;
      case pk::kOpMemWrite:
        for (size_t i = 1; i < p.size(); ++i) wr32(p[0] + 4 * static_cast<uint32_t>(i - 1), p[i]);
        return true;
      case pk::kOpRegRmw:
        if (p.size() < 3) return error("short CP_REG_RMW"), false;
        regs[p[0]] = (reg(p[0]) & p[1]) | p[2];
        return true;
      case 0x4c:   // CP_SET_BIN
        if (p.size() < 3) return error("short CP_SET_BIN"), false;
        bin[0] = p[1] & 0xffff;
        bin[1] = p[1] >> 16;
        bin[2] = p[2] & 0xffff;
        bin[3] = p[2] >> 16;
        return true;
      case pk::kOpIndirectBufferPfd:
      case 0x3f:   // CP_INDIRECT_BUFFER
        if (p.size() < 2) return error("short IB"), false;
        return run(p[0], p[1], level + 1);
      case pk::kOpLoadState: load_state(p); return true;
      case pk::kOpDrawIndx: draw(p); return true;
      case pk::kOpDrawIndx2:
        if (mode() != a3r::enums::a3xx_render_mode::kRbResolvePass) error("CP_DRAW_INDX_2 outside the resolve pass");
        ++workaround_draws;
        return true;
      default: error("unknown opcode " + std::to_string(opcode)); return true;
    }
  }

  void load_state(const std::vector<uint32_t>& p) {
    namespace pk = a3r::pkt;
    namespace pe = a3r::pkt_enums;
    if (p.size() < 2) return error("short CP_LOAD_STATE");
    const uint32_t block = pk::kLoadState_0_StateBlock.take(p[0]), src = pk::kLoadState_0_StateSrc.take(p[0]);
    const uint32_t units = pk::kLoadState_0_NumUnit.take(p[0]), dst = pk::kLoadState_0_DstOff.take(p[0]);
    const uint32_t type = pk::kLoadState_1_StateType.take(p[1]);
    const uint32_t ext = pk::kLoadState_1_ExtSrcAddr.take(p[1]) << 2;
    const bool direct = src == pe::adreno_state_src::kSsDirect;
    if (!direct && src != pe::adreno_state_src::kSsIndirect) return error("CP_LOAD_STATE source");
    auto word = [&](uint32_t i) { return direct ? (i + 2 < p.size() ? p[i + 2] : 0u) : rd32(ext + 4 * i); };
    namespace sb = pe::adreno_state_block;
    const bool shader_block = block == sb::kSbVertShader || block == sb::kSbFragShader;
    const uint32_t stage = block == sb::kSbVertShader || block == sb::kSbVertTex || block == sb::kSbVertMipaddr ? 0 : 1;
    if (shader_block && type == pe::adreno_state_type::kStShader) {
      // NUM_UNIT 32-byte units of 4 instructions.
      std::vector<uint64_t>& code = code_[stage];
      code.assign(units * 4, 0);
      for (uint32_t i = 0; i < units * 4; ++i) code[i] = uint64_t{word(2 * i)} | uint64_t{word(2 * i + 1)} << 32;
    } else if (shader_block) {
      // Constants: DST_OFF and NUM_UNIT count half vec4s.
      for (uint32_t i = 0; i < units * 2; ++i)
        if (dst * 2 + i < 256 * 4) constants_[stage][dst * 2 + i] = word(i);
    } else if (block == sb::kSbFragTex && type == pe::adreno_state_type::kStShader) {
      for (uint32_t n = 0; n < units; ++n)
        if (dst + n < 32) tex_samp_[dst + n][0] = word(2 * n), tex_samp_[dst + n][1] = word(2 * n + 1);
    } else if (block == sb::kSbFragTex) {
      for (uint32_t n = 0; n < units; ++n)
        if (dst + n < 32)
          for (uint32_t k = 0; k < 4; ++k) tex_const_[dst + n][k] = word(4 * n + k);
    } else if (block == sb::kSbFragMipaddr) {
      for (uint32_t n = 0; n < units; ++n)
        if (dst + n < 32 * 14) tex_mip_[dst + n] = word(n);
    } else {
      error("CP_LOAD_STATE of a vertex texture block");
    }
  }

  uint32_t mode() const { return a3r::reg::kRbModeControl_RenderMode.take(reg(a3r::reg::kRbModeControl)); }

  // --- vertices ---
  struct Vertex {
    float pos[4] = {};          // clip space
    float win[3] = {};          // window x, y, z
    float inv_w = 1;
    std::map<uint32_t, uint32_t> varyings;   // location -> bits
  };

  bool fetch_and_shade(uint32_t index, Vertex* v, bool binning) {
    namespace rg = a3r::reg;
    const uint32_t control0 = reg(rg::kVfdControl0);
    const uint32_t decodes = rg::kVfdControl0_Strmdecinstrcnt.take(control0);
    A3xxShaderIo io;
    for (uint32_t j = 0; j < decodes && j < 16; ++j) {
      const uint32_t f0 = reg(rg::kVfdFetchInstr0.at(j)), address = reg(rg::kVfdFetchInstr1.at(j)), d = reg(rg::kVfdDecodeInstr.at(j));
      const uint32_t stride = rg::kVfdFetchInstr0_Bufstride.take(f0);
      const uint32_t format = rg::kVfdDecodeInstr_Format.take(d), mask = rg::kVfdDecodeInstr_Writemask.take(d), regid = rg::kVfdDecodeInstr_Regid.take(d);
      if (rg::kVfdFetchInstr0_Instanced.take(f0)) return error("instanced fetch"), false;
      namespace vf = a3r::enums::a3xx_vtx_fmt;
      uint32_t components = 0;
      bool unorm8 = false;
      if (format == vf::kVfmt32Float) components = 1;
      else if (format == vf::kVfmt3232Float) components = 2;
      else if (format == vf::kVfmt323232Float) components = 3;
      else if (format == vf::kVfmt32323232Float) components = 4;
      else if (format == vf::kVfmt8Unorm) components = 1, unorm8 = true;
      else return error("vertex format " + std::to_string(format)), false;
      const uint32_t base = address + index * stride;
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(mask >> c & 1)) continue;
        uint32_t value;
        if (c < components) {
          value = unorm8 ? a3_bits(host(base)[0] / 255.0f) : rd32(base + 4 * c);
        } else if (rg::kVfdDecodeInstr_Constfill.take(d)) {
          value = c == 3 ? a3_bits(1.0f) : 0u;
        } else {
          continue;
        }
        if (regid + c >= 0xc0) return error("vertex decode register"), false;
        io.r[regid + c] = value;
      }
    }
    io.constants = constants_[0];
    io.constant_count = 256 * 4;
    A3xxShaderInterpreter vs;
    if (!vs.run(code_[0], io)) return error("vertex shader: " + vs.error), false;
    if (binning) return true;
    const uint32_t posreg = rg::kSpVsParamReg_Posregid.take(reg(rg::kSpVsParamReg));
    if (posreg + 3 >= 0xc0) return error("no position register"), false;
    for (uint32_t c = 0; c < 4; ++c) v->pos[c] = a3_float(io.r[posreg + c]);
    for (uint32_t n = 0; n < 8; ++n) {
      const uint32_t out = reg(rg::kSpVsOut.at(n));
      for (uint32_t half = 0; half < 2; ++half) {
        const uint32_t mask = half ? rg::kSpVsOut_BCompmask.take(out) : rg::kSpVsOut_ACompmask.take(out);
        const uint32_t regid = half ? rg::kSpVsOut_BRegid.take(out) : rg::kSpVsOut_ARegid.take(out);
        if (mask == 0) continue;
        const uint32_t slot = 2 * n + half;
        const uint32_t dst = reg(rg::kSpVsVpcDst.at(slot / 4));
        const uint32_t loc = (dst >> (8 * (slot % 4))) & 0x7f;
        uint32_t k = 0;
        for (uint32_t c = 0; c < 4; ++c)
          if (mask >> c & 1) {
            if (regid + c < 0xc0) v->varyings[loc + k] = io.r[regid + c];
            ++k;
          }
      }
    }
    // Viewport (11.7): the offsets already hold translate - 0.5, so pixel centres are at integer window coordinates.
    const float w = v->pos[3];
    if (!(w > 0)) return error("w <= 0 (the model does not clip)"), false;
    v->inv_w = 1.0f / w;
    const float nx = v->pos[0] * v->inv_w, ny = v->pos[1] * v->inv_w, nz = v->pos[2] * v->inv_w;
    v->win[0] = nx * a3_float(reg(rg::kGrasClVportXscale)) + a3_float(reg(rg::kGrasClVportXoffset));
    v->win[1] = ny * a3_float(reg(rg::kGrasClVportYscale)) + a3_float(reg(rg::kGrasClVportYoffset));
    v->win[2] = nz * a3_float(reg(rg::kGrasClVportZscale)) + a3_float(reg(rg::kGrasClVportZoffset));
    return true;
  }

  void draw(const std::vector<uint32_t>& p) {
    namespace pk = a3r::pkt;
    namespace pe = a3r::pkt_enums;
    if (p.size() < 3 || p[2] == 0) return;   // the dummy draws of 16
    const uint32_t initiator = p[1], count = p[2];
    const uint32_t prim = pk::kDrawIndx_1_PrimType.take(initiator);
    const uint32_t m = mode();
    namespace rm = a3r::enums::a3xx_render_mode;
    if (m == rm::kRbResolvePass) {
      if (prim != pe::pc_di_primtype::kDiPtRectlist) error("resolve without a RECTLIST");
      return resolve();
    }
    if (pk::kDrawIndx_1_NumInstances.take(initiator) != 0) return error("instanced draw");
    const bool dma = pk::kDrawIndx_1_SourceSelect.take(initiator) == pe::pc_di_src_sel::kDiSrcSelDma;
    const uint32_t index_bytes = pk::kDrawIndx_1_IndexSize.take(initiator) ? 4 : pk::kDrawIndx_1_SmallIndex.take(initiator) ? 1 : 2;
    if (dma && p.size() < 5) return error("indexed draw without its index buffer");
    const uint32_t offset = reg(a3r::reg::kVfdIndexOffset);
    auto vertex_index = [&](uint32_t i) {
      if (!dma) return i + offset;
      const uint32_t a = p[3] + i * index_bytes;
      const uint32_t raw = index_bytes == 4 ? rd32(a) : index_bytes == 2 ? uint32_t{host(a)[0]} | uint32_t{host(a)[1]} << 8 : host(a)[0];
      return raw + offset;
    };
    if (m == rm::kRbTilingPass) {
      ++binning_draws;
      for (uint32_t i = 0; i < count; ++i) {
        Vertex v;
        if (!fetch_and_shade(vertex_index(i), &v, true)) return;
        ++binning_vertices;
      }
      return;
    }
    if (m != rm::kRbRenderingPass) return error("draw in render mode " + std::to_string(m));
    ++rendered_draws;
    std::vector<Vertex> vertices(count);
    for (uint32_t i = 0; i < count; ++i)
      if (!fetch_and_shade(vertex_index(i), &vertices[i], false)) return;
    if (prim == pe::pc_di_primtype::kDiPtRectlist) {
      for (uint32_t i = 0; i + 1 < count; i += 2) rectangle(vertices[i], vertices[i + 1]);
    } else if (prim == pe::pc_di_primtype::kDiPtTrilist) {
      for (uint32_t i = 0; i + 2 < count; i += 3) triangle(vertices[i], vertices[i + 1], vertices[i + 2]);
    } else {
      error("primitive type " + std::to_string(prim));
    }
  }

  // --- rasterization ---
  struct Scissor {
    int32_t x0, y0, x1, y1;   // inclusive
  };
  Scissor scissor() const {
    namespace rg = a3r::reg;
    const uint32_t wtl = reg(rg::kGrasScWindowScissorTl), wbr = reg(rg::kGrasScWindowScissorBr);
    const uint32_t stl = reg(rg::kGrasScScreenScissorTl), sbr = reg(rg::kGrasScScreenScissorBr);
    Scissor s;
    s.x0 = static_cast<int32_t>(std::max(rg::kGrasScWindowScissorTl_X.take(wtl), rg::kGrasScScreenScissorTl_X.take(stl)));
    s.y0 = static_cast<int32_t>(std::max(rg::kGrasScWindowScissorTl_Y.take(wtl), rg::kGrasScScreenScissorTl_Y.take(stl)));
    s.x1 = static_cast<int32_t>(std::min(rg::kGrasScWindowScissorBr_X.take(wbr), rg::kGrasScScreenScissorBr_X.take(sbr)));
    s.y1 = static_cast<int32_t>(std::min(rg::kGrasScWindowScissorBr_Y.take(wbr), rg::kGrasScScreenScissorBr_Y.take(sbr)));
    return s;
  }

  void rectangle(const Vertex& a, const Vertex& b) {
    const Scissor s = scissor();
    const float x0 = std::min(a.win[0], b.win[0]), x1 = std::max(a.win[0], b.win[0]);
    const float y0 = std::min(a.win[1], b.win[1]), y1 = std::max(a.win[1], b.win[1]);
    for (int32_t y = std::max<int32_t>(s.y0, static_cast<int32_t>(floorf(y0))); y <= s.y1 && y < y1 + 1; ++y) {
      for (int32_t x = std::max<int32_t>(s.x0, static_cast<int32_t>(floorf(x0))); x <= s.x1 && x < x1 + 1; ++x) {
        const float fx = static_cast<float>(x), fy = static_cast<float>(y);
        if (fx < x0 || fx >= x1 || fy < y0 || fy >= y1) continue;
        const float u = (fx - a.win[0]) / (b.win[0] - a.win[0]), v = (fy - a.win[1]) / (b.win[1] - a.win[1]);
        auto varying = [&](uint32_t location) {
          const float va = a3_float(a.varyings.count(location) ? a.varyings.at(location) : 0);
          const float vb = a3_float(b.varyings.count(location) ? b.varyings.at(location) : 0);
          const float t = (location % 2) == 0 ? u : v;   // x components along x, y components along y
          return a3_bits(va + (vb - va) * t);
        };
        fragment(x, y, a.win[2], varying);
      }
    }
  }

  void triangle(const Vertex& v0, const Vertex& v1, const Vertex& v2) {
    namespace rg = a3r::reg;
    const float area = (v1.win[0] - v0.win[0]) * (v2.win[1] - v0.win[1]) - (v2.win[0] - v0.win[0]) * (v1.win[1] - v0.win[1]);
    if (area == 0) return;
    const uint32_t su = reg(rg::kGrasSuModeControl);
    const bool clockwise = area > 0;   // in window coordinates (y down)
    const bool front = rg::kGrasSuModeControl_FrontCw.take(su) ? clockwise : !clockwise;
    if ((front && rg::kGrasSuModeControl_CullFront.take(su)) || (!front && rg::kGrasSuModeControl_CullBack.take(su))) {
      ++culled;
      return;
    }
    const Vertex* v[3] = {&v0, &v1, &v2};
    if (!clockwise) std::swap(v[1], v[2]);   // orient so the edge functions are positive inside
    const float a = fabsf(area);
    const Scissor s = scissor();
    const float minx = std::min({v0.win[0], v1.win[0], v2.win[0]}), maxx = std::max({v0.win[0], v1.win[0], v2.win[0]});
    const float miny = std::min({v0.win[1], v1.win[1], v2.win[1]}), maxy = std::max({v0.win[1], v1.win[1], v2.win[1]});
    auto edge = [](const Vertex* p, const Vertex* q, float x, float y) {
      return (q->win[0] - p->win[0]) * (y - p->win[1]) - (q->win[1] - p->win[1]) * (x - p->win[0]);
    };
    // Top-left rule in y-down coordinates with clockwise orientation: a top edge is horizontal going right, a left edge goes up.
    auto owns = [](const Vertex* p, const Vertex* q) {
      const float dx = q->win[0] - p->win[0], dy = q->win[1] - p->win[1];
      return (dy == 0 && dx > 0) || dy < 0;
    };
    for (int32_t y = std::max<int32_t>(s.y0, static_cast<int32_t>(floorf(miny))); y <= s.y1 && y <= static_cast<int32_t>(ceilf(maxy)); ++y) {
      for (int32_t x = std::max<int32_t>(s.x0, static_cast<int32_t>(floorf(minx))); x <= s.x1 && x <= static_cast<int32_t>(ceilf(maxx)); ++x) {
        const float fx = static_cast<float>(x), fy = static_cast<float>(y);
        float e[3] = {edge(v[1], v[2], fx, fy), edge(v[2], v[0], fx, fy), edge(v[0], v[1], fx, fy)};
        const bool own[3] = {owns(v[1], v[2]), owns(v[2], v[0]), owns(v[0], v[1])};
        bool inside = true;
        for (int k = 0; k < 3; ++k) inside = inside && (e[k] > 0 || (e[k] == 0 && own[k]));
        if (!inside) continue;
        const float b[3] = {e[0] / a, e[1] / a, e[2] / a};
        const float z = b[0] * v[0]->win[2] + b[1] * v[1]->win[2] + b[2] * v[2]->win[2];
        const float q = b[0] * v[0]->inv_w + b[1] * v[1]->inv_w + b[2] * v[2]->inv_w;
        auto varying = [&](uint32_t location) {
          float sum = 0;
          for (int k = 0; k < 3; ++k) {
            const auto it = v[k]->varyings.find(location);
            sum += b[k] * v[k]->inv_w * a3_float(it != v[k]->varyings.end() ? it->second : 0);
          }
          return a3_bits(sum / q);
        };
        fragment(x, y, z, varying);
      }
    }
  }

  // --- textures ---
  bool sample(uint32_t samp, uint32_t tex, float s, float t, float out[4]) {
    namespace rg = a3r::reg;
    const uint32_t slot = 16 + tex, sslot = 16 + samp;
    if (slot >= 32 || sslot >= 32) return false;
    const uint32_t* d = tex_const_[slot];
    const uint32_t fmt = rg::kTexConst0_Fmt.take(d[0]);
    const uint32_t width = rg::kTexConst1_Width.take(d[1]), height = rg::kTexConst1_Height.take(d[1]);
    const uint32_t pitch = rg::kTexConst2_Pitch.take(d[2]);
    const uint32_t base = tex_mip_[slot * 14];
    if (rg::kTexConst0_Type.take(d[0]) != a3r::enums::a3xx_tex_type::kA3xxTex2d || rg::kTexConst0_TileMode.take(d[0]) != 0 || width == 0 ||
        height == 0 || base == 0) {
      error("texture descriptor");
      return false;
    }
    namespace tf = a3r::enums::a3xx_tex_fmt;
    const bool float32 = fmt == tf::kTfmt32Float || fmt == tf::kTfmtZ32Float;   // (Z32_FLOAT: the depth restore's view, depth in x)
    if (fmt != tf::kTfmt8888Unorm && !float32) {
      error("texture format " + std::to_string(fmt));
      return false;
    }
    const uint32_t s0 = tex_samp_[sslot][0];
    const bool linear = rg::kTexSamp0_XyMag.take(s0) == a3r::enums::a3xx_tex_filter::kA3xxTexLinear;
    const uint32_t wrap_s = rg::kTexSamp0_WrapS.take(s0), wrap_t = rg::kTexSamp0_WrapT.take(s0);
    auto wrap = [](int32_t i, uint32_t size, uint32_t mode) {
      if (mode == a3r::enums::a3xx_tex_clamp::kA3xxTexRepeat) return static_cast<uint32_t>(((i % int32_t(size)) + int32_t(size)) % int32_t(size));
      return static_cast<uint32_t>(std::min<int32_t>(std::max<int32_t>(i, 0), int32_t(size) - 1));
    };
    auto texel = [&](uint32_t x, uint32_t y, float c[4]) {
      const uint32_t a = base + y * pitch + x * 4;
      if (fmt == tf::kTfmt8888Unorm) {
        for (int k = 0; k < 4; ++k) c[k] = host(a)[k] / 255.0f;
      } else {
        c[0] = a3_float(rd32(a));
        c[1] = c[2] = 0;
        c[3] = 1;
      }
    };
    float raw[4] = {};
    if (!linear) {
      texel(wrap(static_cast<int32_t>(floorf(s * width)), width, wrap_s), wrap(static_cast<int32_t>(floorf(t * height)), height, wrap_t), raw);
    } else {
      const float u = s * width - 0.5f, v = t * height - 0.5f;
      const int32_t x0 = static_cast<int32_t>(floorf(u)), y0 = static_cast<int32_t>(floorf(v));
      const float fu = u - x0, fv = v - y0;
      float c00[4], c10[4], c01[4], c11[4];
      texel(wrap(x0, width, wrap_s), wrap(y0, height, wrap_t), c00);
      texel(wrap(x0 + 1, width, wrap_s), wrap(y0, height, wrap_t), c10);
      texel(wrap(x0, width, wrap_s), wrap(y0 + 1, height, wrap_t), c01);
      texel(wrap(x0 + 1, width, wrap_s), wrap(y0 + 1, height, wrap_t), c11);
      for (int k = 0; k < 4; ++k) raw[k] = (c00[k] * (1 - fu) + c10[k] * fu) * (1 - fv) + (c01[k] * (1 - fu) + c11[k] * fu) * fv;
    }
    const uint32_t swiz[4] = {rg::kTexConst0_SwizX.take(d[0]), rg::kTexConst0_SwizY.take(d[0]), rg::kTexConst0_SwizZ.take(d[0]),
                              rg::kTexConst0_SwizW.take(d[0])};
    for (int k = 0; k < 4; ++k) out[k] = swiz[k] < 4 ? raw[swiz[k]] : swiz[k] == a3r::enums::a3xx_tex_swiz::kA3xxTexOne ? 1.0f : 0.0f;
    return true;
  }

  // --- the pixel ---
  static bool compare(uint32_t func, float a, float b) {
    switch (func) {
      case 0: return false;
      case 1: return a < b;
      case 2: return a == b;
      case 3: return a <= b;
      case 4: return a > b;
      case 5: return a != b;
      case 6: return a >= b;
      default: return true;
    }
  }
  static float half_to_float(uint32_t h) {
    const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 0x1f, mantissa = h & 0x3ff;
    float v = exponent == 0 ? mantissa / 1024.0f * powf(2, -14) : (1 + mantissa / 1024.0f) * powf(2, static_cast<float>(exponent) - 15);
    return sign ? -v : v;
  }
  // The four components of a colour in the memory order a swap gives (a3xx_color_swap): WZYX bytes x y z w, WXYZ z y x w, ZYXW w x y z, XYZW w z y x.
  static void swap_order(uint32_t swap, int order[4]) {
    static constexpr int kOrders[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 0, 1, 2}, {3, 2, 1, 0}};
    for (int k = 0; k < 4; ++k) order[k] = kOrders[swap & 3][k];
  }
  float factor(uint32_t f, const float src[4], const float dst[4], const float constant[4], int channel) {
    const bool alpha = channel == 3;
    switch (f) {
      case 0x0: return 0;
      case 0x1: return 1;
      case 0x4: return src[channel];
      case 0x5: return 1 - src[channel];
      case 0x6: return src[3];
      case 0x7: return 1 - src[3];
      case 0x8: return dst[channel];
      case 0x9: return 1 - dst[channel];
      case 0xa: return dst[3];
      case 0xb: return 1 - dst[3];
      case 0xc: return constant[channel];
      case 0xd: return 1 - constant[channel];
      case 0xe: return constant[3];
      case 0xf: return 1 - constant[3];
      case 0x10: return alpha ? 1 : std::min(src[3], 1 - dst[3]);
      default: error("blend factor " + std::to_string(f)); return 0;
    }
  }

  template <class Varying>
  void fragment(int32_t x, int32_t y, float z, const Varying& varying) {
    namespace rg = a3r::reg;
    const uint32_t mode_control = reg(rg::kRbModeControl);
    const bool bypass = rg::kRbModeControl_GmemBypass.take(mode_control) != 0;
    const uint32_t window = reg(rg::kRbWindowOffset);
    const int32_t gx = x - static_cast<int32_t>(rg::kRbWindowOffset_X.take(window)), gy = y - static_cast<int32_t>(rg::kRbWindowOffset_Y.take(window));
    if (gx < 0 || gy < 0) return error("pixel left of or above the window offset");
    ++fragments;
    A3xxShaderIo io;
    io.constants = constants_[1];
    io.constant_count = 256 * 4;
    io.varying = varying;
    io.sample = [this](uint32_t samp, uint32_t tex, float s, float t, float out[4]) { return sample(samp, tex, s, t, out); };
    A3xxShaderInterpreter fs;
    if (!fs.run(code_[1], io)) return error("fragment shader: " + fs.error);
    // Depth.
    const uint32_t dc = reg(rg::kRbDepthControl);
    const uint32_t output = reg(rg::kSpFsOutputReg);
    float depth = z;
    if (rg::kRbDepthControl_FragWritesZ.take(dc)) {
      if (!rg::kSpFsOutputReg_DepthEnable.take(output)) return error("FRAG_WRITES_Z without the FS depth output");
      depth = a3_float(io.r[rg::kSpFsOutputReg_DepthRegid.take(output) & 0xff]);
    }
    if (rg::kRbDepthControl_ZTestEnable.take(dc) || rg::kRbDepthControl_ZWriteEnable.take(dc)) {
      if (bypass) return error("depth in bypass mode");
      const uint32_t info = reg(rg::kRbDepthInfo);
      const uint32_t base = rg::kRbDepthInfo_DepthBase.take(info) << rg::kRbDepthInfo_DepthBaseShift;
      const uint32_t pitch = reg(rg::kRbDepthPitch) << 3;
      const uint32_t format = rg::kRbDepthInfo_DepthFormat.take(info);
      uint8_t* at = gmem_at(base + static_cast<uint32_t>(gy) * pitch + static_cast<uint32_t>(gx) * 4, 4);
      if (!at) return;
      uint32_t stored;
      memcpy(&stored, at, 4);
      float current;
      uint32_t written;
      const float clamped = std::min(std::max(depth, 0.0f), 1.0f);
      if (format == a3r::enums::adreno_rb_depth_format::kDepthx32) {
        current = a3_float(stored);
        written = a3_bits(depth);
      } else if (format == a3r::enums::adreno_rb_depth_format::kDepthx248) {
        current = static_cast<float>(stored & 0xffffff) / 16777215.0f;
        written = (stored & 0xff000000u) | static_cast<uint32_t>(lrintf(clamped * 16777215.0f));
      } else {
        return error("depth format " + std::to_string(format));
      }
      if (rg::kRbDepthControl_ZTestEnable.take(dc) && !compare(rg::kRbDepthControl_Zfunc.take(dc), depth, current)) return;
      if (rg::kRbDepthControl_ZWriteEnable.take(dc)) memcpy(at, &written, 4);
    }
    if (rg::kRbRenderControl_DisableColorPipe.take(reg(rg::kRbRenderControl))) return;
    const uint32_t targets = rg::kRbModeControl_Mrt.take(mode_control) + 1;
    const float constant[4] = {half_to_float(rg::kRbBlendRed_Float.take(reg(rg::kRbBlendRed))),
                               half_to_float(rg::kRbBlendGreen_Float.take(reg(rg::kRbBlendRed + 1))),
                               half_to_float(rg::kRbBlendBlue_Float.take(reg(rg::kRbBlendRed + 2))),
                               half_to_float(rg::kRbBlendAlpha_Float.take(reg(rg::kRbBlendRed + 3)))};
    for (uint32_t n = 0; n < targets; ++n) {
      const uint32_t control = reg(rg::kRbMrtControl.at(n));
      const uint32_t mask = rg::kRbMrtControl_ComponentEnable.take(control);
      if (mask == 0) continue;
      const uint32_t info = reg(rg::kRbMrtBufInfo.at(n));
      if (rg::kRbMrtBufInfo_ColorFormat.take(info) != a3r::enums::a3xx_color_fmt::kRbR8g8b8a8Unorm) return error("colour format");
      const uint32_t mrt = reg(rg::kSpFsMrt.at(n));
      const uint32_t regid = rg::kSpFsMrt_Regid.take(mrt);
      if (rg::kSpFsMrt_HalfPrecision.take(mrt) || regid + 3 >= 0xc0) return error("FS colour output register");
      const uint32_t base = rg::kRbMrtBufBase_ColorBufBase.take(reg(rg::kRbMrtBufBase.at(n))) << 5;
      const uint32_t pitch = rg::kRbMrtBufInfo_ColorBufPitch.take(info) << 5;
      const uint32_t offset = static_cast<uint32_t>(gy) * pitch + static_cast<uint32_t>(gx) * 4;
      uint8_t* at = bypass ? host(base + offset) : gmem_at(base + offset, 4);
      if (!at) return;
      int order[4];
      swap_order(rg::kRbMrtBufInfo_ColorSwap.take(info), order);
      float src[4], dst[4];
      for (int k = 0; k < 4; ++k) {
        src[k] = std::min(std::max(a3_float(io.r[regid + k]), 0.0f), 1.0f);
        dst[k] = at[order[k]] / 255.0f;
      }
      float result[4];
      if (rg::kRbMrtControl_Blend.take(control)) {
        const uint32_t bc = reg(rg::kRbMrtBlendControl.at(n));
        for (int k = 0; k < 4; ++k) {
          const bool alpha = k == 3;
          const uint32_t sf = alpha ? rg::kRbMrtBlendControl_AlphaSrcFactor.take(bc) : rg::kRbMrtBlendControl_RgbSrcFactor.take(bc);
          const uint32_t df = alpha ? rg::kRbMrtBlendControl_AlphaDestFactor.take(bc) : rg::kRbMrtBlendControl_RgbDestFactor.take(bc);
          const uint32_t op = alpha ? rg::kRbMrtBlendControl_AlphaBlendOpcode.take(bc) : rg::kRbMrtBlendControl_RgbBlendOpcode.take(bc);
          const float s = src[k] * factor(sf, src, dst, constant, k), d = dst[k] * factor(df, src, dst, constant, k);
          float r = 0;
          switch (op) {
            case 0: r = s + d; break;
            case 1: r = s - d; break;
            case 2: r = d - s; break;
            case 3: r = std::min(src[k], dst[k]); break;
            case 4: r = std::max(src[k], dst[k]); break;
            default: error("blend opcode"); break;
          }
          result[k] = std::min(std::max(r, 0.0f), 1.0f);
        }
      } else {
        for (int k = 0; k < 4; ++k) result[k] = src[k];
      }
      for (int k = 0; k < 4; ++k)
        if (mask >> k & 1) at[order[k]] = static_cast<uint8_t>(lrintf(result[k] * 255.0f));
    }
  }

  // --- 11.10 resolve ---
  void resolve() {
    namespace rg = a3r::reg;
    ++resolves;
    const uint32_t control = reg(rg::kRbCopyControl);
    const uint32_t gmem_base = rg::kRbCopyControl_GmemBase.take(control) << 14;
    const uint32_t copy_mode = rg::kRbCopyControl_Mode.take(control);
    const uint32_t dest = rg::kRbCopyDestBase_Base.take(reg(rg::kRbCopyDestBase)) << rg::kRbCopyDestBase_BaseShift;
    const uint32_t pitch = reg(rg::kRbCopyDestPitch) << 5;
    const uint32_t info = reg(rg::kRbCopyDestInfo);
    const uint32_t format = rg::kRbCopyDestInfo_Format.take(info);
    namespace cm = a3r::enums::adreno_rb_copy_control_mode;
    const bool colour = copy_mode == cm::kRbCopyResolve;
    if (!colour && copy_mode != cm::kRbCopyDepthStencil) return error("resolve copy mode");
    if (format != a3r::enums::a3xx_color_fmt::kRbR8g8b8a8Unorm && format != a3r::enums::a3xx_color_fmt::kRbR32Float) return error("resolve format");
    const uint32_t window = reg(rg::kRbWindowOffset);
    if (rg::kRbWindowOffset_X.take(window) != bin[0] || rg::kRbWindowOffset_Y.take(window) != bin[1]) error("resolve: window offset is not the bin");
    const uint32_t br = reg(rg::kGrasScWindowScissorBr);
    const uint32_t right = rg::kGrasScWindowScissorBr_X.take(br), bottom = rg::kGrasScWindowScissorBr_Y.take(br);
    const uint32_t bin_width = rg::kRbRenderControl_BinWidth.take(reg(rg::kRbRenderControl)) << 5;
    int order[4];
    swap_order(rg::kRbCopyDestInfo_Swap.take(info), order);
    const uint32_t mask = rg::kRbCopyDestInfo_ComponentEnable.take(info);
    for (uint32_t y = bin[1]; y <= bin[3] && y <= bottom; ++y) {
      for (uint32_t x = bin[0]; x <= bin[2] && x <= right; ++x) {
        const uint8_t* s = gmem_at(gmem_base + (y - bin[1]) * bin_width * 4 + (x - bin[0]) * 4, 4);
        if (!s) return;
        uint8_t* d = host(dest + y * pitch + x * 4);
        if (!colour || format == a3r::enums::a3xx_color_fmt::kRbR32Float) {
          memcpy(d, s, 4);
          continue;
        }
        for (int k = 0; k < 4; ++k)
          if (mask >> k & 1) d[order[k]] = s[k];   // GMEM holds x y z w in byte order; the swap orders them in memory
      }
    }
  }
};

}  // namespace drivertest
