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

// A model of the Xe2/Xe3 render engine's 3D pipeline for the host tests of IntelXe2GraphicsDevice (checklist G6), written from
// docs/Hardware/Intel/Xe2Xe3.md (sections 9 to 11), its Commands and Structures companions (through the generated field tables, which
// come from them) and docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.1 and 11.12.6 (the Xe2 thread payloads). It runs as the render
// engine's on_ppgtt_batch hook of FakeIntelXe2Engine behind the real IntelXe2RenderQueue, xe backend and submission, and reads and
// writes graphics memory through the queue VM's page tables (xe2_walk), so an address the device forgot to bind is a fault. A batch the
// model refuses hangs (the engine's hang_batch), so the queue sees a job that never ends.
//
// What it does with a batch:
//   - walks the packets with the length rules of 10.1 (MI: opcodes below 0x10 are one dword, MI_BATCH_BUFFER_END ends the batch; GFX:
//     DWord Length + 2, PIPELINE_SELECT and 3DSTATE_VF_STATISTICS one dword); a packet past the end, or an unknown command type, fails;
//   - every batch starts from nothing (no state carried over), keeps the last copy of every state packet, and refuses a draw without
//     STATE_BASE_ADDRESS, 3DSTATE_BINDING_TABLE_POOL_ALLOC or a vertex URB allocation large enough for the VUE the kernel writes;
//   - 3DPRIMITIVE (TRILIST, RECTLIST): vertex fetch from VERTEX_BUFFERS / VERTEX_ELEMENTS / INDEX_BUFFER, the vertex kernel run on the EU
//     model per 16 vertices (Xe2 payload: r0, r1 the URB handles, push constants from r2, four registers per element), the VUE read back
//     from its LSC URB stores, the perspective divide and the SF_CLIP_VIEWPORT transform, culling (RASTER), the scissor rectangle,
//     coverage at pixel centres, the Xe2 fragment payload (SIMD16 or SIMD32: the subspans in the upper half of r0 and r1, perspective
//     barycentrics, source depth and W as PS_EXTRA asks, push constants and setup data where 3DSTATE_PS says), the pixel kernel, the
//     depth test (WM_DEPTH_STENCIL) and the blend of BLEND_STATE entry 0 into a Tile4 render target;
//   - sampling: the EU model's sampler answers the first four message parameters (the coordinates); the model records, per sampler
//     message, the texture's surface state (through the binding table) and its SAMPLER_STATE, so a test checks what the device bound.
//
// Assumptions of this model (each is in the status file):
//   - the binding table pointer of 3DSTATE_BINDING_TABLE_POINTERS_PS is an offset from the binding-table pool base, its entries offsets
//     of their surface states from the surface-state base (11.2);
//   - Width, Height and Pitch of RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER hold the value minus one; Tile4 is the bit order of
//     Xe2Xe3.md 11.1 (v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0 within a 4 KiB tile of 128 bytes x 32 rows);
//   - the read length of 3DSTATE_CONSTANT_ALL_DATA counts 32-byte units (the Gen12 layout the Xe2 tables carry): two per 64-byte register;
//   - vertex push constants start at r2 and the URB data at the VS's Dispatch GRF Start Register; the PS's constants start at its Dispatch
//     GRF Start Register for Constant/Setup Data 0 and the setup data right after them, 12 bytes per component (constant, delta 1, delta 2),
//     five components per register;
//   - the SBE reads VUE slot 2 x Read Offset + Source Attribute; constant interpolation takes the provoking vertex of 3DSTATE_SF;
//   - FrontWinding CCW means counter-clockwise on screen (Y down); a pixel is covered when its centre is on the inside of all three edges
//     (or on one of them); no clipping: a vertex with W <= 0 fails the batch; the depth test runs before the pixel kernel;
//   - the surface format numbers are those of Gen9Skylake.Formats.md (the Xe2 document has no format companion).
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelEuShaderMachine.hpp"
#include "FakeIntelXe2Engine.hpp"
#include "FakeIntelXe2PageWalker.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2StructureTables.hpp"

namespace fake_intel_xe2_3d {

namespace eu = hardware::intel_eu;
namespace cmd = hardware::intel_xe2::cmd;
namespace pk = hardware::intel_xe2::cmd::xe2;
namespace ss = hardware::intel_xe2::cmd::st::xe2;
using drivertest::FakeIntelXe2Engine;
using drivertest::Xe2Walk;
using drivertest::xe2_walk;
using fake_intel_eu_shader::Machine;
using fake_intel_eu_shader::Placed;

// Surface formats (Gen9Skylake.Formats.md numbering).
constexpr uint32_t kFmtR32G32B32A32Float = 0x000, kFmtR32G32B32Float = 0x040, kFmtR32G32Float = 0x085, kFmtR32Float = 0x0D8;
constexpr uint32_t kFmtB8G8R8A8Unorm = 0x0C0, kFmtR8G8B8A8Unorm = 0x0C7;

inline float bits_float(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
inline uint32_t float_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// A field of a packet or structure (the generated layouts).
inline uint64_t get(const uint32_t* d, size_t n, cmd::CmdField f) {
  uint64_t v = 0;
  uint32_t dw = f.dw, shift = f.shift, remaining = f.bits, got = 0;
  while (remaining) {
    const uint32_t take = remaining < 32 - shift ? remaining : 32 - shift;
    if (dw >= n) return 0;
    const uint64_t mask = take == 32 ? 0xFFFFFFFFull : (uint64_t{1} << take) - 1;
    v |= ((uint64_t{d[dw]} >> shift) & mask) << got;
    got += take;
    remaining -= take;
    ++dw;
    shift = 0;
  }
  return v;
}
inline uint64_t get(const std::vector<uint32_t>& d, cmd::CmdField f) { return get(d.data(), d.size(), f); }
// An address field: the address bits in place.
inline uint64_t get_address(const std::vector<uint32_t>& d, cmd::CmdField f) { return get(d, f) << f.shift; }

// Byte offset of (x bytes, row y) in a Tile4 surface of `pitch` bytes per row (11.1: v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0).
inline uint64_t tile4(uint64_t x, uint64_t y, uint64_t pitch) {
  const uint64_t tile = (y / 32) * (pitch / 128) + x / 128;
  const uint64_t u = x % 128, v = y % 32;
  const uint64_t in = (u & 0xF) | ((v & 1) << 4) | (((v >> 1) & 1) << 5) | (((u >> 4) & 1) << 6) | (((u >> 5) & 1) << 7) |
                      (((v >> 2) & 1) << 8) | (((u >> 6) & 1) << 9) | (((v >> 3) & 1) << 10) | (((v >> 4) & 1) << 11);
  return tile * 4096 + in;
}

struct SampleRecord {
  uint32_t bti = 0, sampler = 0;
  uint64_t address = 0;   // the texture's surface base
  uint32_t format = 0, width = 0, height = 0, pitch = 0, tile_mode = 0, surface_type = 0;
  uint32_t min_filter = 0, mag_filter = 0, mip_filter = 0, address_x = 0, address_y = 0;
};

struct Model {
  Model(const drivertest::DmaArena& arena, uint64_t root, const eu::DeviceTraits& traits) : arena_(arena), root_(root), traits_(traits) {}

  // Runs every PPGTT batch the engine starts; a refused batch hangs.
  void attach(FakeIntelXe2Engine& engine) {
    engine.on_ppgtt_batch = [this, &engine](uint64_t address) {
      engine.hang_batch = 0;
      if (!run(address)) engine.hang_batch = address;
    };
  }
  static void detach(FakeIntelXe2Engine& engine) {
    engine.on_ppgtt_batch = nullptr;
    engine.hang_batch = 0;
  }

  // --- knobs
  int fail_batch = -1;   // the batch of that number (counted from 0) hangs

  // --- results
  const char* error = nullptr;
  uint32_t error_dword = 0;
  uint32_t batches = 0, draws = 0, culled = 0, pixels_shaded = 0, depth_rejected = 0, pipe_controls = 0;
  uint32_t vs_threads = 0, ps_threads = 0, longest_batch = 0, ps_simd = 0;
  uint32_t vs_register_blocks = 0, ps_register_blocks = 0;   // Xe3: the RegistersPerThread fields of the last draw
  std::vector<SampleRecord> samples;
  uint64_t last_rt_address = 0;

  // --- memory through the page tables
  uint8_t* byte_at(uint64_t va) const {
    const Xe2Walk w = xe2_walk(arena_, root_, va);
    if (w.kind != Xe2Walk::Page) return nullptr;
    return hardware::driver::dma_pointer(w.physical);
  }
  bool read32(uint64_t va, uint32_t* v) const {
    uint8_t* p = byte_at(va);
    if (!p || (va & 3)) return false;
    memcpy(v, p, 4);
    return true;
  }
  bool write32(uint64_t va, uint32_t v) const {
    uint8_t* p = byte_at(va);
    if (!p || (va & 3)) return false;
    memcpy(p, &v, 4);
    return true;
  }
  bool read_dwords(uint64_t va, uint32_t* out, uint32_t n) const {
    for (uint32_t i = 0; i < n; ++i)
      if (!read32(va + 4ull * i, &out[i])) return false;
    return true;
  }

  bool run(uint64_t address) {
    const uint32_t number = batches++;
    if (static_cast<int>(number) == fail_batch) return false;
    state_.clear();
    vertex_buffer_.clear();
    vertex_elements_.clear();
    constant_all_.clear();
    kernels_.clear();
    std::vector<uint32_t> batch;
    for (uint32_t i = 0;; ++i) {
      if (i > 65536) return fail("a batch without MI_BATCH_BUFFER_END", i);
      uint32_t v = 0;
      if (!read32(address + 4ull * i, &v)) return fail("batch not mapped", i);
      batch.push_back(v);
      if (v == 0x05000000u) break;
    }
    longest_batch = static_cast<uint32_t>(batch.size()) > longest_batch ? static_cast<uint32_t>(batch.size()) : longest_batch;
    uint32_t at = 0;
    while (at < batch.size()) {
      const uint32_t h = batch[at];
      const uint32_t type = h >> 29;
      uint32_t len = 0;
      if (type == 0) {
        const uint32_t op = (h >> 23) & 0x3F;
        if (op == 0x0A) return true;   // MI_BATCH_BUFFER_END
        len = op < 0x10 ? 1 : (h & 0xFF) + 2;
      } else if (type == 3) {
        const uint32_t key = h >> 16;
        len = key == 0x6904 || key == 0x680B ? 1 : (h & 0xFF) + 2;
      } else {
        return fail("unknown command type", at);
      }
      if (len > batch.size() - at) return fail("packet runs past the end of the batch", at);
      if (!execute(std::vector<uint32_t>(batch.begin() + at, batch.begin() + at + len), at)) return false;
      at += len;
    }
    return fail("no MI_BATCH_BUFFER_END", at);
  }

 private:
  struct Surface {
    uint32_t type = 7, format = 0, width = 0, height = 0, pitch = 0, tile = 0;
    uint64_t address = 0;
  };
  struct Vertex {
    float slot[32][4] = {};
    float sx = 0, sy = 0, sz = 0, w = 1;
  };
  struct Lane {
    bool live = false;
    uint32_t x = 0, y = 0;
    float b[3] = {}, z = 0, w = 1;
  };

  bool fail(const char* why, uint32_t at) {
    if (!error) {
      error = why;
      error_dword = at;
    }
    return false;
  }
  bool bad(const char* why) {
    if (!error) error = why;
    return false;
  }
  const std::vector<uint32_t>* packet(uint32_t header) const {
    auto it = state_.find(header >> 16);
    return it == state_.end() ? nullptr : &it->second;
  }
  uint64_t field(uint32_t header, cmd::CmdField f) const {
    const std::vector<uint32_t>* p = packet(header);
    return p ? get(*p, f) : 0;
  }
  uint64_t address(uint32_t header, cmd::CmdField f) const { return field(header, f) << f.shift; }
  bool have(uint32_t header) const { return packet(header) != nullptr; }

  bool execute(const std::vector<uint32_t>& p, uint32_t at) {
    const uint32_t h = p[0];
    if ((h >> 29) == 0) return true;   // MI_NOOP and the other MI commands: nothing the 3D model needs
    const uint32_t key = h >> 16;
    if (key == (pk::pkt_pipe_control::kHeader >> 16)) {
      ++pipe_controls;
      return true;
    }
    if (key == (pk::pkt_3dstate_vertex_buffers::kHeader >> 16)) {
      for (size_t i = 1; i + 4 <= p.size(); i += 4) {
        std::vector<uint32_t> vb(p.begin() + i, p.begin() + i + 4);
        vertex_buffer_[static_cast<uint32_t>(get(vb, ss::st_vertex_buffer_state::kVertexBufferIndex))] = vb;
      }
      return true;
    }
    if (key == (pk::pkt_3dstate_vertex_elements::kHeader >> 16)) {
      vertex_elements_.assign(p.begin() + 1, p.end());
      return true;
    }
    if (key == (pk::pkt_3dstate_constant_all::kHeader >> 16)) {
      namespace ca = pk::pkt_3dstate_constant_all;
      namespace cd = ss::st_3dstate_constant_all_data;
      const uint32_t stages = static_cast<uint32_t>(get(p, ca::kShaderUpdateEnable));
      const uint32_t buffers = static_cast<uint32_t>(get(p, ca::kPointerBufferMask));
      if (buffers & ~1u) return fail("more than one push-constant buffer is not modelled", at);
      std::pair<uint64_t, uint32_t> c{0, 0};
      if (buffers) {
        if (p.size() < 4) return fail("3DSTATE_CONSTANT_ALL length", at);
        std::vector<uint32_t> data(p.begin() + 2, p.begin() + 4);
        c.first = get_address(data, cd::kPointerToConstantBuffer);
        c.second = static_cast<uint32_t>(get(data, cd::kConstantBufferReadLength));
      }
      for (uint32_t s = 0; s < 5; ++s)
        if (stages & (1u << s)) constant_all_[1u << s] = c;
      return true;
    }
    if (key == (pk::pkt_3dprimitive::kHeader >> 16)) {
      if (p.size() != pk::pkt_3dprimitive::kLength) return fail("3DPRIMITIVE length", at);
      if (!draw(p)) {
        if (!error_dword) error_dword = at;
        return false;
      }
      return true;
    }
    state_[key] = p;
    return true;
  }

  bool decode_surface(uint64_t surface_base, uint32_t entry_offset, Surface* s) const {
    namespace r = ss::st_render_surface_state;
    std::vector<uint32_t> d(r::kLength);
    if (!read_dwords(surface_base + entry_offset, d.data(), r::kLength)) return false;
    s->type = static_cast<uint32_t>(get(d, r::kSurfaceType));
    s->format = static_cast<uint32_t>(get(d, r::kSurfaceFormat));
    s->width = static_cast<uint32_t>(get(d, r::kWidth)) + 1;
    s->height = static_cast<uint32_t>(get(d, r::kHeight)) + 1;
    s->pitch = static_cast<uint32_t>(get(d, r::kSurfacePitch)) + 1;
    s->tile = static_cast<uint32_t>(get(d, r::kTileMode));
    s->address = get_address(d, r::kSurfaceBaseAddress);
    return true;
  }

  const std::vector<Placed>* kernel(uint64_t address) {
    auto it = kernels_.find(address);
    if (it != kernels_.end()) return &it->second;
    std::vector<Placed> code;
    uint64_t at = address;
    for (uint32_t guard = 0; guard < 8192; ++guard) {
      uint32_t w[4];
      if (!read_dwords(at, w, 4)) return nullptr;
      if ((w[0] | w[1] | w[2] | w[3]) == 0) break;   // the zero padding after the kernel
      Placed pl;
      pl.offset = static_cast<uint32_t>(at - address);
      const uint64_t first = uint64_t{w[0]} | uint64_t{w[1]} << 32;
      eu::Word128 word;
      if ((first >> 29) & 1u) {
        if (eu::expand(traits_, first, word) != eu::ExpandStatus::Ok) return nullptr;
        pl.size = 8;
      } else {
        word.qw[0] = first;
        word.qw[1] = uint64_t{w[2]} | uint64_t{w[3]} << 32;
        pl.size = 16;
      }
      if (eu::decode(traits_, word, pl.inst) != eu::DecodeStatus::Ok) return nullptr;
      code.push_back(pl);
      at += pl.size;
    }
    if (code.empty()) return nullptr;
    return &(kernels_[address] = code);
  }

  // The push constants of a stage: its registers (64 bytes) and dwords. The read length counts 32-byte units.
  bool constants_of(uint32_t stage_bit, uint32_t* regs, std::vector<uint32_t>* out) {
    *regs = 0;
    out->clear();
    auto it = constant_all_.find(stage_bit);
    if (it == constant_all_.end() || it->second.second == 0) return true;
    if (it->second.second % 2) return bad("a push-constant read length of an odd number of 32-byte units");
    *regs = it->second.second / 2;
    out->resize(16u * *regs);
    if (!read_dwords(it->second.first, out->data(), 16u * *regs)) return bad("push constants not mapped");
    return true;
  }

  bool fetch_vertex(uint32_t index, uint32_t elements[18][4]) {
    namespace v = ss::st_vertex_element_state;
    namespace b = ss::st_vertex_buffer_state;
    const uint32_t n = static_cast<uint32_t>(vertex_elements_.size() / 2);
    if (n > 18) return bad("too many vertex elements");
    for (uint32_t e = 0; e < n; ++e) {
      const uint32_t* ve = vertex_elements_.data() + 2 * e;
      if (!get(ve, 2, v::kValid)) return bad("vertex element not valid");
      const uint32_t buffer = static_cast<uint32_t>(get(ve, 2, v::kVertexBufferIndex));
      const uint32_t fmt = static_cast<uint32_t>(get(ve, 2, v::kSourceElementFormat));
      const uint32_t offset = static_cast<uint32_t>(get(ve, 2, v::kSourceElementOffset));
      const uint32_t control[4] = {static_cast<uint32_t>(get(ve, 2, v::kComponent0Control)), static_cast<uint32_t>(get(ve, 2, v::kComponent1Control)),
                                   static_cast<uint32_t>(get(ve, 2, v::kComponent2Control)), static_cast<uint32_t>(get(ve, 2, v::kComponent3Control))};
      uint32_t comps = 0;
      if (fmt == kFmtR32Float) comps = 1;
      else if (fmt == kFmtR32G32Float) comps = 2;
      else if (fmt == kFmtR32G32B32Float) comps = 3;
      else if (fmt == kFmtR32G32B32A32Float) comps = 4;
      else return bad("vertex format the model does not know");
      bool src = false;
      for (uint32_t c = 0; c < 4; ++c) src = src || control[c] == 1;   // STORE_SRC
      uint32_t raw[4] = {};
      if (src) {
        auto it = vertex_buffer_.find(buffer);
        if (it == vertex_buffer_.end()) return bad("vertex buffer not set");
        if (get(it->second, b::kNullVertexBuffer)) return bad("fetch from a null vertex buffer");
        const uint64_t base = get_address(it->second, b::kBufferStartingAddress);
        const uint64_t pitch = get(it->second, b::kBufferPitch);
        const uint64_t size = get(it->second, b::kBufferSize);
        const uint64_t at = uint64_t{index} * pitch + offset;
        if (at + 4ull * comps > size) return bad("vertex fetch past the buffer size");
        if (!read_dwords(base + at, raw, comps)) return bad("vertex buffer not mapped");
      }
      for (uint32_t c = 0; c < 4; ++c) {
        switch (control[c]) {
          case 1:
            if (c >= comps) return bad("STORE_SRC past the format's components");
            elements[e][c] = raw[c];
            break;
          case 2: elements[e][c] = 0; break;
          case 3: elements[e][c] = 0x3F800000u; break;
          default: return bad("vertex component control the model does not know");
        }
      }
    }
    return true;
  }

  bool run_vertices(const std::vector<uint32_t>& indices, std::vector<Vertex>& out) {
    namespace vs = pk::pkt_3dstate_vs;
    namespace sba = pk::pkt_state_base_address;
    if (!field(vs::kHeader, vs::kEnable)) return bad("vertex shader not enabled");
    const uint64_t ibase = address(sba::kHeader, sba::kInstructionBaseAddress);
    const std::vector<Placed>* code = kernel(ibase + address(vs::kHeader, vs::kKernelStartPointer));
    if (!code) return bad("vertex kernel does not decode");
    if (traits_.generation >= eu::Generation::Xe3) vs_register_blocks = static_cast<uint32_t>(get(*packet(vs::kHeader), cmd::xe3::pkt_3dstate_vs::kRegistersPerThread));
    uint32_t cregs = 0;
    std::vector<uint32_t> constants;
    if (!constants_of(1u << 0, &cregs, &constants)) return false;
    const uint32_t start = static_cast<uint32_t>(field(vs::kHeader, vs::kDispatchGrfStartRegisterForUrbData));
    if (start != 2 + cregs) return bad("VS URB data start does not follow the push constants");
    const uint32_t elements = static_cast<uint32_t>(vertex_elements_.size() / 2);
    if (2 * field(vs::kHeader, vs::kVertexUrbEntryReadLength) < elements) return bad("VS read length below the vertex elements");
    out.assign(indices.size(), Vertex{});
    uint32_t highest_slot = 0;
    for (size_t first = 0; first < indices.size(); first += 16) {
      Machine m(traits_.generation);
      const uint32_t lanes = static_cast<uint32_t>(indices.size() - first < 16 ? indices.size() - first : 16);
      m.dispatch = (1u << lanes) - 1;
      for (uint32_t c = 0; c < 16; ++c) m.set_dword(1, c, 0x100 + c);
      for (uint32_t i = 0; i < constants.size(); ++i) m.set_dword(2 + i / 16, i % 16, constants[i]);
      for (uint32_t l = 0; l < lanes; ++l) {
        uint32_t el[18][4] = {};
        if (!fetch_vertex(indices[first + l], el)) return false;
        for (uint32_t e = 0; e < elements; ++e)
          for (uint32_t c = 0; c < 4; ++c) m.set_dword(start + 4 * e + c, l, el[e][c]);
      }
      ++vs_threads;
      if (!m.run(code->data(), static_cast<uint32_t>(code->size()))) return bad(m.error ? m.error : "vertex kernel failed");
      for (uint32_t i = 0; i < m.urb_count; ++i) {
        const fake_intel_eu_shader::UrbWrite& u = m.urb[i];
        if (u.handle < 0x100 || u.handle >= 0x100 + lanes || u.slot >= 32) return bad("URB write outside the thread's entries");
        highest_slot = u.slot > highest_slot ? u.slot : highest_slot;
        for (uint32_t c = 0; c < 4; ++c) out[first + (u.handle - 0x100)].slot[u.slot][c] = u.v[c];
      }
    }
    // The URB entry must hold what the kernel wrote (64-byte units, minus one).
    namespace uv = pk::pkt_3dstate_urb_alloc_vs;
    if (!have(uv::kHeader) || field(uv::kHeader, uv::kVsNumberOfUrbEntriesSlice0) == 0) return bad("no vertex URB entries");
    if ((field(uv::kHeader, uv::kVsUrbEntryAllocationSize) + 1) * 64 < (highest_slot + 1) * 16ull) return bad("VUE larger than the URB entry");
    if (field(uv::kHeader, uv::kVsUrbStartingAddressSlice0) * 8192 < 32 * 1024) return bad("vertex URB entries over the push constants");
    // Perspective divide and viewport transform.
    namespace vp = ss::st_sf_clip_viewport;
    std::vector<uint32_t> v(vp::kLength);
    namespace sbaf = pk::pkt_state_base_address;
    const uint64_t dbase = address(sbaf::kHeader, sbaf::kDynamicStateBaseAddress);
    const uint64_t vpp = address(pk::pkt_3dstate_viewport_state_pointers_sf_clip::kHeader, pk::pkt_3dstate_viewport_state_pointers_sf_clip::kSfClipViewportPointer);
    if (!read_dwords(dbase + vpp, v.data(), vp::kLength)) return bad("viewport not mapped");
    const bool transform = field(pk::pkt_3dstate_sf::kHeader, pk::pkt_3dstate_sf::kViewportTransformEnable) != 0;
    const float m00 = bits_float(static_cast<uint32_t>(get(v, vp::kViewportMatrixElementM00)));
    const float m11 = bits_float(static_cast<uint32_t>(get(v, vp::kViewportMatrixElementM11)));
    const float m22 = bits_float(static_cast<uint32_t>(get(v, vp::kViewportMatrixElementM22)));
    const float m30 = bits_float(static_cast<uint32_t>(get(v, vp::kViewportMatrixElementM30)));
    const float m31 = bits_float(static_cast<uint32_t>(get(v, vp::kViewportMatrixElementM31)));
    const float m32 = bits_float(static_cast<uint32_t>(get(v, vp::kViewportMatrixElementM32)));
    for (Vertex& x : out) {
      const float w = x.slot[1][3];
      if (!(w > 0)) return bad("a vertex needs clipping (W <= 0)");
      const float nx = x.slot[1][0] / w, ny = x.slot[1][1] / w, nz = x.slot[1][2] / w;
      x.w = w;
      x.sx = transform ? m00 * nx + m30 : nx;
      x.sy = transform ? m11 * ny + m31 : ny;
      x.sz = transform ? m22 * nz + m32 : nz;
    }
    return true;
  }

  bool rt_pixel(const Surface& rt, uint32_t x, uint32_t y, uint8_t px[4], bool write) const {
    uint8_t* p = byte_at(rt.address + tile4(4ull * x, y, rt.pitch));
    if (!p) return false;
    for (uint32_t i = 0; i < 4; ++i) {
      if (write) p[i] = px[i];
      else px[i] = p[i];
    }
    return true;
  }

  static float factor(uint32_t f, const float s[4], const float d[4], uint32_t c, bool* ok) {
    switch (f) {
      case 1: return 1.0f;           // ONE
      case 17: return 0.0f;          // ZERO
      case 3: return s[3];           // SRC_ALPHA
      case 19: return 1.0f - s[3];   // INV_SRC_ALPHA
      case 2: return s[c];           // SRC_COLOR
      case 4: return d[3];           // DST_ALPHA
      default: *ok = false; return 0;
    }
  }

  bool draw(const std::vector<uint32_t>& prim) {
    namespace pr = pk::pkt_3dprimitive;
    namespace sba = pk::pkt_state_base_address;
    ++draws;
    if (!have(sba::kHeader)) return bad("3DPRIMITIVE before STATE_BASE_ADDRESS");
    if (!have(pk::pkt_3dstate_binding_table_pool_alloc::kHeader)) return bad("3DPRIMITIVE without a binding table pool");
    const uint32_t topo = static_cast<uint32_t>(get(prim, pr::kPrimitiveTopologyType));
    if (topo != 4 && topo != 15) return bad("topology the model does not draw");
    if (field(pk::pkt_3dstate_vf_topology::kHeader, pk::pkt_3dstate_vf_topology::kPrimitiveTopologyType) != topo) return bad("VF_TOPOLOGY differs");
    const bool random = get(prim, pr::kVertexAccessType) != 0;
    const uint32_t count = static_cast<uint32_t>(get(prim, pr::kVertexCountPerInstance));
    const uint32_t start = static_cast<uint32_t>(get(prim, pr::kStartVertexLocation));
    const uint32_t instances = static_cast<uint32_t>(get(prim, pr::kInstanceCount));
    const int32_t base_vertex = static_cast<int32_t>(get(prim, pr::kBaseVertexLocation));
    if (instances != 1) return bad("instancing is not modelled");
    std::vector<uint32_t> indices;
    for (uint32_t i = 0; i < count; ++i) {
      if (!random) {
        indices.push_back(start + i);
        continue;
      }
      namespace ib = pk::pkt_3dstate_index_buffer;
      if (!have(ib::kHeader)) return bad("indexed draw without INDEX_BUFFER");
      const uint32_t fmt = static_cast<uint32_t>(field(ib::kHeader, ib::kIndexFormat));
      const uint32_t bytes = fmt == 2 ? 4 : fmt == 1 ? 2 : 1;
      const uint64_t at = uint64_t{start + i} * bytes;
      if (at + bytes > field(ib::kHeader, ib::kBufferSize)) return bad("index past the index buffer");
      const uint64_t a = address(ib::kHeader, ib::kBufferStartingAddress) + at;
      uint32_t word = 0;
      if (!read32(a & ~uint64_t{3}, &word)) return bad("index buffer not mapped");
      uint32_t v = word >> (8 * (a & 3));
      v &= bytes == 4 ? 0xFFFFFFFFu : bytes == 2 ? 0xFFFFu : 0xFFu;
      indices.push_back(static_cast<uint32_t>(static_cast<int64_t>(v) + base_vertex));
    }
    std::vector<Vertex> verts;
    if (!run_vertices(indices, verts)) return false;

    // Targets.
    const uint64_t sbase = address(sba::kHeader, sba::kSurfaceStateBaseAddress);
    const uint64_t dbase = address(sba::kHeader, sba::kDynamicStateBaseAddress);
    const uint64_t pool = address(pk::pkt_3dstate_binding_table_pool_alloc::kHeader, pk::pkt_3dstate_binding_table_pool_alloc::kBindingTablePoolBaseAddress);
    const uint64_t bt = pool + address(pk::pkt_3dstate_binding_table_pointers_ps::kHeader, pk::pkt_3dstate_binding_table_pointers_ps::kPointerToPsBindingTable);
    uint32_t entry0 = 0;
    if (!read32(bt, &entry0)) return bad("binding table not mapped");
    Surface rt;
    if (!decode_surface(sbase, entry0 & ~63u, &rt)) return bad("surface state not mapped");
    const bool rt_null = rt.type == 7;
    if (!rt_null) {
      if (rt.type != 1 || rt.tile != 3) return bad("render target is not a Tile4 2D surface");
      if (rt.format != kFmtB8G8R8A8Unorm && rt.format != kFmtR8G8B8A8Unorm) return bad("render target format");
      last_rt_address = rt.address;
    }
    namespace db = pk::pkt_3dstate_depth_buffer;
    const bool depth_on = have(db::kHeader) && field(db::kHeader, db::kSurfaceType) == 1;
    Surface depth;
    if (depth_on) {
      if (field(db::kHeader, db::kSurfaceFormat) != 1) return bad("depth format");
      if (field(db::kHeader, db::kTiledMode) != 3) return bad("depth buffer not Tile4");
      depth.address = address(db::kHeader, db::kSurfaceBaseAddress);
      depth.pitch = static_cast<uint32_t>(field(db::kHeader, db::kSurfacePitch)) + 1;
      depth.width = static_cast<uint32_t>(field(db::kHeader, db::kWidth)) + 1;
      depth.height = static_cast<uint32_t>(field(db::kHeader, db::kHeight)) + 1;
    }
    namespace ds = pk::pkt_3dstate_wm_depth_stencil;
    const bool dtest_bit = field(ds::kHeader, ds::kDepthTestEnable) != 0, dwrite_bit = field(ds::kHeader, ds::kDepthBufferWriteEnable) != 0;
    if ((dtest_bit || dwrite_bit) && !depth_on) return bad("depth test without a depth buffer");
    const bool dtest = depth_on && dtest_bit, dwrite = depth_on && dwrite_bit;
    const uint32_t dfunc = static_cast<uint32_t>(field(ds::kHeader, ds::kDepthTestFunction));

    // Pixel stage state.
    namespace ps = pk::pkt_3dstate_ps;
    namespace px = pk::pkt_3dstate_ps_extra;
    if (!field(px::kHeader, px::kPixelShaderValid)) return bad("pixel shader not valid");
    if (!field(ps::kHeader, ps::kKernel0Enable)) return bad("pixel kernel 0 not enabled");
    const uint32_t simd = field(ps::kHeader, ps::kKernel0SimdWidth) == ps::kKernel0SimdWidthSimd32 ? 32 : 16;
    ps_simd = simd;
    const uint64_t ibase = address(sba::kHeader, sba::kInstructionBaseAddress);
    const std::vector<Placed>* pcode = kernel(ibase + address(ps::kHeader, ps::kKernelStartPointer0));
    if (!pcode) return bad("pixel kernel does not decode");
    if (traits_.generation >= eu::Generation::Xe3) ps_register_blocks = static_cast<uint32_t>(get(*packet(ps::kHeader), cmd::xe3::pkt_3dstate_ps::kRegistersPerThread));
    uint32_t pcregs = 0;
    std::vector<uint32_t> pconst;
    if (!constants_of(1u << 4, &pcregs, &pconst)) return false;
    const uint32_t bary_modes = static_cast<uint32_t>(field(pk::pkt_3dstate_wm::kHeader, pk::pkt_3dstate_wm::kBarycentricInterpolationMode));
    if (bary_modes & ~1u) return bad("barycentric mode the model does not know");
    const bool src_depth = field(px::kHeader, px::kPixelShaderUsesSourceDepth) != 0;
    const bool src_w = field(px::kHeader, px::kPixelShaderUsesSourceW) != 0;
    const uint32_t halves = simd == 32 ? 2 : 1;
    Payload pl;
    uint32_t next = halves;   // r0 (and r1): the subspans
    for (uint32_t hf = 0; hf < halves; ++hf) {
      pl.bary[hf] = next;
      if (bary_modes) next += 2;
      pl.depth[hf] = next;
      if (src_depth) next += 1;
      pl.w[hf] = next;
      if (src_w) next += 1;
    }
    const uint32_t const_reg = static_cast<uint32_t>(field(ps::kHeader, ps::kDispatchGrfStartRegisterForConstantSetupData0));
    if (const_reg != next) return bad("PS constant/setup start does not follow the payload");
    pl.const_reg = const_reg;
    pl.setup_reg = const_reg + pcregs;
    pl.src_depth = src_depth;
    pl.src_w = src_w;
    pl.bary_on = bary_modes != 0;

    // Setup (SBE).
    namespace sbe = pk::pkt_3dstate_sbe;
    namespace sw = pk::pkt_3dstate_sbe_swiz;
    namespace oa = ss::st_sf_output_attribute_detail;
    const uint32_t nattr = static_cast<uint32_t>(field(sbe::kHeader, sbe::kNumberOfSfOutputAttributes));
    const uint32_t read_offset = static_cast<uint32_t>(field(sbe::kHeader, sbe::kVertexUrbEntryReadOffset));
    const uint32_t read_length = static_cast<uint32_t>(field(sbe::kHeader, sbe::kVertexUrbEntryReadLength));
    pl.flat = static_cast<uint32_t>(field(sbe::kHeader, sbe::kConstantInterpolationEnable));
    if (nattr > 16) return bad("more SF outputs than the model takes");
    const std::vector<uint32_t>* swiz = packet(sw::kHeader);
    if (nattr && (!swiz || !field(sbe::kHeader, sbe::kAttributeSwizzleEnable))) return bad("SBE without swizzling");
    for (uint32_t a = 0; a < nattr; ++a) {
      const uint32_t detail = ((*swiz)[sw::kGroupDword + a / 2] >> (16 * (a % 2))) & 0xFFFF;
      const bool over = get(&detail, 1, oa::kComponentOverrideX) && get(&detail, 1, oa::kComponentOverrideY) &&
                        get(&detail, 1, oa::kComponentOverrideZ) && get(&detail, 1, oa::kComponentOverrideW);
      const uint32_t s = static_cast<uint32_t>(get(&detail, 1, oa::kSourceAttribute));
      if (!over && s >= 2 * read_length) return bad("SBE source past the read length");
      pl.src_slot[a] = over ? -1 : static_cast<int>(2 * read_offset + s);
    }
    pl.nattr = nattr;
    pl.provoking = static_cast<uint32_t>(field(pk::pkt_3dstate_sf::kHeader, pk::pkt_3dstate_sf::kTriangleStripListProvokingVertexSelect));

    // Raster state.
    namespace ra = pk::pkt_3dstate_raster;
    const uint32_t cull = static_cast<uint32_t>(field(ra::kHeader, ra::kCullMode));
    const bool ccw_front = field(ra::kHeader, ra::kFrontWinding) != 0;
    int64_t sx0 = 0, sy0 = 0, sx1 = 1 << 14, sy1 = 1 << 14;
    if (field(ra::kHeader, ra::kScissorRectangleEnable)) {
      namespace sc = ss::st_scissor_rect;
      std::vector<uint32_t> s(sc::kLength);
      const uint64_t scp = address(pk::pkt_3dstate_scissor_state_pointers::kHeader, pk::pkt_3dstate_scissor_state_pointers::kScissorRectPointer);
      if (!read_dwords(dbase + scp, s.data(), sc::kLength)) return bad("scissor not mapped");
      sx0 = static_cast<int64_t>(get(s, sc::kScissorRectangleXMin)), sy0 = static_cast<int64_t>(get(s, sc::kScissorRectangleYMin));
      sx1 = static_cast<int64_t>(get(s, sc::kScissorRectangleXMax)) + 1, sy1 = static_cast<int64_t>(get(s, sc::kScissorRectangleYMax)) + 1;
    }
    const uint32_t tw = rt_null ? (depth_on ? depth.width : 0) : rt.width, th = rt_null ? (depth_on ? depth.height : 0) : rt.height;
    sx1 = sx1 < tw ? sx1 : tw;
    sy1 = sy1 < th ? sy1 : th;

    // Blend.
    const uint64_t blp = address(pk::pkt_3dstate_blend_state_pointers::kHeader, pk::pkt_3dstate_blend_state_pointers::kBlendStatePointer);
    std::vector<uint32_t> be(2);
    uint32_t bl[3];
    if (!read_dwords(dbase + blp, bl, 3)) return bad("blend state not mapped");
    be[0] = bl[1], be[1] = bl[2];
    namespace bs = ss::st_blend_state_entry;
    const bool blend = get(be, bs::kColorBufferBlendEnable) != 0;
    const uint32_t wmask = (get(be, bs::kWriteDisableRed) ? 0 : 1) | (get(be, bs::kWriteDisableGreen) ? 0 : 2) | (get(be, bs::kWriteDisableBlue) ? 0 : 4) |
                           (get(be, bs::kWriteDisableAlpha) ? 0 : 8);
    if (blend && (get(be, bs::kColorBlendFunction) != 0 || get(be, bs::kAlphaBlendFunction) != 0)) return bad("blend function");
    if (blend != (field(pk::pkt_3dstate_ps_blend::kHeader, pk::pkt_3dstate_ps_blend::kColorBufferBlendEnable) != 0)) return bad("PS_BLEND differs from BLEND_STATE");

    Target t{rt, rt_null, depth, dtest, dwrite, dfunc, blend, be, wmask, sbase, dbase, bt};
    // Primitives.
    for (size_t i = 0; i + 3 <= verts.size(); i += 3) {
      const Vertex* v[3] = {&verts[i], &verts[i + 1], &verts[i + 2]};
      const float area = (v[1]->sx - v[0]->sx) * (v[2]->sy - v[0]->sy) - (v[2]->sx - v[0]->sx) * (v[1]->sy - v[0]->sy);
      const float minx = fminf(v[0]->sx, fminf(v[1]->sx, v[2]->sx)), maxx = fmaxf(v[0]->sx, fmaxf(v[1]->sx, v[2]->sx));
      const float miny = fminf(v[0]->sy, fminf(v[1]->sy, v[2]->sy)), maxy = fmaxf(v[0]->sy, fmaxf(v[1]->sy, v[2]->sy));
      if (topo == 4) {
        if (area == 0) continue;
        const bool front = ccw_front ? area < 0 : area > 0;   // Y down: a negative area is counter-clockwise on screen
        if (cull == 0 || (cull == 3 && !front) || (cull == 2 && front)) {
          ++culled;
          continue;
        }
      }
      int64_t bx0 = static_cast<int64_t>(floorf(minx)), by0 = static_cast<int64_t>(floorf(miny));
      int64_t bx1 = static_cast<int64_t>(ceilf(maxx)), by1 = static_cast<int64_t>(ceilf(maxy));
      bx0 = bx0 > sx0 ? bx0 : sx0, by0 = by0 > sy0 ? by0 : sy0;
      bx1 = bx1 < sx1 ? bx1 : sx1, by1 = by1 < sy1 ? by1 : sy1;
      std::vector<Lane> pending;
      for (int64_t y = by0 & ~int64_t{1}; y < by1; y += 2) {
        for (int64_t x = bx0 & ~int64_t{1}; x < bx1; x += 2) {
          Lane quad[4];
          bool any = false;
          for (uint32_t q = 0; q < 4; ++q) {
            Lane& l = quad[q];
            l.x = static_cast<uint32_t>(x + (q & 1));
            l.y = static_cast<uint32_t>(y + (q >> 1));
            if (l.x < bx0 || l.y < by0 || l.x >= bx1 || l.y >= by1) continue;
            const float cx = float(l.x) + 0.5f, cy = float(l.y) + 0.5f;
            if (topo == 15) {
              if (cx < minx || cx > maxx || cy < miny || cy > maxy) continue;
              l.b[0] = 1, l.b[1] = 0, l.b[2] = 0;
              l.z = v[0]->sz;
              l.w = v[0]->w;
            } else {
              const float e0 = (v[2]->sx - v[1]->sx) * (cy - v[1]->sy) - (v[2]->sy - v[1]->sy) * (cx - v[1]->sx);
              const float e1 = (v[0]->sx - v[2]->sx) * (cy - v[2]->sy) - (v[0]->sy - v[2]->sy) * (cx - v[2]->sx);
              const float e2 = (v[1]->sx - v[0]->sx) * (cy - v[0]->sy) - (v[1]->sy - v[0]->sy) * (cx - v[0]->sx);
              const float l0 = e0 / area, l1 = e1 / area, l2 = e2 / area;
              if (l0 < 0 || l1 < 0 || l2 < 0) continue;
              l.z = l0 * v[0]->sz + l1 * v[1]->sz + l2 * v[2]->sz;
              const float q0 = l0 / v[0]->w, q1 = l1 / v[1]->w, q2 = l2 / v[2]->w, qs = q0 + q1 + q2;
              l.b[0] = q0 / qs, l.b[1] = q1 / qs, l.b[2] = q2 / qs;
              l.w = 1.0f / qs;
            }
            l.live = true;
            any = true;
          }
          if (!any) continue;
          for (const Lane& l : quad) pending.push_back(l);
          if (pending.size() == simd) {
            if (!shade(pending, v, pcode, pconst, pcregs, pl, t)) return false;
            pending.clear();
          }
        }
      }
      if (!pending.empty() && !shade(pending, v, pcode, pconst, pcregs, pl, t)) return false;
    }
    return true;
  }

  struct Payload {
    uint32_t bary[2] = {}, depth[2] = {}, w[2] = {};
    uint32_t const_reg = 0, setup_reg = 0;
    bool src_depth = false, src_w = false, bary_on = false;
    uint32_t nattr = 0, flat = 0, provoking = 0;
    int src_slot[16] = {};
  };
  struct Target {
    Surface rt;
    bool rt_null;
    Surface depth;
    bool dtest, dwrite;
    uint32_t dfunc;
    bool blend;
    std::vector<uint32_t> be;
    uint32_t wmask;
    uint64_t sbase, dbase, bt;
  };

  bool shade(std::vector<Lane>& lanes, const Vertex* const v[3], const std::vector<Placed>* pcode, const std::vector<uint32_t>& pconst, uint32_t pcregs,
             const Payload& pl, const Target& t) {
    const uint32_t n = static_cast<uint32_t>(lanes.size());
    uint32_t mask = 0;
    for (uint32_t i = 0; i < n; ++i) {
      Lane& l = lanes[i];
      if (!l.live) continue;
      if (t.dtest) {
        uint32_t stored = 0;
        if (!read32(t.depth.address + tile4(4ull * l.x, l.y, t.depth.pitch), &stored)) return bad("depth buffer not mapped");
        const float d = bits_float(stored), z = l.z;
        bool pass = false;
        switch (t.dfunc) {
          case 0: pass = true; break;
          case 1: pass = false; break;
          case 2: pass = z < d; break;
          case 3: pass = z == d; break;
          case 4: pass = z <= d; break;
          case 5: pass = z > d; break;
          case 6: pass = z != d; break;
          default: pass = z >= d; break;
        }
        if (!pass) {
          ++depth_rejected;
          continue;
        }
      }
      mask |= 1u << i;
    }
    if (!mask) return true;
    Machine m(traits_.generation);
    m.dispatch = mask;
    m.rt_has_depth = false;
    const uint32_t halves = n > 16 ? 2 : 1;
    for (uint32_t hf = 0; hf < halves; ++hf) {
      // From Xe2 the subspan fields sit in the upper half of r0 (and r1 for the second half): dword 8 on.
      for (uint32_t s = 0; s < 4 && 16 * hf + 4 * s < n; ++s) {
        m.set_word(hf, 2 * 8 + 4 + 2 * s, static_cast<uint16_t>(lanes[16 * hf + 4 * s].x));
        m.set_word(hf, 2 * 8 + 5 + 2 * s, static_cast<uint16_t>(lanes[16 * hf + 4 * s].y));
      }
      m.set_dword(hf, 15, (mask >> (16 * hf)) & 0xFFFF);
    }
    for (uint32_t c = 0; c < n; ++c) {
      const uint32_t hf = c / 16, i = c % 16;
      if (pl.bary_on) {
        m.set_fl(pl.bary[hf], i, lanes[c].b[1]);
        m.set_fl(pl.bary[hf] + 1, i, lanes[c].b[2]);
      }
      if (pl.src_depth) m.set_vfl(pl.depth[hf], i, lanes[c].z);
      if (pl.src_w) m.set_vfl(pl.w[hf], i, lanes[c].w);
    }
    for (uint32_t i = 0; i < pconst.size() && i < 16 * pcregs; ++i) m.set_dword(pl.const_reg + i / 16, i % 16, pconst[i]);
    const uint32_t pv = pl.provoking < 3 ? pl.provoking : 0;
    for (uint32_t a = 0; a < pl.nattr; ++a) {
      for (uint32_t c = 0; c < 4; ++c) {
        float a0 = 0, a1 = 0, a2 = 0;
        if (pl.src_slot[a] >= 0) a0 = v[0]->slot[pl.src_slot[a]][c], a1 = v[1]->slot[pl.src_slot[a]][c], a2 = v[2]->slot[pl.src_slot[a]][c];
        float d1 = a1 - a0, d2 = a2 - a0, k = a0;
        if (pl.flat & (1u << a)) d1 = d2 = 0, k = pl.src_slot[a] >= 0 ? v[pv]->slot[pl.src_slot[a]][c] : 0.0f;
        const uint32_t kk = 4 * a + c, reg = pl.setup_reg + kk / 5, dw = 3 * (kk % 5);
        m.set_fl(reg, dw, k);
        m.set_fl(reg, dw + 1, d1);
        m.set_fl(reg, dw + 2, d2);
      }
    }
    ++ps_threads;
    if (!m.run(pcode->data(), static_cast<uint32_t>(pcode->size()))) return bad(m.error ? m.error : "pixel kernel failed");
    for (uint32_t i = 0; i < m.sampler_count; ++i) {
      SampleRecord r;
      r.bti = m.sampler[i].bti;
      r.sampler = m.sampler[i].sampler;
      uint32_t entry = 0;
      if (!read32(t.bt + 4ull * r.bti, &entry)) return bad("binding table entry not mapped");
      Surface s;
      if (!decode_surface(t.sbase, entry & ~63u, &s)) return bad("texture surface state not mapped");
      r.address = s.address, r.format = s.format, r.width = s.width, r.height = s.height, r.pitch = s.pitch, r.tile_mode = s.tile;
      r.surface_type = s.type;
      namespace smp = ss::st_sampler_state;
      const uint64_t sp = address(pk::pkt_3dstate_sampler_state_pointers_ps::kHeader, pk::pkt_3dstate_sampler_state_pointers_ps::kPointerToPsSamplerState);
      std::vector<uint32_t> st(4);
      if (!read_dwords(t.dbase + sp + 16ull * r.sampler, st.data(), 4)) return bad("sampler state not mapped");
      r.min_filter = static_cast<uint32_t>(get(st, smp::kMinModeFilter));
      r.mag_filter = static_cast<uint32_t>(get(st, smp::kMagModeFilter));
      r.mip_filter = static_cast<uint32_t>(get(st, smp::kMipModeFilter));
      r.address_x = static_cast<uint32_t>(get(st, smp::kTcxAddressControlMode));
      r.address_y = static_cast<uint32_t>(get(st, smp::kTcyAddressControlMode));
      samples.push_back(r);
    }
    for (uint32_t i = 0; i < m.rt_count; ++i) {
      const fake_intel_eu_shader::RtWrite& w = m.rt[i];
      if (w.null_target) continue;
      if (w.bti != 0) return bad("render target write to a binding table entry other than 0");
      if (w.channel >= n || !(mask & (1u << w.channel))) return bad("render target write for a lane that was not dispatched");
      const Lane& l = lanes[w.channel];
      ++pixels_shaded;
      if (t.dwrite && !write32(t.depth.address + tile4(4ull * l.x, l.y, t.depth.pitch), float_bits(l.z))) return bad("depth buffer not mapped");
      if (t.rt_null) continue;
      uint8_t pxl[4];
      if (!rt_pixel(t.rt, l.x, l.y, pxl, false)) return bad("render target not mapped");
      const bool bgra = t.rt.format == kFmtB8G8R8A8Unorm;
      const float d[4] = {pxl[bgra ? 2 : 0] / 255.0f, pxl[1] / 255.0f, pxl[bgra ? 0 : 2] / 255.0f, pxl[3] / 255.0f};
      float s[4];
      for (uint32_t c = 0; c < 4; ++c) s[c] = fminf(fmaxf(w.rgba[c], 0.0f), 1.0f);
      float o[4];
      if (t.blend) {
        bool ok = true;
        namespace bs = ss::st_blend_state_entry;
        const uint32_t sf = static_cast<uint32_t>(get(t.be, bs::kSourceBlendFactor)), df = static_cast<uint32_t>(get(t.be, bs::kDestinationBlendFactor));
        const uint32_t saf = static_cast<uint32_t>(get(t.be, bs::kSourceAlphaBlendFactor)), daf = static_cast<uint32_t>(get(t.be, bs::kDestinationAlphaBlendFactor));
        for (uint32_t c = 0; c < 3; ++c) o[c] = s[c] * factor(sf, s, d, c, &ok) + d[c] * factor(df, s, d, c, &ok);
        o[3] = s[3] * factor(saf, s, d, 3, &ok) + d[3] * factor(daf, s, d, 3, &ok);
        if (!ok) return bad("blend factor the model does not know");
      } else {
        for (uint32_t c = 0; c < 4; ++c) o[c] = s[c];
      }
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(t.wmask & (1u << c))) o[c] = d[c];
        o[c] = fminf(fmaxf(o[c], 0.0f), 1.0f);
      }
      const auto u8 = [](float f) { return static_cast<uint8_t>(lrintf(f * 255.0f)); };
      pxl[bgra ? 2 : 0] = u8(o[0]);
      pxl[1] = u8(o[1]);
      pxl[bgra ? 0 : 2] = u8(o[2]);
      pxl[3] = u8(o[3]);
      if (!rt_pixel(t.rt, l.x, l.y, pxl, true)) return bad("render target not mapped");
    }
    return true;
  }

  const drivertest::DmaArena& arena_;
  uint64_t root_;
  eu::DeviceTraits traits_;
  std::map<uint32_t, std::vector<uint32_t>> state_;
  std::map<uint32_t, std::vector<uint32_t>> vertex_buffer_;
  std::vector<uint32_t> vertex_elements_;
  std::map<uint32_t, std::pair<uint64_t, uint32_t>> constant_all_;
  std::map<uint64_t, std::vector<Placed>> kernels_;
};

}  // namespace fake_intel_xe2_3d
