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
//   VF    3DSTATE_VERTEX_BUFFERS / _ELEMENTS / _INDEX_BUFFER (11.5): the plain formats of one channel size (8-bit UNORM, SNORM, UINT,
//         SINT; 16-bit the same and FLOAT; 32-bit FLOAT, UINT, SINT; one to four channels), B8G8R8A8_UNORM, R10G10B10A2_UNORM/UINT and
//         R11G11B10_FLOAT (each reading all of its bytes, also when fewer components are stored; SNORM by the D3D10 rule); component controls 0 to 4 and 6 (the instance ID); sequential and indexed (8/16/32-bit) access with the base
//         vertex; per-instance buffers read at element instance / step rate; 3DPRIMITIVE's instance count (each instance run through the
//         whole pipeline in turn, the instance ID counting from 0); on Ironlake a fetch past a buffer's end address is refused.
//   VS    VS_STATE (11.6): the kernel as SIMD4x2 (two vertices per thread), r0 with the scratch pointer, the CURBE part at the dispatch
//         start (constant read offset/length in 256-bit units), then one register per element (vertex 0 in DW0-3, vertex 1 in DW4-7);
//         the VUE is what the kernel writes to the URB.
//   CLIP  CLIP_STATE (11.8): per-vertex outcodes against the view volume (the depth range only with the viewport Z test) and the guard
//         band of CLIP_VIEWPORT; trivial reject when all are outside one view-volume plane; in the normal mode trivial accept when every
//         vertex is inside the guard band and the depth range, in "clip non-rejected" mode never; otherwise the clip kernel with the OR
//         of the outcodes in r0 DW2 (bits 31:26 X min, X max, Y min, Y max, Z min, Z max), the constants of the CURBE's clip part from
//         register 1 (constant read offset/length), then the vertices (read length each); its output entries are primitives by header
//         DW2's topology and start/end bits (a fan, strips of lines - LINESTRIP_BF the back-facing form -, points).
//   SF    SF_STATE / SF_VIEWPORT (11.9): the viewport transform, the destination origin bias of 0.5, the provoking vertex selects,
//         culling of triangles by the cull mode and the front winding (as seen on the target, row 0 at the top), the setup kernel with
//         the payload of 11.9 (r1 topology, provoking vertex, determinant, deltas; r2 z and 1/w; the vertices from slot 2).
//   WM    WM_STATE (11.10): pixels whose centre is inside the triangle (top-left rule), on the line or in the point (the rules at
//         rasterize_line and rasterize_point: one-pixel and wider aliased lines, square points of the state's width) and inside the scissor and the drawing
//         rectangle, in subspans of 2x2, SIMD8 (two subspans) or SIMD16 (four) as the state enables; the payload r0 (pixel mask in the
//         low word of DW0), r1 (plane origin = vertex 0 after the bias, subspan origins, pixel mask), the depth registers the IZ table
//         (EU unit, iz_entry) gives for the WM and CC state, the CURBE part at the dispatch start, then the setup rows.
//   CC    COLOR_CALC_STATE (11.11): the depth clamped to CC_VIEWPORT's range; the stencil test of the primitive's face (the backface
//         fields with the double-sided enable for back-facing triangles and the _BF topologies; lines and points are front faces) against the stencil byte of a Y-tiled
//         D32_FLOAT_S8X24_UINT buffer (dword 0 the depth, byte 4 the stencil): (reference & test mask) <function> (stored & test mask),
//         then the fail, depth-fail or pass operation written through the write mask when the buffer write enable is set, before the
//         depth test and write against a Y-tiled D32_FLOAT or D32_FLOAT_S8X24_UINT depth buffer (3DSTATE_DEPTH_BUFFER), blending with
//         ADD and the factors ZERO, ONE, SRC_ALPHA, INV_SRC_ALPHA, writes to linear B8G8R8A8_UNORM or R8G8B8A8_UNORM targets through
//         the binding table entries 0 to 7 the kernel's render target writes name (RENDER_SURFACE_STATE), each with its own blend enable
//         and channel write disables, or COLOR_CALC_STATE's logic operation (all sixteen functions, on each channel's bits) in place
//         of blending; a pixel's depth write and statistics count once, at its write marked "last render target".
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
#include <math.h>
#include <string.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>
#include "FakeIntelGen4Eu.hpp"
#include "Graphics/GraphicsTypes.hpp"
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
  uint8_t r8(uint32_t a) const {
    if (!page) return bytes[a - base];
    const uint8_t* b = byte(a);
    return b ? *b : 0;
  }
  uint16_t r16(uint32_t a) const { return static_cast<uint16_t>(r8(a) | uint32_t{r8(a + 1)} << 8); }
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
  uint32_t pixels_shaded = 0, pixels_written = 0, depth_failed = 0, stencil_failed = 0;
  uint32_t draws = 0;
  uint32_t culled = 0, back_lines = 0;   // triangles the SF culled, LINESTRIP_BF segments drawn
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
        vb.per_instance = ig::unpack(ArrayView<const uint32_t>(s.data(), 4), gen_, ig::state::VertexBufferState::kBufferAccessType) != 0;
        vb.step_rate = uint32_t(ig::unpack(ArrayView<const uint32_t>(s.data(), 4), gen_, ig::state::VertexBufferState::kInstanceDataStepRate));
        if (vb.per_instance && vb.step_rate == 0) return fail("a per-instance buffer with step rate 0");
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
    if (is(c, cm::PipeControl::kHeader, gen_)) return pipe_control(c);
    // The remaining state of the prologue (PIPELINE_SELECT, STATE_SIP, AA line, stipple, VF statistics, depth offset clamp, CS_URB_STATE,
    // PIPE_CONTROL): nothing the model draws with.
    return true;
  }

  // --- 11.5 vertex fetch ---
  struct Vb {
    bool valid = false;
    uint32_t pitch = 0, address = 0, end = 0;
    bool per_instance = false;
    uint32_t step_rate = 0;
  };
  struct Ve {
    uint32_t buffer = 0, format = 0, offset = 0, destination = 0;
    bool valid = false;
    uint32_t control[4] = {};
  };

  enum Kind { F32, U8N, U32, U8I, S8I, U16I, S16I, U16N, S8N, S16N, F16, P1010102N, P1010102I, P111110F };

  static float half_to_float(uint16_t h) {
    const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    float f = 0;
    if (e == 0) f = std::ldexp(float(m), -24);
    else if (e == 31) f = m ? NAN : INFINITY;
    else f = std::ldexp(1.0f + float(m) / 1024.0f, int(e) - 15);
    return (h & 0x8000u) ? -f : f;
  }

  // A plain vertex format (one channel size, R, RG, RGB or RGBA) by its name in the Formats companion's table.
  static bool plain_vertex_format(uint32_t code, uint32_t* comps, uint32_t* bits, Kind* kind) {
    const char* name = nullptr;
    for (const ig::FormatRow& row : ig::kFormatTable)
      if (row.code == code) name = row.name;
    if (!name) return false;
    static const char kOrder[] = "RGBA";
    const char* c = name;
    uint32_t n = 0, size = 0;
    while (*c == kOrder[n] && n < 4) {
      ++c;
      uint32_t b = 0;
      while (*c >= '0' && *c <= '9') b = b * 10 + uint32_t(*c++ - '0');
      if (b == 0 || (size != 0 && b != size)) return false;
      size = b;
      ++n;
    }
    if (n == 0 || *c != '_') return false;
    const std::string suffix(c + 1);
    *comps = n;
    *bits = size;
    if (size == 32 && suffix == "FLOAT") *kind = F32;
    else if (size == 32 && (suffix == "UINT" || suffix == "SINT")) *kind = U32;   // the bits as they are
    else if (size == 16 && suffix == "FLOAT") *kind = F16;
    else if (size == 16 && suffix == "UNORM") *kind = U16N;
    else if (size == 16 && suffix == "SNORM") *kind = S16N;
    else if (size == 16 && suffix == "UINT") *kind = U16I;
    else if (size == 16 && suffix == "SINT") *kind = S16I;
    else if (size == 8 && suffix == "UNORM") *kind = U8N;
    else if (size == 8 && suffix == "SNORM") *kind = S8N;
    else if (size == 8 && suffix == "UINT") *kind = U8I;
    else if (size == 8 && suffix == "SINT") *kind = S8I;
    else return false;
    return true;
  }

  // One vertex of instance `instance` (counted from 0: the start instance is 0, see primitive()). A per-instance buffer is read at element
  // instance / step rate; control 6 stores the instance number.
  bool fetch(uint32_t vertex, uint32_t instance, std::vector<uint32_t>& out) {
    out.assign(elements_.size() * 4, 0);
    for (size_t e = 0; e < elements_.size(); ++e) {
      const Ve& el = elements_[e];
      if (!el.valid) return fail("an invalid vertex element");
      if (el.destination != 4 * e) return fail("a vertex element at another VUE offset than 4 * i");
      uint32_t src[4] = {0, 0, 0, fb(1.0f)};
      const Vb& vb = vbs_[el.buffer & 31u];
      if (!vb.valid) return fail("a vertex element of an unset buffer");
      const uint32_t element = vb.per_instance ? instance / vb.step_rate : vertex;
      const uint32_t a = vb.address + element * vb.pitch + el.offset;
      // The formats the model fetches: bytes read, components, and how each is converted.
      Kind kind = F32;
      uint32_t comps = 0, bytes = 0;
      bool bgra = false;
      switch (el.format) {
        case ig::format::kR32g32b32a32Float: comps = 4; bytes = 16; break;
        case ig::format::kR32g32b32Float: comps = 3; bytes = 12; break;
        case ig::format::kR32g32Float: comps = 2; bytes = 8; break;
        case ig::format::kR32Float: comps = 1; bytes = 4; break;
        case ig::format::kR8g8b8a8Unorm: comps = 4; bytes = 4; kind = U8N; break;
        case ig::format::kB8g8r8a8Unorm: comps = 4; bytes = 4; kind = U8N; bgra = true; break;
        case ig::format::kR32Uint: comps = 1; bytes = 4; kind = U32; break;
        case 0x0CB: comps = 4; bytes = 4; kind = U8I; break;    // R8G8B8A8_UINT
        case 0x0CA: comps = 4; bytes = 4; kind = S8I; break;    // R8G8B8A8_SINT
        case 0x083: comps = 4; bytes = 8; kind = U16I; break;   // R16G16B16A16_UINT
        case 0x082: comps = 4; bytes = 8; kind = S16I; break;   // R16G16B16A16_SINT
        case ig::format::kR10g10b10a2Unorm: comps = 4; bytes = 4; kind = P1010102N; break;
        case ig::format::kR10g10b10a2Uint: comps = 4; bytes = 4; kind = P1010102I; break;
        case ig::format::kR11g11b10Float: comps = 3; bytes = 4; kind = P111110F; break;
        default: {
          // The plain formats of one channel size: R8 .. R8G8B8A8, R16 .. R16G16B16A16, R32 .. R32G32B32A32 with _UNORM, _SNORM,
          // _UINT, _SINT or _FLOAT (16 and 32 bits), read from the name in the Formats companion's table.
          uint32_t bits = 0;
          if (!plain_vertex_format(el.format, &comps, &bits, &kind)) return fail("a vertex format the model does not have");
          bytes = comps * bits / 8;
          break;
        }
      }
      const bool stores = el.control[0] == 1 || el.control[1] == 1 || el.control[2] == 1 || el.control[3] == 1;
      if (gen_ == ig::GenIndex::Ironlake && stores && uint64_t{a} + bytes > uint64_t{vb.end} + 1u)
        return fail("a vertex fetch past the buffer's end address");
      if (!mem_.in(a, bytes)) return fail("a vertex fetch outside memory");
      for (uint32_t k = 0; k < comps; ++k) {
        switch (kind) {
          case F32: case U32: src[k] = mem_.r32(a + 4 * k); break;
          case U8N: src[k] = fb(float(mem_.r8(a + k)) / 255.0f); break;
          case U8I: src[k] = mem_.r8(a + k); break;
          case S8I: src[k] = uint32_t(int32_t(int8_t(mem_.r8(a + k)))); break;
          case U16I: src[k] = mem_.r16(a + 2 * k); break;
          case S16I: src[k] = uint32_t(int32_t(int16_t(mem_.r16(a + 2 * k)))); break;
          case U16N: src[k] = fb(float(mem_.r16(a + 2 * k)) / 65535.0f); break;
          // SNORM (D3D10 rule, assumed: the document does not give the fetcher's conversion): v / (2^(n-1) - 1), the most negative code -1.
          case S8N: src[k] = fb(std::max(float(int8_t(mem_.r8(a + k))) / 127.0f, -1.0f)); break;
          case S16N: src[k] = fb(std::max(float(int16_t(mem_.r16(a + 2 * k))) / 32767.0f, -1.0f)); break;
          case F16: src[k] = fb(half_to_float(mem_.r16(a + 2 * k))); break;
          case P1010102N: case P1010102I: {
            const uint32_t w = mem_.r32(a);
            const uint32_t bits = k == 3 ? 2u : 10u, field = (w >> (10 * k)) & ((1u << bits) - 1u);
            src[k] = kind == P1010102I ? field : fb(float(field) / float((1u << bits) - 1u));
            break;
          }
          case P111110F: {
            // Unsigned small floats: 5-bit exponent (bias 15), 6- or 5-bit mantissa, no sign.
            const uint32_t w = mem_.r32(a);
            const uint32_t mbits = k == 2 ? 5u : 6u, at = k == 0 ? 0u : (k == 1 ? 11u : 22u);
            const uint32_t field = (w >> at) & ((1u << (mbits + 5)) - 1u);
            const uint32_t e = field >> mbits, m = field & ((1u << mbits) - 1u);
            float f = 0;
            if (e == 0) f = std::ldexp(float(m), -14 - int(mbits));
            else if (e == 31) f = m ? NAN : INFINITY;
            else f = std::ldexp(1.0f + float(m) / float(1u << mbits), int(e) - 15);
            src[k] = fb(f);
            break;
          }
        }
      }
      if (bgra) {
        const uint32_t t = src[0];
        src[0] = src[2];
        src[2] = t;
      }
      // Integer formats fill a missing W with the integer 1 only through control 4; the model's default stays the float 1.0.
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
          case 6: v = instance; break;   // the instance ID
          default: return fail("the hardware's vertex ID (control 5) is not modelled");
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
    uint32_t read_length = 0, constant_offset = 0, constant_length = 0;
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
    cs.constant_offset = uint32_t(ig::unpack(v, gen_, cl::kConstantUrbEntryReadOffset));
    cs.constant_length = uint32_t(ig::unpack(v, gen_, cl::kConstantUrbEntryReadLength));
    if (cs.mode != 0 && cs.mode != 2) return fail("a clip mode other than normal and clip non-rejected");
    const uint32_t vp = general_ + (uint32_t(ig::unpack(v, gen_, cl::kClipperViewportStatePointer)) << 5);
    std::vector<uint32_t> g;
    if (!read_state(vp, 4, g)) return false;
    for (uint32_t k = 0; k < 4; ++k) cs.gb[k] = bf(g[k]);   // xmin, xmax, ymin, ymax
    if (ig::unpack(v, gen_, cl::kUserclipdistanceCliptestEnableBitmask) & 0x3Fu) return fail("user clip planes are not modelled");
    return kernel_at(uint32_t(ig::unpack(v, gen_, cl::kKernelStartPointer)), cs.code);
  }
  // Outcodes of one vertex: bit p for the kernel's plane order (0 z <= w, 1 z >= -w (or 0), 2 y <= w, 3 y >= -w, 4 x <= w, 5 x >= -w);
  // bits 8..11 the guard band x max, x min, y max, y min.
  uint32_t outcode(const ClipState& cs, const Vue& v) const {
    const float x = v.f(2, 0), y = v.f(2, 1), z = v.f(2, 2), w = v.f(2, 3);
    uint32_t o = 0;
    o |= uint32_t(cs.z && z > w) << 0;
    o |= uint32_t(cs.z && (cs.d3d ? z < 0 : z < -w)) << 1;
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
  bool clip(const ClipState& cs, const std::vector<Vue>& in, uint32_t topology, std::vector<std::vector<Vue>>& out, std::vector<uint32_t>& topologies) {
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
    if (!needs && cs.mode == 0) {
      ++stats_.trivially_accepted;
      out.push_back(in);
      topologies.push_back(topology);
      return true;
    }
    ++stats_.clipped;
    ++stats_.clip_threads;
    fake_intel_gen4_eu::FfThread th(ig::eu_generation(group_));
    th.sync_stage = true;
    const uint32_t dw2 = ((any_or & 0x3Fu) << 26) | topology;
    th.set_r0(0x30, dw2, 0x9);
    const uint32_t nr = cs.read_length;
    std::vector<uint32_t> consts;
    if (!curbe_rows(cs.constant_offset, cs.constant_length, consts)) return false;
    for (uint32_t i = 0; i < cs.constant_length * 8; ++i) th.m.set_dword(1 + i / 8, i % 8, consts[i]);
    const uint32_t first = 1 + cs.constant_length;
    for (size_t k = 0; k < in.size(); ++k)
      for (uint32_t r = 0; r < nr; ++r)
        for (uint32_t d = 0; d < 8; ++d) th.m.set_dword(first + uint32_t(k) * nr + r, d, r * 8 + d < in[k].d.size() ? in[k].d[r * 8 + d] : 0u);
    if (!th.run(cs.code)) return fail(th.error ? th.error : "clip kernel");
    // The entries in completion order, grouped from a start bit to an end bit, as primitives of their topology: a fan (triangles, the
    // topology the setup stage then sees is the list's, as for primitives that skip the kernel), a line strip (each segment, with its
    // own topology: LINESTRIP or LINESTRIP_BF), points.
    namespace pt = ig::enums::PrimTopoType3d;
    std::vector<Vue> group;
    uint32_t group_topology = 0;
    for (uint32_t h : th.completed) {
      const fake_intel_gen4_eu::UrbEntry& e = th.entries[h];
      Vue v;
      v.d.assign(in[0].d.size(), 0);
      for (size_t r = 0; r < e.rows.size() && r * 8 < v.d.size(); ++r)
        for (uint32_t d = 0; d < 8 && r * 8 + d < v.d.size(); ++d) v.d[r * 8 + d] = e.rows[r][d];
      const uint32_t t = (e.dw2 >> 2) & 0x1Fu;
      if (e.dw2 & 2u) {
        if (!group.empty()) return fail("a clip output primitive started before the last one ended");
        group_topology = t;
      } else if (group.empty() || t != group_topology) {
        return fail("a clip output vertex outside a primitive");
      }
      group.push_back(v);
      if (!(e.dw2 & 1u)) continue;
      if (t == pt::kTrifan) {
        for (size_t k = 1; k + 1 < group.size(); ++k) {
          out.push_back({group[0], group[k], group[k + 1]});
          topologies.push_back(topology);
        }
      } else if (t == pt::kLinestrip || t == pt::kLinestripBf) {
        for (size_t k = 0; k + 1 < group.size(); ++k) {
          out.push_back({group[k], group[k + 1]});
          topologies.push_back(t);
        }
      } else if (t == pt::kPointlist || t == pt::kPointlistBf) {
        for (const Vue& p : group) {
          out.push_back({p});
          topologies.push_back(t);
        }
      } else {
        return fail("a clip output topology the model does not take");
      }
      group.clear();
    }
    if (!group.empty()) return fail("a clip output primitive without an end");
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
    bool stencil_test = false, stencil_write = false;
    // The stencil state of the face being drawn (face(): the front fields, or with the double-sided enable the backface ones).
    mutable uint32_t stencil_func = 0, stencil_fail = 0, stencil_depth_fail = 0, stencil_pass = 0;
    mutable uint32_t stencil_ref = 0, stencil_mask = 0xFF, stencil_write_mask = 0xFF;
    struct Face {
      uint32_t func = 0, fail = 0, depth_fail = 0, pass = 0, ref = 0, mask = 0xFF, write_mask = 0xFF;
    } faces[2];
    bool two_sided = false;
    uint32_t cull = 1;          // SF_STATE's cull mode: 0 both, 1 none, 2 front, 3 back
    bool front_ccw = false;     // front winding counter-clockwise
    void face(bool back) const {
      const Face& f = faces[back && two_sided ? 1 : 0];
      stencil_func = f.func, stencil_fail = f.fail, stencil_depth_fail = f.depth_fail, stencil_pass = f.pass;
      stencil_ref = f.ref, stencil_mask = f.mask, stencil_write_mask = f.write_mask;
    }
    bool statistics = false;   // WM statistics: the pixels written count in the PS depth count
    uint32_t depth_func = 0;
    uint32_t src = 1, dst = 17, asrc = 1, adst = 17, func = 0, afunc = 0;
    bool independent_alpha = false;
    bool logic = false;          // the logic operation of COLOR_CALC_STATE in place of blending
    uint32_t logic_function = 12;
    float min_depth = 0, max_depth = 1;
    // the render targets of binding table entries 0 to 7, read at the first write through each
    struct Target {
      uint32_t address = 0, pitch = 0, width = 0, height = 0, format = 0, disables = 0;
      bool null = true;
      bool blend = false;
    };
    mutable Target targets[8];
    mutable uint32_t loaded_targets = 0;   // bit n: targets[n] read
  };

  // Binding table entry `bti` (a render target, 11.12): its RENDER_SURFACE_STATE, a 2D linear B8G8R8A8 or R8G8B8A8 surface or null.
  bool load_target(const Raster& r, uint32_t bti, const Raster::Target** out) {
    if (bti >= 8) return fail("a render target write through an entry past 7");
    Raster::Target& t = r.targets[bti];
    *out = &t;
    if (r.loaded_targets & (1u << bti)) return true;
    const uint32_t entry = ps_binding_ + 4 * bti;
    if (!mem_.in(entry, 4)) return fail("the PS binding table outside memory");
    const uint32_t surf = surface_ + (mem_.r32(entry) & ~31u);
    namespace rs = ig::state::RenderSurfaceState;
    std::vector<uint32_t> s;
    if (!read_state(surf, gen_ == ig::GenIndex::Gen4 ? 5 : 6, s)) return false;
    const ArrayView<const uint32_t> v(s.data(), s.size());
    const uint32_t type = uint32_t(ig::unpack(v, gen_, rs::kSurfaceType));
    t = Raster::Target{};
    t.null = type == 7;
    if (!t.null) {
      if (type != 1) return fail("a render target other than 2D");
      if (ig::unpack(v, gen_, rs::kTiledSurface)) return fail("tiled render targets are not modelled");
      t.format = uint32_t(ig::unpack(v, gen_, rs::kSurfaceFormat));
      TargetFormat tf;
      if (!target_format(t.format, &tf)) return fail("a render target format the model does not have");
      t.address = uint32_t(ig::unpack(v, gen_, rs::kSurfaceBaseAddress));
      t.width = uint32_t(ig::unpack(v, gen_, rs::kWidth)) + 1;
      t.height = uint32_t(ig::unpack(v, gen_, rs::kHeight)) + 1;
      t.pitch = uint32_t(ig::unpack(v, gen_, rs::kSurfacePitch)) + 1;
      t.disables = uint32_t(ig::unpack(v, gen_, rs::kColorBufferComponentWriteDisables));
      t.blend = ig::unpack(v, gen_, rs::kColorBlendEnable) != 0;
    }
    r.loaded_targets |= 1u << bti;
    return true;
  }

  bool load_raster(Raster& r) {
    std::vector<uint32_t> s;
    {
      namespace sf = ig::state::SfState;
      if (!read_state(sf_, 8, s)) return false;
      const ArrayView<const uint32_t> v(s.data(), s.size());
      if (!kernel_at(uint32_t(ig::unpack(v, gen_, sf::kKernelStartPointer)), r.sf_code)) return false;
      r.cull = uint32_t(ig::unpack(v, gen_, sf::kCullMode));
      r.front_ccw = ig::unpack(v, gen_, sf::kFrontWinding) != 0;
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
      r.statistics = ig::unpack(v, gen_, wm::kStatisticsEnable) != 0;
    }
    {
      namespace cc = ig::state::ColorCalcState;
      if (!read_state(cc_, 8, s)) return false;
      const ArrayView<const uint32_t> v(s.data(), s.size());
      r.stencil_test = ig::unpack(v, gen_, cc::kStencilTestEnable) != 0;
      r.stencil_write = ig::unpack(v, gen_, cc::kStencilBufferWriteEnable) != 0;
      r.two_sided = ig::unpack(v, gen_, cc::kDoubleSidedStencilEnable) != 0;
      Raster::Face& front = r.faces[0];
      front.func = uint32_t(ig::unpack(v, gen_, cc::kStencilTestFunction));
      front.fail = uint32_t(ig::unpack(v, gen_, cc::kStencilFailOp));
      front.depth_fail = uint32_t(ig::unpack(v, gen_, cc::kStencilPassDepthFailOp));
      front.pass = uint32_t(ig::unpack(v, gen_, cc::kStencilPassDepthPassOp));
      front.ref = uint32_t(ig::unpack(v, gen_, cc::kStencilReferenceValue));
      front.mask = uint32_t(ig::unpack(v, gen_, cc::kStencilTestMask));
      front.write_mask = uint32_t(ig::unpack(v, gen_, cc::kStencilWriteMask));
      Raster::Face& back = r.faces[1];
      back.func = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilTestFunction));
      back.fail = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilFailOp));
      back.depth_fail = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilPassDepthFailOp));
      back.pass = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilPassDepthPassOp));
      back.ref = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilReferenceValue));
      back.mask = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilTestMask));
      back.write_mask = uint32_t(ig::unpack(v, gen_, cc::kBackfaceStencilWriteMask));
      r.face(false);
      if (ig::unpack(v, gen_, cc::kAlphaTestEnable)) return fail("the alpha test is not modelled");
      r.logic = ig::unpack(v, gen_, cc::kLogicOpEnable) != 0;
      r.logic_function = uint32_t(ig::unpack(v, gen_, cc::kLogicOpFunction));
      if (r.logic && ig::unpack(v, gen_, cc::kColorBufferBlendEnable)) return fail("a logic operation with blending is not modelled");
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
    // The render targets are read from the binding table when the kernel writes through an entry (load_target).
    r.loaded_targets = 0;
    if (depth_type_ != 7 && ((depth_format_ != 0 && depth_format_ != 1) || !depth_tiled_ || !depth_ywalk_))
      return fail("a depth buffer other than Y-tiled D32_FLOAT or D32_FLOAT_S8X24_UINT");
    if (r.stencil_test && (depth_type_ == 7 || depth_format_ != 0)) return fail("a stencil test without a stencil plane");
    if (r.stencil_test && r.kills) return fail("the stencil test with a pixel kernel that kills is not modelled");
    return true;
  }

  // 3D_Stencil_Operation on a stored value.
  static uint32_t stencil_op(uint32_t op, uint32_t stored, uint32_t ref) {
    switch (op) {
      case 0: return stored;
      case 1: return 0;
      case 2: return ref;
      case 3: return stored < 255 ? stored + 1 : 255;
      case 4: return stored > 0 ? stored - 1 : 0;
      case 5: return (stored + 1) & 0xFF;
      case 6: return (stored - 1) & 0xFF;
      default: return ~stored & 0xFF;
    }
  }
  void stencil_update(const Raster& r, uint32_t address, uint32_t op) {
    if (!r.stencil_write) return;
    const uint32_t stored = mem_.r32(address) & 0xFF;
    const uint32_t value = (stored & ~r.stencil_write_mask) | (stencil_op(op, stored, r.stencil_ref) & r.stencil_write_mask);
    mem_.w32(address, (mem_.r32(address) & ~0xFFu) | (value & 0xFF));
  }

  uint32_t depth_address(uint32_t x, uint32_t y) const {
    // Y tiles: 128 bytes by 32 rows, in 16-byte columns of 32 rows (9.2). D32_FLOAT_S8X24_UINT has 8 bytes per pixel.
    const uint32_t xb = x * (depth_format_ == 0 ? 8 : 4);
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

  // A render target format the model writes: bytes a pixel, bits a channel, how a channel is kept, and whether red and blue are swapped
  // in memory (B8G8R8A8).
  enum class Channel { Unorm, Srgb, Half, Float };
  struct TargetFormat {
    uint32_t bytes = 4, bits = 8;
    Channel kind = Channel::Unorm;
    bool bgra = false;
  };
  static bool target_format(uint32_t code, TargetFormat* f) {
    switch (code) {
      case 0x0C0: *f = {4, 8, Channel::Unorm, true}; return true;    // B8G8R8A8_UNORM
      case 0x0C7: *f = {4, 8, Channel::Unorm, false}; return true;   // R8G8B8A8_UNORM
      case 0x0C1: *f = {4, 8, Channel::Srgb, true}; return true;     // B8G8R8A8_UNORM_SRGB
      case 0x0C8: *f = {4, 8, Channel::Srgb, false}; return true;    // R8G8B8A8_UNORM_SRGB
      case 0x080: *f = {8, 16, Channel::Unorm, false}; return true;  // R16G16B16A16_UNORM
      case 0x084: *f = {8, 16, Channel::Half, false}; return true;   // R16G16B16A16_FLOAT
      case 0x000: *f = {16, 32, Channel::Float, false}; return true; // R32G32B32A32_FLOAT
      default: return false;
    }
  }
  static uint16_t to_half(float v) { return graphics::float_to_half(v); }
  static float from_half(uint16_t h) { return graphics::half_to_float(h); }

  bool write_pixel(const Raster& r, const Raster::Target& t, uint32_t x, uint32_t y, const float rgba[4]) {
    if (t.null) return true;
    if (x >= t.width || y >= t.height) return true;
    TargetFormat f;
    if (!target_format(t.format, &f)) return fail("a render target format the model does not have");
    const uint32_t a = t.address + y * t.pitch + x * f.bytes;
    if (!mem_.in(a, f.bytes)) return fail("a render target write outside memory");
    // The stored channel codes of R, G, B, A (channel k at its place in memory: B8G8R8A8 keeps blue first).
    auto place = [&](uint32_t k) { return f.bgra && k < 3 ? 2 - k : k; };
    const uint32_t mask = f.bits == 32 ? 0xFFFFFFFFu : (1u << f.bits) - 1u;
    auto load = [&](uint32_t k) -> uint32_t {
      const uint32_t bit = place(k) * f.bits;
      return f.bits == 32 ? mem_.r32(a + bit / 8) : (mem_.r32(a + bit / 32 * 4) >> (bit % 32)) & mask;
    };
    auto store = [&](uint32_t k, uint32_t code) {
      const uint32_t bit = place(k) * f.bits, word = a + bit / 32 * 4;
      if (f.bits == 32) return mem_.w32(word, code);
      mem_.w32(word, (mem_.r32(word) & ~(mask << (bit % 32))) | ((code & mask) << (bit % 32)));
    };
    // B8G8R8A8_UNORM_SRGB / R8G8B8A8_UNORM_SRGB: the destination's colour channels are decoded before blending and the result encoded
    // (the alpha is linear); the model uses the exact sRGB curves. The float formats are neither clamped nor converted.
    const bool unorm = f.kind == Channel::Unorm || f.kind == Channel::Srgb;
    if (r.logic && f.kind != Channel::Unorm) return fail("a logic operation on a target that is not UNORM (11.11)");
    auto decode = [&](uint32_t k, uint32_t code) -> float {
      switch (f.kind) {
        case Channel::Unorm: return float(code) / float(mask);
        case Channel::Srgb: return k < 3 ? srgb_decode(float(code) / 255.0f) : float(code) / 255.0f;
        case Channel::Half: return from_half(uint16_t(code));
        case Channel::Float: return bf(code);
      }
      return 0;
    };
    auto encode = [&](uint32_t k, float v) -> uint32_t {
      switch (f.kind) {
        case Channel::Unorm: return uint32_t(lrintf(v * float(mask))) & mask;
        case Channel::Srgb: return uint32_t(lrintf((k < 3 ? srgb_encode(v) : v) * 255.0f)) & 0xFF;
        case Channel::Half: return to_half(v);
        case Channel::Float: return fb(v);
      }
      return 0;
    };
    float d[4];
    uint32_t old[4];
    for (uint32_t k = 0; k < 4; ++k) {
      old[k] = load(k);
      d[k] = decode(k, old[k]);
    }
    float s[4];
    for (uint32_t k = 0; k < 4; ++k) s[k] = !unorm ? rgba[k] : (rgba[k] < 0 ? 0 : (rgba[k] > 1 ? 1 : rgba[k]));
    float out[4];
    if (r.blend && t.blend) {
      for (uint32_t k = 0; k < 4; ++k) {
        const bool alpha = k == 3 && r.independent_alpha;
        const uint32_t fs = alpha ? r.asrc : r.src, fd = alpha ? r.adst : r.dst, fn = alpha ? r.afunc : r.func;
        bool ok = true;
        const float a1 = factor(fs, s, d, constant_color_, k, &ok), a2 = factor(fd, s, d, constant_color_, k, &ok);
        if (!ok || fn != 0) return fail("a blend factor or function the model does not have");
        const float v = s[k] * a1 + d[k] * a2;
        out[k] = !unorm ? v : (v < 0 ? 0 : (v > 1 ? 1 : v));
      }
    } else {
      for (uint32_t k = 0; k < 4; ++k) out[k] = s[k];
    }
    // Write-disable bits: 0 blue, 1 green, 2 red, 3 alpha.
    const uint32_t disable_bit[4] = {2, 1, 0, 3};   // for R, G, B, A
    for (uint32_t k = 0; k < 4; ++k) {
      if ((t.disables >> disable_bit[k]) & 1u) continue;
      uint32_t code = encode(k, out[k]);
      // A logic operation (11.11, UNORM targets only) works on the bits of each channel: bit 2s+d of the function is the result for
      // source bit s and destination bit d (3D_Logic_Op_Function: COPY 12, NOOP 10). The source is the shader's colour converted to
      // the channel.
      if (r.logic) {
        const uint32_t sc = uint32_t(lrintf(s[k] * float(mask))) & mask;
        code = 0;
        for (uint32_t bit = 0; bit < f.bits; ++bit) code |= ((r.logic_function >> (2 * ((sc >> bit) & 1) + ((old[k] >> bit) & 1))) & 1u) << bit;
      }
      store(k, code);
    }
    ++stats_.pixels_written;
    return true;
  }

  static float srgb_decode(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
  static float srgb_encode(float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1.0f / 2.4f) - 0.055f; }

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
            // The colour calculator clamps the depth to CC_VIEWPORT's range (the range of the viewport, kept when depth clipping is off).
            z = z < r.min_depth ? r.min_depth : (z > r.max_depth ? r.max_depth : z);
            dz[s * 4 + i] = z;
            // The stencil test first, then the depth test; the stencil operation of the outcome (the kernel cannot kill here, so the pass
            // operation's result is final before shading).
            const uint32_t da = depth_type_ != 7 ? depth_address(uint32_t(px), uint32_t(py)) : 0;
            if (depth_type_ != 7 && !mem_.in(da, depth_format_ == 0 ? 8 : 4)) return fail("a depth access outside memory");
            if (r.stencil_test) {
              const uint32_t stored = mem_.r32(da + 4) & 0xFF;
              if (!compare(r.stencil_func, float(r.stencil_ref & r.stencil_mask), float(stored & r.stencil_mask))) {
                ++stats_.stencil_failed;
                stencil_update(r, da + 4, r.stencil_fail);
                continue;
              }
            }
            if (depth_type_ != 7 && r.depth_test) {
              if (!compare(r.depth_func, z, bf(mem_.r32(da)))) {
                ++stats_.depth_failed;
                if (r.stencil_test) stencil_update(r, da + 4, r.stencil_depth_fail);
                continue;
              }
            }
            if (r.stencil_test) stencil_update(r, da + 4, r.stencil_pass);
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
    // det > 0: clockwise on the target (row 0 at the top). The cull mode drops faces (0 both, 2 front, 3 back).
    const bool back = r.front_ccw ? det > 0 : det < 0;
    if (r.cull == 0 || (r.cull == 2 && !back) || (r.cull == 3 && back)) {
      ++stats_.culled;
      return true;
    }
    r.face(back);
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
    namespace pt = ig::enums::PrimTopoType3d;
    r.face(topology == pt::kLinestripBf || topology == pt::kLinestripContBf);
    if (topology == pt::kLinestripBf) ++stats_.back_lines;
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
    r.face(topology == ig::enums::PrimTopoType3d::kPointlistBf);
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
    const uint32_t iz = (r.kills ? 0x01u : 0u) | (r.computed_depth ? 0x02u : 0u) | (r.depth_write ? 0x04u : 0u) | (r.depth_test ? 0x08u : 0u) |
                        (r.stencil_write ? 0x10u : 0u) | (r.stencil_test ? 0x20u : 0u);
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
      const Raster::Target* target = nullptr;
      if (!load_target(r, w.bti, &target)) return false;
      const uint32_t s = w.channel / 4, k = w.channel % 4;
      const uint32_t px = xs[s] + (k & 1), py = ys[s] + (k >> 1);
      // A pixel is counted and its depth written once: at the write that is the last render target's (11.11.3: the last write of each
      // pixel carries "last render target").
      if (w.last) {
        ++stats_.pixels_shaded;
        depth_count_ += r.statistics;
        if (depth_type_ != 7 && r.depth_write) {
          const float z = m.rt_has_depth && r.computed_depth ? w.depth : dz[w.channel];
          mem_.w32(depth_address(px, py), fb(z));
        }
      }
      if (!write_pixel(r, *target, px, py, w.rgba)) return false;
    }
    return true;
  }

  // PIPE_CONTROL's post-sync writes (11.16): the PS depth count (the samples that passed while the WM statistics were on) and TIMESTAMP,
  // modelled as G4X/Ironlake keep it (microseconds in the upper dword: 3 more at every read) and as the 965 does (a count in the whole
  // value).
  bool pipe_control(const std::vector<uint32_t>& c) {
    namespace pc = ig::cmd::PipeControl;
    const uint32_t post = uint32_t(field(c, pc::kPostSyncOperation));
    if (post == 0) return true;
    if (field(c, pc::kWriteCacheFlush)) return fail("a post-sync write combined with a write-cache flush");
    if (field(c, pc::kDestinationAddressType) != 1) return fail("a post-sync write to a non-GGTT address");
    const uint32_t a = uint32_t(field(c, pc::kAddress)) << 3;
    if (!mem_.in(a, 8)) return fail("a post-sync write outside memory");
    uint64_t v = 0;
    if (post == 1) {
      v = field(c, pc::kImmediateData);
    } else if (post == 2) {
      if (!field(c, pc::kDepthStallEnable)) return fail("a depth-count write without depth stall");
      v = depth_count_;
    } else {
      timestamp_ += gen_ == ig::GenIndex::Gen4 ? 3u : (uint64_t{3} << 32);
      v = timestamp_;
    }
    mem_.w32(a, uint32_t(v));
    mem_.w32(a + 4, uint32_t(v >> 32));
    return true;
  }

 public:
  // The free-running counters (tests set them to try wraps).
  uint64_t depth_count_ = 0, timestamp_ = 0;

 private:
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
    const uint32_t instances = uint32_t(field(c, p3::kInstanceCount));
    if (instances == 0) return fail("3DPRIMITIVE with an instance count of 0");
    // The start instance is not modelled (what the hardware adds it to is not in the document): the driver offsets its per-instance
    // buffers instead and writes 0.
    if (gen_ != ig::GenIndex::Gen4 && field(c, p3::kStartInstanceLocation) != 0) return fail("a start instance (not modelled)");
    ClipState cs;
    if (!load_clip(cs)) return false;
    Raster r;
    if (!load_raster(r)) return false;
    for (uint32_t instance = 0; instance < instances; ++instance)
      if (!draw_instance(cs, r, c, topology, random, count, start, base, instance)) return false;
    return true;
  }

  bool draw_instance(const ClipState& cs, const Raster& r, const std::vector<uint32_t>& c, uint32_t topology, bool random, uint32_t count,
                     uint32_t start, int32_t base, uint32_t instance) {
    (void)c;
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
      if (!fetch(vertex, instance, in)) return false;
      inputs.push_back(in);
    }
    std::vector<Vue> vues;
    if (!run_vs(inputs, vues)) return false;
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
      std::vector<uint32_t> topologies;
      if (!clip_enable_) {
        out.push_back(p);
        topologies.push_back(as_list);
      } else if (!clip(cs, p, as_list, out, topologies)) {
        return false;
      }
      for (size_t q = 0; q < out.size(); ++q)
        if (!rasterize(r, out[q], topologies[q])) return false;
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
