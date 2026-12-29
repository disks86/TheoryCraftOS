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

// Host tests only: a model of the Gen4/G4X/Ironlake 3D pipeline that runs a batch the way docs/Hardware/Intel/Gen4Gen5.md section 11
// describes it, with every EU kernel the state points at executed on the EU models (tests/FakeIntelEuShaderMachine.hpp for the vertex
// and pixel kernels, tests/FakeIntelGen4Eu.hpp for the clip and setup kernels). It reads its state from GPU memory through the pointers
// of the batch, not from the driver's descriptions.
//
// Stages:
//   VF    3DSTATE_VERTEX_BUFFERS / _ELEMENTS / _INDEX_BUFFER (11.5): formats R32G32B32A32/R32G32B32/R32G32/R32_FLOAT and R8G8B8A8_UNORM;
//         component controls 0 to 4; sequential and indexed (8/16/32-bit) access with the base vertex.
//   VS    VS_STATE (11.6): the kernel as SIMD4x2 (two vertices per thread), r0 with the scratch pointer, the CURBE part at the dispatch
//         start (constant read offset/length in 256-bit units), then one register per element (vertex 0 in DW0-3, vertex 1 in DW4-7);
//         the VUE is what the kernel writes to the URB.
//   CLIP  CLIP_STATE (11.8): per-vertex outcodes against the view volume and the guard band of CLIP_VIEWPORT; trivial accept when every
//         vertex is inside the guard band and the depth range, trivial reject when all are outside one view-volume plane, otherwise the
//         clip kernel with the OR of the outcodes in r0 DW2 (bits 31:26 X min, X max, Y min, Y max, Z min, Z max), the vertices from
//         register 1 (read length each); its output entries (a fan, a strip or a point) go on.
//   SF    SF_STATE / SF_VIEWPORT (11.9): the viewport transform, the destination origin bias of 0.5, the provoking vertex selects, no
//         culling (the model refuses another cull mode), the setup kernel with the payload of 11.9 (r1 topology, provoking vertex,
//         determinant, deltas; r2 z and 1/w; the vertices from slot 2).
//   WM    WM_STATE (11.10): pixels whose centre is inside the triangle (top-left rule), on the line or in the point (the rules at
//         rasterize_line and rasterize_point: one-pixel and wider aliased lines, square points of the state's width) and inside the scissor and the drawing
//         rectangle, in subspans of 2x2, SIMD8 (two subspans) or SIMD16 (four) as the state enables; the payload r0 (pixel mask in the
//         low word of DW0), r1 (plane origin = vertex 0 after the bias, subspan origins, pixel mask), the depth registers the IZ table
//         (EU unit, iz_entry) gives for the WM and CC state, the CURBE part at the dispatch start, then the setup rows.
//   CC    COLOR_CALC_STATE (11.11): depth test and write against a Y-tiled D32_FLOAT depth buffer (3DSTATE_DEPTH_BUFFER), blending with
//         ADD and the factors ZERO, ONE, SRC_ALPHA, INV_SRC_ALPHA, writes to a linear B8G8R8A8_UNORM or R8G8B8A8_UNORM target through
//         binding table entry 0 (RENDER_SURFACE_STATE), the channel write disables.
//
// Assumptions of this model (not given by the document in this detail):
//   - The URB "transpose" swizzle of a setup write stores, for each slot of the pair, two rows: components 0 and 1, then 2 and 3, each
//     as (Cx, Cy, 0, C0) per component, which is the setup data layout the windower hands the pixel kernel (ExecutionUnitIsa.md
//     11.12.9). The four rows of pair i start at row 4 * i.
//   - Vertices are not reordered before the setup kernel (V0 is the first vertex of the triangle as assembled; the kernel's planes are
//     relative to V0 whatever the order).
//   - Structures are read through the generated field tables of IntelGen4Commands.hpp (checked against the Commands companion by the
//     generator), so a field position wrong in the companion is not caught here.
//   - Memory has no tiling swizzle (the board model's DRB setting gives none).
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "FakeIntelGen4Eu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFragmentPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayloadTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"

namespace fake_intel_gen4_render {

namespace ig = hardware::intel_gen4;
namespace eu = hardware::intel_eu;
using fake_intel_eu_shader::Placed;

// GPU memory: a flat range of the GGTT, or (with `page` set) the GGTT itself: `page` gives the host bytes of the 4 KiB page at a
// GGTT address (page aligned), or null where nothing is mapped.
struct Memory {
  uint32_t base = 0;
  std::vector<uint8_t> bytes;
  std::function<uint8_t*(uint32_t)> page;
  bool in(uint32_t a, uint32_t n) const {
    if (!page) return a >= base && uint64_t{a - base} + n <= bytes.size();
    if (n == 0) return true;
    const uint64_t last = uint64_t{a} + n - 1;
    if (last > 0xFFFFFFFFull) return false;
    for (uint64_t p = a & ~uint64_t{4095}; p <= last; p += 4096)
      if (!page(static_cast<uint32_t>(p))) return false;
    return true;
  }
  uint8_t* at(uint32_t a) { return &bytes[a - base]; }
  uint8_t* byte(uint32_t a) const {
    uint8_t* p = page(a & ~4095u);
    return p ? p + (a & 4095u) : nullptr;
  }
  uint32_t r32(uint32_t a) const {
    uint32_t v = 0;
    if (!page) {
      memcpy(&v, &bytes[a - base], 4);
      return v;
    }
    for (uint32_t k = 0; k < 4; ++k)
      if (const uint8_t* b = byte(a + k)) v |= uint32_t{*b} << (8 * k);
    return v;
  }
  void w32(uint32_t a, uint32_t v) {
    if (!page) {
      memcpy(&bytes[a - base], &v, 4);
      return;
    }
    for (uint32_t k = 0; k < 4; ++k)
      if (uint8_t* b = byte(a + k)) *b = static_cast<uint8_t>(v >> (8 * k));
  }
};

inline float bf(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}
inline uint32_t fb(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

struct Vue {
  std::vector<uint32_t> d;   // slots * 4 dwords
  float f(uint32_t slot, uint32_t c) const { return bf(d[slot * 4 + c]); }
};

struct Stats {
  uint32_t vs_threads = 0, clip_threads = 0, sf_threads = 0, ps_threads = 0;
  uint32_t trivially_accepted = 0, trivially_rejected = 0, clipped = 0;
  uint32_t pixels_shaded = 0, pixels_written = 0, depth_failed = 0;
  uint32_t draws = 0;
};

class RenderModel {
 public:
  RenderModel(ig::Group group, Memory& memory) : group_(group), gen_(ig::gen_index(group)), mem_(memory) {}

  // Runs a batch (dwords from the batch's start). False with error() on anything the model does not have or the document forbids.
  bool run(const std::vector<uint32_t>& batch) {
    size_t i = 0;
    while (i < batch.size()) {
      const uint32_t h = batch[i];
      const uint32_t type = h >> 29;
      uint32_t len = 1;
      if (type == 0) {
        const uint32_t op = (h >> 23) & 0x3F;
        if (op == 0x0A) return true;   // MI_BATCH_BUFFER_END
        len = op < 0x10 ? 1u : (h & 0x3Fu) + 2u;
      } else if (type == 3) {
        // PIPELINE_SELECT and 3DSTATE_VF_STATISTICS are single dwords without a length field (their headers differ per generation).
        const uint32_t slot = ig::gen_slot(gen_), top = h & 0xFFFF0000u;
        const bool single = top == ig::cmd::PipelineSelect::kHeader[slot] || top == ig::cmd::StateVfStatistics3d::kHeader[slot];
        len = single ? 1u : (h & 0xFFu) + 2u;
      } else if (type == 2) {
        len = (h & 0xFFu) + 2u;
      } else {
        return fail("a command of an unknown client");
      }
      if (i + len > batch.size()) return fail("a command running past the batch");
      std::vector<uint32_t> c(batch.begin() + long(i), batch.begin() + long(i + len));
      if (type == 3 && !render_command(c)) return false;
      i += len;
    }
    return fail("a batch without MI_BATCH_BUFFER_END");
  }

  const char* error() const { return error_; }
  const Stats& stats() const { return stats_; }

 private:
  bool fail(const char* why) {
    if (!error_) error_ = why;
    return false;
  }
  template <size_t N>
  static bool is(const std::vector<uint32_t>& c, const uint32_t (&header)[N], ig::GenIndex g) {
    const uint32_t want = header[ig::gen_slot(g)];
    return want != 0 && (c[0] & 0xFFFF0000u) == (want & 0xFFFF0000u);
  }
  uint64_t field(const std::vector<uint32_t>& c, const ig::GenField& f) const {
    return ig::unpack(ArrayView<const uint32_t>(c.data(), c.size()), gen_, f);
  }
  bool read_state(uint32_t address, uint32_t dwords, std::vector<uint32_t>& out) {
    if (!mem_.in(address, dwords * 4)) return fail("a state pointer outside memory");
    out.resize(dwords);
    for (uint32_t i = 0; i < dwords; ++i) out[i] = mem_.r32(address + 4 * i);
    return true;
  }

  bool render_command(const std::vector<uint32_t>& c) {
    namespace cm = ig::cmd;
    if (is(c, cm::StateBaseAddress::kHeader, gen_)) {
      if (field(c, cm::StateBaseAddress::kGeneralStateBaseAddressModifyEnable)) general_ = uint32_t(field(c, cm::StateBaseAddress::kGeneralStateBaseAddress)) << 12;
      if (field(c, cm::StateBaseAddress::kSurfaceStateBaseAddressModifyEnable)) surface_ = uint32_t(field(c, cm::StateBaseAddress::kSurfaceStateBaseAddress)) << 12;
      pointers_valid_ = false;   // 11.1: the pointers must be sent again
      return true;
    }
    if (is(c, cm::StatePipelinedPointers3d::kHeader, gen_)) {
      vs_ = general_ + (uint32_t(field(c, cm::StatePipelinedPointers3d::kPointerToVsState)) << 5);
      gs_enable_ = field(c, cm::StatePipelinedPointers3d::kGsEnable) != 0;
      clip_enable_ = field(c, cm::StatePipelinedPointers3d::kClipEnable) != 0;
      clip_ = general_ + (uint32_t(field(c, cm::StatePipelinedPointers3d::kPointerToClipState)) << 5);
      sf_ = general_ + (uint32_t(field(c, cm::StatePipelinedPointers3d::kPointerToSfState)) << 5);
      wm_ = general_ + (uint32_t(field(c, cm::StatePipelinedPointers3d::kPointerToWmState)) << 5);
      cc_ = general_ + (uint32_t(field(c, cm::StatePipelinedPointers3d::kPointerToColorCalcState)) << 5);
      pointers_valid_ = true;
      return true;
    }
    if (is(c, cm::StateBindingTablePointers3d::kHeader, gen_)) {
      ps_binding_ = surface_ + (uint32_t(field(c, cm::StateBindingTablePointers3d::kPointerToPsBindingTable)) << 5);
      return true;
    }
    if (is(c, cm::UrbFence::kHeader, gen_)) {
      // 11.3 erratum: the three dwords must not cross 64 bytes (the model cannot see the batch offset here; the test checks it).
      vs_fence_ = uint32_t(field(c, cm::UrbFence::kVsFence));
      sf_fence_ = uint32_t(field(c, cm::UrbFence::kSfFence));
      return true;
    }
    if (is(c, cm::ConstantBuffer::kHeader, gen_)) {
      curbe_valid_ = field(c, cm::ConstantBuffer::kValid) != 0;
      curbe_ = uint32_t(field(c, cm::ConstantBuffer::kBufferStartingAddress)) << 6;
      curbe_units_ = uint32_t(field(c, cm::ConstantBuffer::kBufferLength)) + 1;
      return true;
    }
    if (is(c, cm::StateDrawingRectangle3d::kHeader, gen_)) {
      rect_[0] = uint32_t(field(c, cm::StateDrawingRectangle3d::kClippedDrawingRectangleXMin));
      rect_[1] = uint32_t(field(c, cm::StateDrawingRectangle3d::kClippedDrawingRectangleYMin));
      rect_[2] = uint32_t(field(c, cm::StateDrawingRectangle3d::kClippedDrawingRectangleXMax));
      rect_[3] = uint32_t(field(c, cm::StateDrawingRectangle3d::kClippedDrawingRectangleYMax));
      return true;
    }
    if (is(c, cm::StateDepthBuffer3d::kHeader, gen_)) {
      depth_type_ = uint32_t(field(c, cm::StateDepthBuffer3d::kSurfaceType));
      depth_format_ = uint32_t(field(c, cm::StateDepthBuffer3d::kSurfaceFormat));
      depth_pitch_ = uint32_t(field(c, cm::StateDepthBuffer3d::kSurfacePitch)) + 1;
      depth_tiled_ = field(c, cm::StateDepthBuffer3d::kTiledSurface) != 0;
      depth_ywalk_ = field(c, cm::StateDepthBuffer3d::kTileWalk) != 0;
      depth_address_ = uint32_t(field(c, cm::StateDepthBuffer3d::kSurfaceBaseAddress));
      depth_width_ = uint32_t(field(c, cm::StateDepthBuffer3d::kWidth)) + 1;
      depth_height_ = uint32_t(field(c, cm::StateDepthBuffer3d::kHeight)) + 1;
      return true;
    }
    if (is(c, cm::StateConstantColor3d::kHeader, gen_)) {
      for (uint32_t k = 0; k < 4; ++k) constant_color_[k] = bf(c[1 + k]);
      return true;
    }
    if (is(c, cm::StateVertexBuffers3d::kHeader, gen_)) {
      if ((c.size() - 1) % 4 != 0) return fail("3DSTATE_VERTEX_BUFFERS length");
      for (size_t at = 1; at < c.size(); at += 4) {
        std::vector<uint32_t> s(c.begin() + long(at), c.begin() + long(at + 4));
        const uint32_t index = uint32_t(ig::unpack(ArrayView<const uint32_t>(s.data(), 4), gen_, ig::state::VertexBufferState::kVertexBufferIndex));
        if (index >= 17) return fail("a vertex buffer index past 16");
        Vb& vb = vbs_[index];
        vb.pitch = uint32_t(ig::unpack(ArrayView<const uint32_t>(s.data(), 4), gen_, ig::state::VertexBufferState::kBufferPitch));
        vb.address = s[1];
        vb.end = s[2];   // Ironlake: the last valid byte; 965/G4X: Max Index (the model does not bounds-check there)
        vb.valid = true;
      }
      return true;
    }
    if (is(c, cm::StateVertexElements3d::kHeader, gen_)) {
      if ((c.size() - 1) % 2 != 0) return fail("3DSTATE_VERTEX_ELEMENTS length");
      elements_.clear();
      for (size_t at = 1; at < c.size(); at += 2) {
        const ArrayView<const uint32_t> s(&c[at], 2);
        namespace ve = ig::state::VertexElementState;
        Ve e;
        e.buffer = uint32_t(ig::unpack(s, gen_, ve::kVertexBufferIndex));
        e.valid = ig::unpack(s, gen_, ve::kValid) != 0;
        e.format = uint32_t(ig::unpack(s, gen_, ve::kSourceElementFormat));
        e.offset = uint32_t(ig::unpack(s, gen_, ve::kSourceElementOffset));
        e.control[0] = uint32_t(ig::unpack(s, gen_, ve::kComponent0Control));
        e.control[1] = uint32_t(ig::unpack(s, gen_, ve::kComponent1Control));
        e.control[2] = uint32_t(ig::unpack(s, gen_, ve::kComponent2Control));
        e.control[3] = uint32_t(ig::unpack(s, gen_, ve::kComponent3Control));
        e.destination = uint32_t(ig::unpack(s, gen_, ve::kDestinationElementOffset));
        elements_.push_back(e);
      }
      return true;
    }
    if (is(c, cm::StateIndexBuffer3d::kHeader, gen_)) {
      index_format_ = uint32_t(field(c, cm::StateIndexBuffer3d::kIndexFormat));
      index_address_ = uint32_t(field(c, cm::StateIndexBuffer3d::kBufferStartingAddress));
      index_end_ = uint32_t(field(c, cm::StateIndexBuffer3d::kBufferEndingAddress));
      return true;
    }
    if (is(c, cm::Primitive3d::kHeader, gen_)) return primitive(c);
    // The remaining state of the prologue (PIPELINE_SELECT, STATE_SIP, AA line, stipple, VF statistics, depth offset clamp, CS_URB_STATE,
    // PIPE_CONTROL): nothing the model draws with.
    return true;
  }

  // --- 11.5 vertex fetch ---
  struct Vb {
    bool valid = false;
    uint32_t pitch = 0, address = 0, end = 0;
  };
  struct Ve {
    uint32_t buffer = 0, format = 0, offset = 0, destination = 0;
    bool valid = false;
    uint32_t control[4] = {};
  };

  bool fetch(uint32_t vertex, std::vector<uint32_t>& out) {
    out.assign(elements_.size() * 4, 0);
    for (size_t e = 0; e < elements_.size(); ++e) {
      const Ve& el = elements_[e];
      if (!el.valid) return fail("an invalid vertex element");
      if (el.destination != 4 * e) return fail("a vertex element at another VUE offset than 4 * i");
      uint32_t src[4] = {0, 0, 0, fb(1.0f)};
      uint32_t comps = 0;
      const Vb& vb = vbs_[el.buffer & 31u];
      if (!vb.valid) return fail("a vertex element of an unset buffer");
      const uint32_t a = vb.address + vertex * vb.pitch + el.offset;
      switch (el.format) {
        case ig::format::kR32g32b32a32Float: comps = 4; break;
        case ig::format::kR32g32b32Float: comps = 3; break;
        case ig::format::kR32g32Float: comps = 2; break;
        case ig::format::kR32Float: comps = 1; break;
        case ig::format::kR8g8b8a8Unorm: comps = 0; break;
        default: return fail("a vertex format the model does not have");
      }
      if (comps) {
        if (!mem_.in(a, 4 * comps)) return fail("a vertex fetch outside memory");
        for (uint32_t k = 0; k < comps; ++k) src[k] = mem_.r32(a + 4 * k);
      } else {
        if (!mem_.in(a, 4)) return fail("a vertex fetch outside memory");
        const uint32_t v = mem_.r32(a);
        for (uint32_t k = 0; k < 4; ++k) src[k] = fb(float((v >> (8 * k)) & 0xFF) / 255.0f);
        comps = 4;
      }
      for (uint32_t k = 0; k < 4; ++k) {
        uint32_t v = 0;
        switch (el.control[k]) {
          case 0: v = 0; break;   // no store: the register keeps 0 in the model
          case 1:
            if (k >= comps) return fail("store source of a component the format does not have");
            v = src[k];
            break;
          case 2: v = 0; break;
          case 3: v = fb(1.0f); break;
          case 4: v = 1; break;
          default: return fail("vertex/instance ID components are not modelled");
        }
        out[e * 4 + k] = v;
      }
    }
    return true;
  }

  // --- the kernels ---
  bool load_kernel(uint32_t address, std::vector<Placed>& code) {
    // The kernel runs until the first all-zero instruction (the padding after it; opcode 0 is illegal).
    std::vector<uint64_t> q;
    for (uint32_t a = address;; a += 8) {
      if (!mem_.in(a, 16)) return fail("a kernel running past memory");
      const uint64_t lo = uint64_t(mem_.r32(a)) | uint64_t(mem_.r32(a + 4)) << 32;
      const uint64_t hi = uint64_t(mem_.r32(a + 8)) | uint64_t(mem_.r32(a + 12)) << 32;
      if (lo == 0 && hi == 0) break;
      q.push_back(lo);
      if (q.size() > 65536) return fail("a kernel without end");
    }
    // A compacted instruction may leave an odd qword before the zero padding: keep what decodes.
    if (!fake_intel_gen4_eu::decode_program(ig::eu_device(group_), q.data(), q.size(), code)) return fail("a kernel that does not decode");
    return true;
  }
  bool kernel_at(uint32_t pointer_field, std::vector<Placed>& code) {
    // 965/G4X: relative to the general base; Ironlake: to the instruction base (0 in this model: the driver sets 0).
    return load_kernel(general_ + (pointer_field << 6), code);
  }
  bool curbe_rows(uint32_t offset256, uint32_t length256, std::vector<uint32_t>& out) {
    out.assign(length256 * 8, 0);
    if (length256 == 0) return true;
    if (!curbe_valid_) return fail("a unit reads constants without a valid CONSTANT_BUFFER");
    if (offset256 + length256 > curbe_units_ * 2) return fail("a constant read past the CURBE");
    for (uint32_t i = 0; i < length256 * 8; ++i) out[i] = mem_.r32(curbe_ + offset256 * 32 + 4 * i);
    return true;
  }

  bool run_vs(const std::vector<std::vector<uint32_t>>& inputs, std::vector<Vue>& out) {
    namespace vs = ig::state::VsState;
    std::vector<uint32_t> s;
    if (!read_state(vs_, 7, s)) return false;
    const ArrayView<const uint32_t> v(s.data(), s.size());
    if (!ig::unpack(v, gen_, vs::kEnable)) return fail("VS function disabled");
    std::vector<Placed> code;
    if (!kernel_at(uint32_t(ig::unpack(v, gen_, vs::kKernelStartPointer)), code)) return false;
    const uint32_t start = uint32_t(ig::unpack(v, gen_, vs::kDispatchGrfStartRegisterForUrbData));
    const uint32_t clen = uint32_t(ig::unpack(v, gen_, vs::kConstantUrbEntryReadLength));
    const uint32_t coff = uint32_t(ig::unpack(v, gen_, vs::kConstantUrbEntryReadOffset));
    const uint32_t vlen = uint32_t(ig::unpack(v, gen_, vs::kVertexUrbEntryReadLength));
    const uint32_t vue_rows = uint32_t(ig::unpack(v, gen_, vs::kUrbEntryAllocationSize)) + 1;
    if (clen == 0) return fail("a VS without a constant read (11.4: the VS hangs)");
    std::vector<uint32_t> consts;
    if (!curbe_rows(coff, clen, consts)) return false;
    const uint32_t elements = uint32_t(elements_.size());
    if (vlen * 2 < elements) return fail("a VS vertex read length shorter than the elements");
    for (size_t first = 0; first < inputs.size(); first += 2) {
      fake_intel_eu_shader::Machine m(ig::eu_generation(group_), false);
      const uint32_t n = inputs.size() - first >= 2 ? 2u : 1u;
      m.dispatch = n == 2 ? 0xFFu : 0x0Fu;
      m.set_dword(0, 5, 0x00000400u);   // scratch pointer
      for (uint32_t i = 0; i < clen * 8; ++i) m.set_dword(start + i / 8, i % 8, consts[i]);
      for (uint32_t e = 0; e < elements; ++e)
        for (uint32_t k = 0; k < 4; ++k)
          for (uint32_t vi = 0; vi < n; ++vi) m.set_dword(start + clen + e, 4 * vi + k, inputs[first + vi][e * 4 + k]);
      ++stats_.vs_threads;
      if (!m.run(code.data(), uint32_t(code.size()))) return fail(m.error ? m.error : "vertex kernel");
      for (uint32_t vi = 0; vi < n; ++vi) {
        Vue vue;
        vue.d.assign(vue_rows * 16, 0);
        for (uint32_t i = 0; i < m.urb_count; ++i) {
          const fake_intel_eu_shader::UrbWrite& w = m.urb[i];
          if (w.handle != 0x100 + vi) continue;
          if (w.slot >= vue_rows * 4) return fail("a VUE write past the entry's allocation size");
          for (uint32_t k = 0; k < 4; ++k) vue.d[w.slot * 4 + k] = fb(w.v[k]);
        }
        out.push_back(vue);
      }
    }
    return true;
  }

  // --- 11.3 / 11.8 clipping ---
  struct ClipState {
    bool enable = true;
    uint32_t mode = 0;
    bool d3d = false;
    bool guard_band = false, xy = false, z = false;
    float gb[4] = {};
    uint32_t read_length = 0, constant_length = 0;
    std::vector<Placed> code;
  };
  bool load_clip(ClipState& cs) {
    namespace cl = ig::state::ClipState;
    std::vector<uint32_t> s;
    if (!read_state(clip_, 11, s)) return false;
    const ArrayView<const uint32_t> v(s.data(), s.size());
    cs.mode = uint32_t(ig::unpack(v, gen_, cl::kClipMode));
    cs.d3d = ig::unpack(v, gen_, cl::kApiMode) != 0;
    cs.guard_band = ig::unpack(v, gen_, cl::kGuardbandCliptestEnable) != 0;
    cs.xy = ig::unpack(v, gen_, cl::kViewportXyCliptestEnable) != 0;
    cs.z = ig::unpack(v, gen_, cl::kViewportZCliptestEnable) != 0;
    cs.read_length = uint32_t(ig::unpack(v, gen_, cl::kVertexUrbEntryReadLength));
    cs.constant_length = uint32_t(ig::unpack(v, gen_, cl::kConstantUrbEntryReadLength));
    const uint32_t vp = general_ + (uint32_t(ig::unpack(v, gen_, cl::kClipperViewportStatePointer)) << 5);
    std::vector<uint32_t> g;
    if (!read_state(vp, 4, g)) return false;
    for (uint32_t k = 0; k < 4; ++k) cs.gb[k] = bf(g[k]);   // xmin, xmax, ymin, ymax
    if (cs.constant_length != 0) return fail("user clip planes are not modelled");
    return kernel_at(uint32_t(ig::unpack(v, gen_, cl::kKernelStartPointer)), cs.code);
  }
  // Outcodes of one vertex: bit p for the kernel's plane order (0 z <= w, 1 z >= -w (or 0), 2 y <= w, 3 y >= -w, 4 x <= w, 5 x >= -w);
  // bits 8..11 the guard band x max, x min, y max, y min.
  uint32_t outcode(const ClipState& cs, const Vue& v) const {
    const float x = v.f(2, 0), y = v.f(2, 1), z = v.f(2, 2), w = v.f(2, 3);
    uint32_t o = 0;
    o |= uint32_t(z > w) << 0;
    o |= uint32_t(cs.d3d ? z < 0 : z < -w) << 1;
    o |= uint32_t(y > w) << 2;
    o |= uint32_t(y < -w) << 3;
    o |= uint32_t(x > w) << 4;
    o |= uint32_t(x < -w) << 5;
    o |= uint32_t(x > cs.gb[1] * w) << 8;
    o |= uint32_t(x < cs.gb[0] * w) << 9;
    o |= uint32_t(y > cs.gb[3] * w) << 10;
    o |= uint32_t(y < cs.gb[2] * w) << 11;
    o |= uint32_t(w <= 0) << 12;
    return o;
  }

  // One primitive (1 to 3 vertices) through the clipper: the primitives that come out (as vertex lists of the same class).
  bool clip(const ClipState& cs, const std::vector<Vue>& in, uint32_t topology, std::vector<std::vector<Vue>>& out) {
    uint32_t all_and = 0xFFFFFFFFu, any_or = 0;
    for (const Vue& v : in) {
      const uint32_t o = outcode(cs, v);
      all_and &= o;
      any_or |= o;
    }
    if (all_and & 0x3Fu) {
      ++stats_.trivially_rejected;
      return true;
    }
    const uint32_t needs = (any_or & 0x3u) | ((any_or >> 8) & 0xFu) | ((any_or >> 12) & 1u);
    if (!needs) {
      ++stats_.trivially_accepted;
      out.push_back(in);
      return true;
    }
    ++stats_.clipped;
    ++stats_.clip_threads;
    fake_intel_gen4_eu::FfThread th(ig::eu_generation(group_));
    th.sync_stage = true;
    const uint32_t dw2 = ((any_or & 0x3Fu) << 26) | topology;
    th.set_r0(0x30, dw2, 0x9);
    const uint32_t nr = cs.read_length;
    for (size_t k = 0; k < in.size(); ++k)
      for (uint32_t r = 0; r < nr; ++r)
        for (uint32_t d = 0; d < 8; ++d) th.m.set_dword(1 + uint32_t(k) * nr + r, d, r * 8 + d < in[k].d.size() ? in[k].d[r * 8 + d] : 0u);
    if (!th.run(cs.code)) return fail(th.error ? th.error : "clip kernel");
    std::vector<Vue> verts;
    for (uint32_t h : th.completed) {
      const fake_intel_gen4_eu::UrbEntry& e = th.entries[h];
      Vue v;
      v.d.assign(in[0].d.size(), 0);
      for (size_t r = 0; r < e.rows.size() && r * 8 < v.d.size(); ++r)
        for (uint32_t d = 0; d < 8 && r * 8 + d < v.d.size(); ++d) v.d[r * 8 + d] = e.rows[r][d];
      verts.push_back(v);
    }
    // The kernel emits a fan for triangles, a strip of two for lines, one point.
    if (in.size() == 3) {
      for (size_t k = 1; k + 1 < verts.size(); ++k) out.push_back({verts[0], verts[k], verts[k + 1]});
    } else if (in.size() == 2) {
      if (verts.size() == 2) out.push_back(verts);
    } else if (verts.size() == 1) {
      out.push_back(verts);
    }
    return true;
  }

  // --- 11.9 setup, 11.10 windower, 11.11 colour calculator ---
  struct Screen {
    float x, y, z, rhw;
  };
  struct Raster {
    std::vector<Placed> sf_code, ps_code;
    float m[6] = {};   // m00 m11 m22 m30 m31 m32
    uint32_t scissor[4] = {};
    bool scissor_enable = false;
    uint32_t sf_read_length = 0;
    uint32_t provoking_tri = 2, provoking_line = 1;
    float line_width = 1, point_width = 1;
    bool line_aa = false, last_pixel = false, point_from_vertex = false;
    // WM
    uint32_t ps_start = 0, ps_const_off = 0, ps_const_len = 0, ps_setup_len = 0;
    uint32_t simd = 8;
    bool kills = false, computed_depth = false, uses_source_depth = false, dispatch = false;
    // CC
    bool depth_test = false, depth_write = false, blend = false;
    uint32_t depth_func = 0;
    uint32_t src = 1, dst = 17, asrc = 1, adst = 17, func = 0, afunc = 0;
    bool independent_alpha = false;
    float min_depth = 0, max_depth = 1;
    // target
    uint32_t rt_address = 0, rt_pitch = 0, rt_width = 0, rt_height = 0, rt_format = 0, rt_disables = 0;
    bool rt_null = true;
    bool rt_blend = false;
  };

  bool load_raster(Raster& r) {
    std::vector<uint32_t> s;
    {
      namespace sf = ig::state::SfState;
      if (!read_state(sf_, 8, s)) return false;
      const ArrayView<const uint32_t> v(s.data(), s.size());
      if (!kernel_at(uint32_t(ig::unpack(v, gen_, sf::kKernelStartPointer)), r.sf_code)) return false;
      if (ig::unpack(v, gen_, sf::kCullMode) != 1) return fail("a cull mode other than none (the model does not cull)");
      if (!ig::unpack(v, gen_, sf::kViewportTransformEnable)) return fail("SF without the viewport transform");
      if (ig::unpack(v, gen_, sf::kVertexUrbEntryReadOffset) != 1) return fail("SF read offset other than 1 (11.9)");
      if (ig::unpack(v, gen_, sf::kDestinationOriginHorizontalBias) != 8 || ig::unpack(v, gen_, sf::kDestinationOriginVerticalBias) != 8)
        return fail("SF destination origin bias other than 0.5");
      r.sf_read_length = uint32_t(ig::unpack(v, gen_, sf::kVertexUrbEntryReadLength));
      r.scissor_enable = ig::unpack(v, gen_, sf::kScissorRectangleEnable) != 0;
      r.provoking_tri = uint32_t(ig::unpack(v, gen_, sf::kTriangleStripListProvokingVertexSelect));
      r.provoking_line = uint32_t(ig::unpack(v, gen_, sf::kLineStripListProvokingVertexSelect));
      r.line_width = float(ig::unpack(v, gen_, sf::kLineWidth)) / 2;    // u3.1
      r.line_aa = ig::unpack(v, gen_, sf::kAntialiasingEnable) != 0;
      r.last_pixel = ig::unpack(v, gen_, sf::kLastPixelEnable) != 0;
      r.point_width = float(ig::unpack(v, gen_, sf::kPointWidth)) / 8;  // u8.3
      r.point_from_vertex = ig::unpack(v, gen_, sf::kPointWidthSource) == 0;
      if (ig::unpack(v, gen_, sf::kSpritePointEnable)) return fail("sprite points are not modelled");
      const uint32_t vp = general_ + (uint32_t(ig::unpack(v, gen_, sf::kSetupViewportStateOffset)) << 5);
      std::vector<uint32_t> p;
      if (!read_state(vp, 8, p)) return false;
      for (uint32_t k = 0; k < 6; ++k) r.m[k] = bf(p[k]);
      r.scissor[0] = p[6] & 0xFFFF;
      r.scissor[1] = p[6] >> 16;
      r.scissor[2] = p[7] & 0xFFFF;
      r.scissor[3] = p[7] >> 16;
    }
    {
      namespace wm = ig::state::WmState;
      if (!read_state(wm_, gen_ == ig::GenIndex::Ironlake ? 11 : 8, s)) return false;
      const ArrayView<const uint32_t> v(s.data(), s.size());
      r.dispatch = ig::unpack(v, gen_, wm::kThreadDispatchEnable) != 0;
      const bool s8 = ig::unpack(v, gen_, wm::kN8PixelDispatchEnable) != 0, s16 = ig::unpack(v, gen_, wm::kN16PixelDispatchEnable) != 0;
      if (s8 == s16) return fail("the model dispatches exactly one width");
      r.simd = s8 ? 8 : 16;
      if (!kernel_at(uint32_t(ig::unpack(v, gen_, wm::kKernelStartPointer0)), r.ps_code)) return false;
      r.ps_start = uint32_t(ig::unpack(v, gen_, wm::kDispatchGrfStartRegisterForConstantSetupData0));
      r.ps_const_off = uint32_t(ig::unpack(v, gen_, wm::kConstantUrbEntryReadOffset));
      r.ps_const_len = uint32_t(ig::unpack(v, gen_, wm::kConstantUrbEntryReadLength));
      r.ps_setup_len = uint32_t(ig::unpack(v, gen_, wm::kSetupUrbEntryReadLength));
      if (ig::unpack(v, gen_, wm::kSetupUrbEntryReadOffset) != 0) return fail("a setup read offset other than 0");
      r.kills = ig::unpack(v, gen_, wm::kPixelShaderKillsPixel) != 0;
      r.computed_depth = ig::unpack(v, gen_, wm::kPixelShaderComputedDepth) != 0;
      r.uses_source_depth = ig::unpack(v, gen_, wm::kPixelShaderUsesSourceDepth) != 0;
    }
    {
      namespace cc = ig::state::ColorCalcState;
      if (!read_state(cc_, 8, s)) return false;
      const ArrayView<const uint32_t> v(s.data(), s.size());
      if (ig::unpack(v, gen_, cc::kStencilTestEnable)) return fail("the stencil test is not modelled");
      if (ig::unpack(v, gen_, cc::kAlphaTestEnable)) return fail("the alpha test is not modelled");
      if (ig::unpack(v, gen_, cc::kLogicOpEnable)) return fail("logic ops are not modelled");
      r.depth_test = ig::unpack(v, gen_, cc::kDepthTestEnable) != 0;
      r.depth_write = ig::unpack(v, gen_, cc::kDepthBufferWriteEnable) != 0;
      r.depth_func = uint32_t(ig::unpack(v, gen_, cc::kDepthTestFunction));
      r.blend = ig::unpack(v, gen_, cc::kColorBufferBlendEnable) != 0;
      r.src = uint32_t(ig::unpack(v, gen_, cc::kSourceBlendFactor));
      r.dst = uint32_t(ig::unpack(v, gen_, cc::kDestinationBlendFactor));
      r.func = uint32_t(ig::unpack(v, gen_, cc::kColorBlendFunction));
      r.independent_alpha = ig::unpack(v, gen_, cc::kIndependentAlphaBlendEnable) != 0;
      r.asrc = uint32_t(ig::unpack(v, gen_, cc::kSourceAlphaBlendFactor));
      r.adst = uint32_t(ig::unpack(v, gen_, cc::kDestinationAlphaBlendFactor));
      r.afunc = uint32_t(ig::unpack(v, gen_, cc::kAlphaBlendFunction));
      const uint32_t vp = general_ + (uint32_t(ig::unpack(v, gen_, cc::kCcViewportStatePointer)) << 5);
      std::vector<uint32_t> p;
      if (!read_state(vp, 2, p)) return false;
      r.min_depth = bf(p[0]);
      r.max_depth = bf(p[1]);
    }
    {
      // Binding table entry 0: the render target.
      if (!mem_.in(ps_binding_, 4)) return fail("the PS binding table outside memory");
      const uint32_t surf = surface_ + (mem_.r32(ps_binding_) & ~31u);
      namespace rs = ig::state::RenderSurfaceState;
      if (!read_state(surf, gen_ == ig::GenIndex::Gen4 ? 5 : 6, s)) return false;
      const ArrayView<const uint32_t> v(s.data(), s.size());
      const uint32_t type = uint32_t(ig::unpack(v, gen_, rs::kSurfaceType));
      r.rt_null = type == 7;
      if (!r.rt_null) {
        if (type != 1) return fail("a render target other than 2D");
        if (ig::unpack(v, gen_, rs::kTiledSurface)) return fail("tiled render targets are not modelled");
        r.rt_format = uint32_t(ig::unpack(v, gen_, rs::kSurfaceFormat));
        if (r.rt_format != 0x0C0 && r.rt_format != 0x0C7) return fail("a render target format the model does not have");
        r.rt_address = uint32_t(ig::unpack(v, gen_, rs::kSurfaceBaseAddress));
        r.rt_width = uint32_t(ig::unpack(v, gen_, rs::kWidth)) + 1;
        r.rt_height = uint32_t(ig::unpack(v, gen_, rs::kHeight)) + 1;
        r.rt_pitch = uint32_t(ig::unpack(v, gen_, rs::kSurfacePitch)) + 1;
        r.rt_disables = uint32_t(ig::unpack(v, gen_, rs::kColorBufferComponentWriteDisables));
        r.rt_blend = ig::unpack(v, gen_, rs::kColorBlendEnable) != 0;
      }
    }
    if (depth_type_ != 7 && (depth_format_ != 1 || !depth_tiled_ || !depth_ywalk_)) return fail("a depth buffer other than Y-tiled D32_FLOAT");
    return true;
  }

  uint32_t depth_address(uint32_t x, uint32_t y) const {
    // Y tiles: 128 bytes by 32 rows, in 16-byte columns of 32 rows (9.2).
    const uint32_t xb = x * 4;
    const uint32_t tile = (y / 32) * (depth_pitch_ / 128) + xb / 128;
    const uint32_t in_tile = ((xb % 128) / 16) * 512 + (y % 32) * 16 + (xb % 16);
    return depth_address_ + tile * 4096 + in_tile;
  }

  static float factor(uint32_t f, const float s[4], const float d[4], const float k[4], uint32_t comp, bool* ok) {
    namespace bfc = ig::enums::ColorBufferBlendFactor3d;
    switch (f) {
      case bfc::kZero: return 0;
      case bfc::kOne: return 1;
      case bfc::kSrcAlpha: return s[3];
      case bfc::kInvSrcAlpha: return 1 - s[3];
      case bfc::kSrcColor: return s[comp];
      case bfc::kDstColor: return d[comp];
      case bfc::kDstAlpha: return d[3];
      case bfc::kConstColor: return k[comp];
      default: *ok = false; return 0;
    }
  }

  bool write_pixel(const Raster& r, uint32_t x, uint32_t y, const float rgba[4]) {
    if (r.rt_null) return true;
    if (x >= r.rt_width || y >= r.rt_height) return true;
    const uint32_t a = r.rt_address + y * r.rt_pitch + x * 4;
    if (!mem_.in(a, 4)) return fail("a render target write outside memory");
    const uint32_t old = mem_.r32(a);
    const bool bgra = r.rt_format == 0x0C0;
    float d[4];
    for (uint32_t k = 0; k < 4; ++k) {
      const uint32_t byte = bgra && k < 3 ? 2 - k : k;
      d[k] = float((old >> (8 * byte)) & 0xFF) / 255.0f;
    }
    float s[4];
    for (uint32_t k = 0; k < 4; ++k) s[k] = rgba[k] < 0 ? 0 : (rgba[k] > 1 ? 1 : rgba[k]);
    float out[4];
    if (r.blend && r.rt_blend) {
      for (uint32_t k = 0; k < 4; ++k) {
        const bool alpha = k == 3 && r.independent_alpha;
        const uint32_t fs = alpha ? r.asrc : r.src, fd = alpha ? r.adst : r.dst, fn = alpha ? r.afunc : r.func;
        bool ok = true;
        const float a1 = factor(fs, s, d, constant_color_, k, &ok), a2 = factor(fd, s, d, constant_color_, k, &ok);
        if (!ok || fn != 0) return fail("a blend factor or function the model does not have");
        const float v = s[k] * a1 + d[k] * a2;
        out[k] = v < 0 ? 0 : (v > 1 ? 1 : v);
      }
    } else {
      for (uint32_t k = 0; k < 4; ++k) out[k] = s[k];
    }
    uint32_t value = old;
    // Write-disable bits: 0 blue, 1 green, 2 red, 3 alpha.
    const uint32_t disable_bit[4] = {2, 1, 0, 3};   // for R, G, B, A
    for (uint32_t k = 0; k < 4; ++k) {
      if ((r.rt_disables >> disable_bit[k]) & 1u) continue;
      const uint32_t byte = bgra && k < 3 ? 2 - k : k;
      const uint32_t b = uint32_t(lrintf(out[k] * 255.0f)) & 0xFF;
      value = (value & ~(0xFFu << (8 * byte))) | (b << (8 * byte));
    }
    mem_.w32(a, value);
    ++stats_.pixels_written;
    return true;
  }

  static bool compare(uint32_t f, float a, float b) {
    switch (f) {
      case 0: return true;
      case 1: return false;
      case 2: return a < b;
      case 3: return a == b;
      case 4: return a <= b;
      case 5: return a > b;
      case 6: return a != b;
      default: return a >= b;
    }
  }

  // The setup kernel for one primitive of `nv` vertices (11.9 payload: r1 topology, provoking vertex, determinant and deltas - for points
  // the point width in r1.3 -, r2 z and 1/w, then each vertex from slot 2), and the setup rows as the windower hands them to the pixel
  // kernel (the transpose of the model's assumption).
  bool run_setup(const Raster& r, const std::vector<Vue>& prim, const Screen* sc, uint32_t topology, uint32_t provoking, const float payload[5],
                 std::vector<uint32_t>& setup) {
    const uint32_t nv = uint32_t(prim.size());
    ++stats_.sf_threads;
    fake_intel_gen4_eu::FfThread th(ig::eu_generation(group_));
    th.set_r0(0x40, 0, 0x7);
    th.m.set_dword(1, 0, topology);
    th.m.set_dword(1, 1, provoking);
    for (uint32_t k = 0; k < 5; ++k) th.m.set_dword(1, 2 + k, fb(payload[k]));
    for (uint32_t k = 0; k < nv; ++k) {
      th.m.set_dword(2, 2 * k, fb(sc[k].z));
      th.m.set_dword(2, 2 * k + 1, fb(sc[k].rhw));
    }
    const uint32_t nr = r.sf_read_length;
    for (uint32_t k = 0; k < nv; ++k)
      for (uint32_t row = 0; row < nr; ++row)
        for (uint32_t d = 0; d < 8; ++d) {
          const uint32_t at = 8 + row * 8 + d;   // from slot 2
          th.m.set_dword(3 + k * nr + row, d, at < prim[k].d.size() ? prim[k].d[at] : 0u);
        }
    if (!th.run(r.sf_code)) return fail(th.error ? th.error : "setup kernel");
    auto it = th.entries.find(0x40);
    if (it == th.entries.end() || !it->second.complete) return fail("the setup kernel completed no entry");
    const fake_intel_gen4_eu::UrbEntry& sfe = it->second;
    setup.assign(r.ps_setup_len * 8, 0);
    for (uint32_t input = 0; input * 2 < r.ps_setup_len; ++input) {
      const uint32_t pair = input / 2, half = (input % 2) * 4;
      for (uint32_t c = 0; c < 4; ++c) {
        auto row = [&](uint32_t k) -> uint32_t {
          const uint32_t ri = 4 * pair + k;
          return ri < sfe.rows.size() ? sfe.rows[ri][half + c] : 0u;
        };
        const uint32_t reg = 2 * input + c / 2, dw = 4 * (c % 2);
        if (reg >= r.ps_setup_len) continue;
        setup[reg * 8 + dw] = row(0);
        setup[reg * 8 + dw + 1] = row(1);
        setup[reg * 8 + dw + 3] = row(2);
      }
    }
    return true;
  }

  // The window positions of a primitive's vertices: the viewport transform of slot 1 (NDC), then the 0.5 origin bias (pixel centres at
  // integer positions).
  void to_screen(const Raster& r, const std::vector<Vue>& prim, Screen* sc) const {
    for (size_t k = 0; k < prim.size(); ++k) {
      sc[k].x = r.m[0] * prim[k].f(1, 0) + r.m[3] - 0.5f;
      sc[k].y = r.m[1] * prim[k].f(1, 1) + r.m[4] - 0.5f;
      sc[k].z = r.m[2] * prim[k].f(1, 2) + r.m[5];
      sc[k].rhw = prim[k].f(1, 3);
    }
  }

  // The pixels of a box (window coordinates, inclusive) that `cover(px, py, &z)` accepts, clamped to the drawing rectangle and the
  // scissor, depth-tested and shaded in subspans of 2x2 (SIMD8: two, SIMD16: four along x).
  template <typename Cover>
  bool shade_box(const Raster& r, const std::vector<uint32_t>& setup, const Screen& v0, int64_t x0, int64_t y0, int64_t x1, int64_t y1, Cover&& cover) {
    std::vector<uint32_t> consts;
    if (!curbe_rows(r.ps_const_off, r.ps_const_len, consts)) return false;
    if (!r.dispatch) return true;   // no thread: nothing the kernel does is visible
    int64_t lim[4] = {int64_t(rect_[0]), int64_t(rect_[1]), int64_t(rect_[2]), int64_t(rect_[3])};
    if (r.scissor_enable) {
      lim[0] = lim[0] > int64_t(r.scissor[0]) ? lim[0] : int64_t(r.scissor[0]);
      lim[1] = lim[1] > int64_t(r.scissor[1]) ? lim[1] : int64_t(r.scissor[1]);
      lim[2] = lim[2] < int64_t(r.scissor[2]) ? lim[2] : int64_t(r.scissor[2]);
      lim[3] = lim[3] < int64_t(r.scissor[3]) ? lim[3] : int64_t(r.scissor[3]);
    }
    x0 = x0 < lim[0] ? lim[0] : x0;
    y0 = y0 < lim[1] ? lim[1] : y0;
    x1 = x1 > lim[2] ? lim[2] : x1;
    y1 = y1 > lim[3] ? lim[3] : y1;
    if (x0 > x1 || y0 > y1) return true;
    const uint32_t subspans = r.simd / 4;
    const int64_t bx0 = x0 & ~int64_t(1), by0 = y0 & ~int64_t(1);
    for (int64_t sy = by0; sy <= y1; sy += 2) {
      for (int64_t sx = bx0; sx <= x1; sx += 2 * int64_t(subspans)) {
        uint32_t mask = 0;
        uint16_t xs[4] = {}, ys[4] = {};
        float dz[16] = {};
        for (uint32_t s = 0; s < subspans; ++s) {
          xs[s] = uint16_t(sx + 2 * int64_t(s));
          ys[s] = uint16_t(sy);
          for (uint32_t i = 0; i < 4; ++i) {
            const int64_t px = sx + 2 * int64_t(s) + (i & 1), py = sy + (i >> 1);
            if (px < x0 || px > x1 || py < y0 || py > y1) continue;
            float z = 0;
            if (!cover(float(px), float(py), &z)) continue;
            dz[s * 4 + i] = z;
            if (depth_type_ != 7 && r.depth_test) {
              const uint32_t da = depth_address(uint32_t(px), uint32_t(py));
              if (!mem_.in(da, 4)) return fail("a depth access outside memory");
              if (!compare(r.depth_func, z, bf(mem_.r32(da)))) {
                ++stats_.depth_failed;
                continue;
              }
            }
            mask |= 1u << (s * 4 + i);
          }
        }
        if (!mask) continue;
        if (!shade(r, consts, setup, v0, mask, xs, ys, dz)) return false;
      }
    }
    return true;
  }

  // One primitive after clipping: a triangle, a line or a point.
  bool rasterize(const Raster& r, const std::vector<Vue>& prim, uint32_t topology) {
    const uint32_t nv = uint32_t(prim.size());
    if (nv == 2) return rasterize_line(r, prim, topology);
    if (nv == 1) return rasterize_point(r, prim, topology);
    if (nv != 3) return fail("a primitive of a vertex count the model does not rasterise");
    Screen sc[3];
    to_screen(r, prim, sc);
    const float dx0 = sc[1].x - sc[0].x, dx2 = sc[2].x - sc[0].x, dy0 = sc[1].y - sc[0].y, dy2 = sc[2].y - sc[0].y;
    const float det = dx0 * dy2 - dx2 * dy0;
    if (det == 0) return true;   // zero-area triangles produce no pixels
    const float payload[5] = {det, dx0, dx2, dy0, dy2};
    std::vector<uint32_t> setup;
    if (!run_setup(r, prim, sc, topology, r.provoking_tri, payload, setup)) return false;
    // Coverage at pixel centres (integer positions after the bias), top-left rule.
    float minx = sc[0].x, maxx = sc[0].x, miny = sc[0].y, maxy = sc[0].y;
    for (uint32_t k = 1; k < 3; ++k) {
      minx = fminf(minx, sc[k].x), maxx = fmaxf(maxx, sc[k].x);
      miny = fminf(miny, sc[k].y), maxy = fmaxf(maxy, sc[k].y);
    }
    const float sign = det > 0 ? 1.0f : -1.0f;
    auto edge = [&](uint32_t a, uint32_t b, float px, float py) {
      return sign * ((sc[b].x - sc[a].x) * (py - sc[a].y) - (sc[b].y - sc[a].y) * (px - sc[a].x));
    };
    auto cover = [&](float px, float py, float* z) {
      for (uint32_t e = 0; e < 3; ++e) {
        const uint32_t a = e, b = (e + 1) % 3;
        const float v = edge(a, b, px, py);
        if (v < 0) return false;
        if (v == 0) {
          // Top-left rule: an edge going "up" (top edge) or a left edge owns its pixels.
          const float ex = sign * (sc[b].x - sc[a].x), ey = sign * (sc[b].y - sc[a].y);
          if (!(ey < 0 || (ey == 0 && ex > 0))) return false;
        }
      }
      // Depth linear in screen space.
      const float a10 = sc[1].z - sc[0].z, a20 = sc[2].z - sc[0].z;
      const float cx = (a10 * dy2 - a20 * dy0) / det, cy = (a20 * dx0 - a10 * dx2) / det;
      *z = sc[0].z + cx * (px - sc[0].x) + cy * (py - sc[0].y);
      return true;
    };
    return shade_box(r, setup, sc[0], int64_t(floorf(minx)), int64_t(floorf(miny)), int64_t(ceilf(maxx)), int64_t(ceilf(maxy)), cover);
  }

  // A non-antialiased line (model's rule, after the parallelogram form of the hardware's zero-AA lines): along the major axis from the
  // first vertex (inclusive) to the second (exclusive unless the last pixel is enabled), across it the pixels whose centre lies within
  // half the line width of the line (the lower half-width inclusive, the upper exclusive). The width is the SF state's (u3.1; a width of
  // 0 is drawn as 1 pixel). The payload has dx0 and dy0 (no determinant: 0).
  bool rasterize_line(const Raster& r, const std::vector<Vue>& prim, uint32_t topology) {
    if (r.line_aa) return fail("antialiased lines are not modelled");
    Screen sc[2];
    to_screen(r, prim, sc);
    const float dx = sc[1].x - sc[0].x, dy = sc[1].y - sc[0].y;
    if (dx == 0 && dy == 0) return true;   // a zero-length line covers nothing
    const float payload[5] = {0, dx, 0, dy, 0};
    std::vector<uint32_t> setup;
    if (!run_setup(r, prim, sc, topology, r.provoking_line, payload, setup)) return false;
    const bool x_major = fabsf(dx) >= fabsf(dy);
    const float major = x_major ? dx : dy;
    const float half = (r.line_width > 0 ? r.line_width : 1.0f) / 2;
    auto cover = [&](float px, float py, float* z) {
      const float t = ((x_major ? px - sc[0].x : py - sc[0].y)) / major;
      if (t < 0 || t > 1 || (t == 1 && !r.last_pixel)) return false;
      const float across = x_major ? py - (sc[0].y + t * dy) : px - (sc[0].x + t * dx);
      if (across < -half || across >= half) return false;
      *z = sc[0].z + t * (sc[1].z - sc[0].z);
      return true;
    };
    const float minx = fminf(sc[0].x, sc[1].x) - half - 1, maxx = fmaxf(sc[0].x, sc[1].x) + half + 1;
    const float miny = fminf(sc[0].y, sc[1].y) - half - 1, maxy = fmaxf(sc[0].y, sc[1].y) + half + 1;
    return shade_box(r, setup, sc[0], int64_t(floorf(minx)), int64_t(floorf(miny)), int64_t(ceilf(maxx)), int64_t(ceilf(maxy)), cover);
  }

  // A point: the square of the SF state's point width (u8.3, from the state; per-vertex sizes are not modelled) centred on the vertex,
  // covering the pixel centres inside it (the left and top edges inclusive, the right and bottom exclusive). The payload carries the
  // width in r1.3.
  bool rasterize_point(const Raster& r, const std::vector<Vue>& prim, uint32_t topology) {
    if (r.point_from_vertex) return fail("per-vertex point sizes are not modelled");
    Screen sc[1];
    to_screen(r, prim, sc);
    const float width = r.point_width > 0 ? r.point_width : 1.0f;
    const float payload[5] = {0, width, 0, 0, 0};
    std::vector<uint32_t> setup;
    if (!run_setup(r, prim, sc, topology, 0, payload, setup)) return false;
    const float half = width / 2;
    auto cover = [&](float px, float py, float* z) {
      if (px < sc[0].x - half || px >= sc[0].x + half || py < sc[0].y - half || py >= sc[0].y + half) return false;
      *z = sc[0].z;
      return true;
    };
    return shade_box(r, setup, sc[0], int64_t(floorf(sc[0].x - half)), int64_t(floorf(sc[0].y - half)), int64_t(ceilf(sc[0].x + half)),
                     int64_t(ceilf(sc[0].y + half)), cover);
  }

  bool shade(const Raster& r, const std::vector<uint32_t>& consts, const std::vector<uint32_t>& setup, const Screen& v0, uint32_t mask,
             const uint16_t xs[4], const uint16_t ys[4], const float dz[16]) {
    ++stats_.ps_threads;
    fake_intel_eu_shader::Machine m(ig::eu_generation(group_), false);
    // The payload registers the windower delivers follow from the IZ table for the WM and CC state (11.12.9 of the EU document).
    const uint32_t iz = (r.kills ? 0x01u : 0u) | (r.computed_depth ? 0x02u : 0u) | (r.depth_write ? 0x04u : 0u) | (r.depth_test ? 0x08u : 0u);
    const eu::IzEntry& e = eu::iz_entry(uint8_t(iz));
    const bool sd = r.uses_source_depth || e.source_depth_in_payload;
    const bool aa = e.dest_stencil_in_payload;
    const bool dd = e.dest_depth_in_payload;
    uint32_t next = 2;
    const uint32_t depth_reg = next;
    if (sd) next += 2;
    const uint32_t aa_reg = next;
    if (aa) next += 1;
    const uint32_t dd_reg = next;
    if (dd) next += 2;
    if (r.ps_start != next) return fail("WM dispatch start does not follow the payload's depth registers");
    m.dispatch = mask;
    m.rt_has_depth = e.source_depth_to_rt || r.computed_depth;
    m.gen4_dest_depth = dd;
    m.gen4_aa = aa;
    m.set_dword(0, 0, mask & 0xFFFFu);
    m.set_dword(0, 5, 0x00000400u);
    m.set_fl(1, 0, v0.x);
    m.set_fl(1, 1, v0.y);
    for (uint32_t s = 0; s < 4; ++s) {
      m.set_word(1, 4 + 2 * s, xs[s]);
      m.set_word(1, 5 + 2 * s, ys[s]);
    }
    m.set_dword(1, 6, 0);
    m.set_dword(1, 7, mask & 0xFFFFu);
    for (uint32_t c = 0; c < r.simd; ++c) {
      if (sd) m.set_vfl(depth_reg, c, dz[c]);
      if (dd) m.set_vfl(dd_reg, c, 0.0f);
    }
    if (aa)
      for (uint32_t q = 0; q < 8; ++q) m.set_dword(aa_reg, q, 0);
    for (uint32_t i = 0; i < r.ps_const_len * 8; ++i) m.set_dword(r.ps_start + i / 8, i % 8, consts[i]);
    for (uint32_t i = 0; i < r.ps_setup_len * 8; ++i) m.set_dword(r.ps_start + r.ps_const_len + i / 8, i % 8, setup[i]);
    if (!m.run(r.ps_code.data(), uint32_t(r.ps_code.size()))) return fail(m.error ? m.error : "pixel kernel");
    for (uint32_t i = 0; i < m.rt_count; ++i) {
      const fake_intel_eu_shader::RtWrite& w = m.rt[i];
      if (w.bti != 0) return fail("a render target write through another binding table entry than 0");
      const uint32_t s = w.channel / 4, k = w.channel % 4;
      const uint32_t px = xs[s] + (k & 1), py = ys[s] + (k >> 1);
      ++stats_.pixels_shaded;
      if (depth_type_ != 7 && r.depth_write) {
        const float z = m.rt_has_depth && r.computed_depth ? w.depth : dz[w.channel];
        mem_.w32(depth_address(px, py), fb(z));
      }
      if (!write_pixel(r, px, py, w.rgba)) return false;
    }
    return true;
  }

  bool primitive(const std::vector<uint32_t>& c) {
    namespace p3 = ig::cmd::Primitive3d;
    if (!pointers_valid_) return fail("3DPRIMITIVE without the pipelined pointers after STATE_BASE_ADDRESS");
    if (gs_enable_) return fail("the GS stage is not modelled");
    ++stats_.draws;
    const uint32_t topology = uint32_t(field(c, p3::kPrimitiveTopologyType));
    const bool random = field(c, p3::kVertexAccessType) != 0;
    const uint32_t count = uint32_t(field(c, p3::kVertexCountPerInstance));
    const uint32_t start = uint32_t(field(c, p3::kStartVertexLocation));
    const int32_t base = int32_t(field(c, p3::kBaseVertexLocation));
    if (field(c, p3::kInstanceCount) != 1) return fail("instancing is not modelled");
    std::vector<std::vector<uint32_t>> inputs;
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t vertex = start + i;
      if (random) {
        const uint32_t size = index_format_ == 0 ? 1u : (index_format_ == 1 ? 2u : 4u);
        const uint32_t a = index_address_ + (start + i) * size;
        if (a + size - 1 > index_end_) return fail("an index past the index buffer's end address");
        if (!mem_.in(a & ~3u, 8)) return fail("an index outside memory");
        const uint32_t word = mem_.r32(a & ~3u), shift = (a & 3u) * 8;
        vertex = size == 4 ? mem_.r32(a) : ((word >> shift) & (size == 1 ? 0xFFu : 0xFFFFu));
        vertex = uint32_t(int64_t(vertex) + base);
      }
      std::vector<uint32_t> in;
      if (!fetch(vertex, in)) return false;
      inputs.push_back(in);
    }
    std::vector<Vue> vues;
    if (!run_vs(inputs, vues)) return false;
    ClipState cs;
    if (!load_clip(cs)) return false;
    Raster r;
    if (!load_raster(r)) return false;
    namespace pt = ig::enums::PrimTopoType3d;
    std::vector<std::vector<Vue>> prims;
    if (topology == pt::kTrilist) {
      for (uint32_t i = 0; i + 2 < count; i += 3) prims.push_back({vues[i], vues[i + 1], vues[i + 2]});
    } else if (topology == pt::kTristrip) {
      for (uint32_t i = 0; i + 2 < count; ++i) {
        if (i & 1) prims.push_back({vues[i + 1], vues[i], vues[i + 2]});
        else prims.push_back({vues[i], vues[i + 1], vues[i + 2]});
      }
    } else if (topology == pt::kTrifan) {
      for (uint32_t i = 1; i + 1 < count; ++i) prims.push_back({vues[0], vues[i], vues[i + 1]});
    } else if (topology == pt::kLinelist) {
      for (uint32_t i = 0; i + 1 < count; i += 2) prims.push_back({vues[i], vues[i + 1]});
    } else if (topology == pt::kLinestrip) {
      for (uint32_t i = 0; i + 1 < count; ++i) prims.push_back({vues[i], vues[i + 1]});
    } else if (topology == pt::kPointlist) {
      for (uint32_t i = 0; i < count; ++i) prims.push_back({vues[i]});
    } else {
      return fail("a topology the model does not rasterise");
    }
    // What the clip and setup stages see: list topologies of the primitive's class.
    const uint32_t as_list = topology == pt::kLinestrip ? uint32_t(pt::kLinelist) : (topology == pt::kTristrip || topology == pt::kTrifan ? uint32_t(pt::kTrilist) : topology);
    for (const std::vector<Vue>& p : prims) {
      std::vector<std::vector<Vue>> out;
      if (!clip_enable_) out.push_back(p);
      else if (!clip(cs, p, as_list, out)) return false;
      for (const std::vector<Vue>& q : out)
        if (!rasterize(r, q, as_list)) return false;
    }
    return true;
  }

  ig::Group group_;
  ig::GenIndex gen_;
  Memory& mem_;
  const char* error_ = nullptr;
  Stats stats_;
  uint32_t general_ = 0, surface_ = 0;
  bool pointers_valid_ = false;
  uint32_t vs_ = 0, clip_ = 0, sf_ = 0, wm_ = 0, cc_ = 0;
  bool gs_enable_ = false, clip_enable_ = false;
  uint32_t ps_binding_ = 0;
  uint32_t vs_fence_ = 0, sf_fence_ = 0;
  bool curbe_valid_ = false;
  uint32_t curbe_ = 0, curbe_units_ = 0;
  uint32_t rect_[4] = {};
  uint32_t depth_type_ = 7, depth_format_ = 0, depth_pitch_ = 0, depth_address_ = 0, depth_width_ = 0, depth_height_ = 0;
  bool depth_tiled_ = false, depth_ywalk_ = false;
  float constant_color_[4] = {};
  Vb vbs_[17];
  std::vector<Ve> elements_;
  uint32_t index_format_ = 0, index_address_ = 0, index_end_ = 0;
};

}  // namespace fake_intel_gen4_render
