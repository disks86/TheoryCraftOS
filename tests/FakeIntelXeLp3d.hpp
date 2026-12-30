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

// A model of the Xe-LP render engine's 3D pipeline for the host tests of the 3D device (checklist I6), written from
// docs/Hardware/Intel/Gen12XeLP.md (sections 9.4, 10 and 11), its Commands and Structures companions (through the generated field
// tables, which come from them) and docs/Hardware/Intel/ExecutionUnitIsa.md 11.12 (the thread payloads). It stands behind the real
// XeLpRenderQueue as its batch runner, and reads and writes graphics memory through the real PPGTT (XeLpPpgtt::translate), so an
// address the device forgot to map is a fault.
//
// What it does with a batch:
//   - walks the packets with the length rules of 10.1 (MI: opcodes below 0x10 are one dword; GFX: DWord Length + 2, PIPELINE_SELECT and
//     3DSTATE_VF_STATISTICS one dword); a packet that runs past the end, or a command type it does not know, fails the batch;
//   - keeps the last copy of every state packet; MI_LOAD_REGISTER_IMM into a register file (the aux-table base 0x4200/0x4204, the
//     invalidate register 0x4208, which reads 0 again once the aux TLB is invalidated, so the MI_SEMAPHORE_WAIT poll ends); PIPE_CONTROL
//     post-sync immediate writes go to memory;
//   - 3DPRIMITIVE (TRILIST, RECTLIST): vertex fetch from VERTEX_BUFFERS / VERTEX_ELEMENTS / INDEX_BUFFER, the vertex kernel run on the EU
//     model per 8 vertices (payload: r0, r1 URB handles, push constants from r2, then four registers per element), the VUE read back from
//     its URB writes, the perspective divide and the SF_CLIP_VIEWPORT transform, culling (RASTER), the scissor rectangle, pixel coverage
//     at pixel centres, the Gen12 SIMD8 fragment payload (r0, r1 subspans and pixel mask, perspective barycentrics, source depth and W
//     as PS_EXTRA asks, push constants and the SBE setup data where 3DSTATE_PS says), the pixel kernel run, the depth test
//     (WM_DEPTH_STENCIL) and the source-over blend (BLEND_STATE entry 0) into a Y-tiled render target;
//   - render-target compression: a render target whose surface state has auxiliary mode CCS_E finds its CCS through the aux table
//     (the L3 base from 0x4200, walked as 9.4 gives it); the CCS of a written block becomes non-zero and the block's bytes in memory are
//     scrambled (XOR 0xA5), standing for the compressed form the CPU cannot read; a draw with RenderTargetResolveType FULL writes every
//     covered block back in the clear and zeroes its CCS. Writing to a compressed surface without its aux mapping fails the batch;
//   - sampling: the EU model's sampler answers the first four message parameters (the coordinates); this model records, per sampler
//     message, the texture's surface state (binding table entry) and its SAMPLER_STATE, so a test checks what the device bound.
//
// Assumptions of this model (each is in the status file):
//   - the binding table pointer of 3DSTATE_BINDING_TABLE_POINTERS_PS is (field << 5) from the surface-state base, and entries hold the
//     offset of their surface state from that base (the GT_MODE question the device avoids by putting the table at offset 0);
//   - Width, Height and Pitch of RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER hold the value minus one; depth buffers are Y-tiled;
//   - vertex push constants start at r2 and the URB data at the VS's Dispatch GRF Start Register; the PS's constants start at its
//     Dispatch GRF Start Register for Constant/Setup Data 0 and the setup data right after them;
//   - the SBE reads VUE slot 2 * Read Offset + Source Attribute; constant interpolation takes the provoking vertex of 3DSTATE_SF;
//   - FrontWinding CCW means counter-clockwise on screen (Y down); a pixel is covered when its centre is on the inside of all three
//     edges (or on one of them); no clipping: a vertex with W <= 0 fails the batch;
//   - the depth test runs before the pixel kernel (no kill or computed depth in the tests that use depth);
//   - one CCS nibble per 128 bytes of main surface, the low nibble first; the aux TLB is not cached (the table is walked at each access),
//     and a batch that draws compressed must have invalidated it (LRI 0x4208) first.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeIntelEuShaderMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"

namespace fake_intel_xelp_3d {

using namespace hardware::intel_xelp;
namespace eu = hardware::intel_eu;
using fake_intel_eu_shader::Machine;
using fake_intel_eu_shader::Placed;
using hardware::intel_mem::MemStatus;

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

// Byte offset of (x bytes, row y) in a Y-tiled surface (4 KiB tiles of 128 B x 32 rows, 16-byte columns stored column after column).
inline uint64_t y_tiled(uint64_t x, uint64_t y, uint64_t pitch) {
  const uint64_t tile = (y / 32) * (pitch / 128) + x / 128;
  return tile * 4096 + ((x % 128) / 16) * 512 + (y % 32) * 16 + x % 16;
}

struct SampleRecord {
  uint32_t bti = 0, sampler = 0;
  uint64_t address = 0;          // the texture's surface base
  uint32_t format = 0, width = 0, height = 0, pitch = 0, tile_mode = 0, aux_mode = 0, surface_type = 0;
  uint32_t min_filter = 0, mag_filter = 0, address_x = 0, address_y = 0;
  bool ccs_mapped = false;       // an aux-table entry exists for the texture's first page
};

struct Model final : IXeLpBatchRunner {
  Model(XeLpPpgtt& vm, const eu::DeviceTraits& traits) : vm_(vm), traits_(traits) {}

  // --- knobs
  uint32_t max_dwords = 16383;
  int fail_batch = -1;                          // the batch of that number (counted from 0) reports this status
  MemStatus fail_status = MemStatus::Timeout;

  // --- results
  const char* error = nullptr;
  uint32_t error_dword = 0;
  uint32_t batches = 0, draws = 0, resolves = 0, culled = 0, pixels_shaded = 0, depth_rejected = 0;
  uint32_t aux_invalidations = 0, compressed_blocks_written = 0;
  uint32_t vs_threads = 0, ps_threads = 0, ggtt_writes = 0;
  std::vector<SampleRecord> samples;
  uint64_t last_rt_address = 0;
  uint32_t last_rt_aux_mode = 0;

  uint32_t max_batch_dwords() const override { return max_dwords; }

  MemStatus run_render_batch(ArrayView<const uint32_t> batch) override {
    const uint32_t number = batches++;
    if (static_cast<int>(number) == fail_batch) return fail_status;
    if (batch.size() > max_dwords) return fail("batch longer than the runner takes", 0);
    // Every batch runs in a fresh context: no state carries over.
    state_.clear();
    vertex_buffers_.clear();
    vertex_elements_.clear();
    kernels_.clear();
    constant_all_.clear();
    pipeline_selected_ = false;
    aux_invalidated_ = false;
    uint32_t at = 0;
    while (at < batch.size()) {
      const uint32_t h = batch[at];
      const uint32_t type = h >> 29;
      uint32_t len = 0;
      if (type == 0) {
        const uint32_t op = (h >> 23) & 0x3F;
        len = op < 0x10 ? 1 : (h & 0xFF) + 2;
      } else if (type == 3) {
        const uint32_t key = h >> 16;
        len = key == 0x6904 || key == 0x680B ? 1 : (h & 0xFF) + 2;
      } else {
        return fail("unknown command type", at);
      }
      if (len > batch.size() - at) return fail("packet runs past the end of the batch", at);
      ArrayView<const uint32_t> p = batch.subview(at, len);
      if (!execute(p, at)) return MemStatus::Timeout;
      at += len;
    }
    return MemStatus::Ok;
  }

  // --- memory through the PPGTT
  uint8_t* byte_at(uint64_t gpu) {
    const auto phys = vm_.translate(gpu);
    if (!phys) return nullptr;
    return hardware::driver::dma_pointer(*phys);
  }
  bool read32(uint64_t gpu, uint32_t* v) {
    uint8_t* p = byte_at(gpu);
    if (!p || (gpu & 3)) return false;
    memcpy(v, p, 4);
    return true;
  }
  bool write32(uint64_t gpu, uint32_t v) {
    uint8_t* p = byte_at(gpu);
    if (!p || (gpu & 3)) return false;
    memcpy(p, &v, 4);
    return true;
  }
  bool read_dwords(uint64_t gpu, uint32_t* out, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
      if (!read32(gpu + 4ull * i, &out[i])) return false;
    return true;
  }

  // The CCS byte of a main-surface address through the aux table (nullptr: not mapped).
  uint8_t* ccs_byte(uint64_t main, uint32_t* nibble) {
    const uint64_t l3_base = (uint64_t{regs_[0x4204]} << 32) | regs_[0x4200];
    if (l3_base == 0) return nullptr;
    uint32_t e[2];
    if (!read_dwords((l3_base & ~uint64_t{0x7FFF}) + 8ull * ((main >> 36) & 0xFFF), e, 2) || !(e[0] & 1)) return nullptr;
    const uint64_t l2 = ((uint64_t{e[1]} << 32) | e[0]) & 0x0000FFFFFFFF8000ull;
    if (!read_dwords(l2 + 8ull * ((main >> 24) & 0xFFF), e, 2) || !(e[0] & 1)) return nullptr;
    const uint64_t l1 = ((uint64_t{e[1]} << 32) | e[0]) & 0x0000FFFFFFFFE000ull;
    if (!read_dwords(l1 + 8ull * ((main >> 16) & 0xFF), e, 2) || !(e[0] & 1)) return nullptr;
    const uint64_t ccs = ((uint64_t{e[1]} << 32) | e[0]) & 0x0000FFFFFFFFFF00ull;
    const uint64_t block = (main & 0xFFFF) / 128;
    *nibble = static_cast<uint32_t>(block & 1);
    return byte_at(ccs + block / 2);
  }
  // The CCS code of the 128-byte block of a main-surface address (0xFF: not mapped).
  uint32_t ccs_code(uint64_t main) {
    uint32_t nib = 0;
    uint8_t* b = ccs_byte(main, &nib);
    if (!b) return 0xFF;
    return nib ? (*b >> 4) : (*b & 0xF);
  }

 private:
  struct Surface {
    uint32_t type = 7, format = 0, width = 0, height = 0, pitch = 0, tile = 0, aux = 0;
    uint64_t address = 0;
  };
  struct Vertex {
    float slot[32][4] = {};
    float sx = 0, sy = 0, sz = 0, w = 1;
  };

  MemStatus fail(const char* why, uint32_t at) {
    if (!error) {
      error = why;
      error_dword = at;
    }
    return MemStatus::Timeout;
  }
  bool bad(const char* why) {
    if (!error) error = why;
    return false;
  }
  const std::vector<uint32_t>* packet(uint32_t header) const {
    auto it = state_.find(header >> 16);
    return it == state_.end() ? nullptr : &it->second;
  }
  uint64_t field(uint32_t header, Field f) const {
    const std::vector<uint32_t>* p = packet(header);
    if (!p) return 0;
    return get_field(ArrayView<const uint32_t>(p->data(), p->size()), f);
  }
  bool have(uint32_t header) const { return packet(header) != nullptr; }

  bool execute(ArrayView<const uint32_t> p, uint32_t at) {
    const uint32_t h = p[0];
    const uint32_t type = h >> 29;
    if (type == 0) {
      const uint32_t op = (h >> 23) & 0x3F;
      if (op == 0x22) {   // MI_LOAD_REGISTER_IMM
        for (uint32_t i = 1; i + 1 < p.size(); i += 2) {
          const uint32_t reg = p[i] & 0x7FFFFC;
          regs_[reg] = p[i + 1];
          if (reg == 0x4208 && (p[i + 1] & 1)) {
            ++aux_invalidations;
            aux_invalidated_ = true;
            regs_[reg] = 0;   // the invalidation completes at once
          }
        }
      } else if (op == 0x1C) {   // MI_SEMAPHORE_WAIT, register poll on 0x4208 == 0
        if (p.size() >= 3 && regs_[0x4208] != 0) {
          fail("semaphore wait would not end", at);
          return false;
        }
      }
      return true;
    }
    const uint32_t key = h >> 16;
    if (key == 0x6904) {
      pipeline_selected_ = (h & 3) == 0;
      return true;
    }
    if (key == (pkt::pipe_control::kHeader >> 16)) {
      ArrayView<const uint32_t> v = p;
      // Post-sync writes to the PPGTT (a GGTT destination, or an index into the hardware status page with Store Data Index, is outside
      // this model's address space: counted only).
      if (get_field(v, pkt::pipe_control::kPostSyncOperation) != 0 &&
          (get_field(v, pkt::pipe_control::kDestinationAddressType) != 0 || get_field(v, pkt::pipe_control::kStoreDataIndex) != 0)) {
        ++ggtt_writes;
        return true;
      }
      if (get_field(v, pkt::pipe_control::kPostSyncOperation) == 1) {
        const uint64_t a = get_field(v, pkt::pipe_control::kAddress);
        const uint64_t data = get_field(v, pkt::pipe_control::kImmediateData);
        if (!write32(a, static_cast<uint32_t>(data)) || !write32(a + 4, static_cast<uint32_t>(data >> 32))) {
          fprintf(stderr, "  model: PIPE_CONTROL write to %llx\n", static_cast<unsigned long long>(a));
          fail("PIPE_CONTROL post-sync write to an unmapped address", at);
          return false;
        }
      }
      return true;
    }
    if (key == (pkt::state3d_vertex_buffers::kHeader >> 16)) {
      for (uint32_t i = 1; i + 4 <= p.size(); i += 4) {
        const uint32_t index = static_cast<uint32_t>(get_field(p.subview(i, 4), pkt::vertex_buffer_state::kVertexBufferIndex));
        vertex_buffers_[index] = std::vector<uint32_t>(p.data() + i, p.data() + i + 4);
      }
      return true;
    }
    if (key == (pkt::state3d_constant_all::kHeader >> 16)) {
      namespace ca = pkt::state3d_constant_all;
      const uint32_t stages = static_cast<uint32_t>(get_field(p, ca::kShaderUpdateEnable));
      const uint32_t buffers = static_cast<uint32_t>(get_field(p, ca::kPointerBufferMask));
      if (buffers & ~1u) {
        fail("more than one push-constant buffer is not modelled", at);
        return false;
      }
      std::pair<uint64_t, uint32_t> c{0, 0};
      if (buffers) {
        if (p.size() < 4) {
          fail("3DSTATE_CONSTANT_ALL length", at);
          return false;
        }
        c.first = get_field(p.subview(2, 2), pkt::state3d_constant_all_data::kPointerToConstantBuffer);
        c.second = static_cast<uint32_t>(get_field(p.subview(2, 2), pkt::state3d_constant_all_data::kConstantBufferReadLength));
      }
      for (uint32_t s = 0; s < 5; ++s)
        if (stages & (1u << s)) constant_all_[1u << s] = c;
      return true;
    }
    if (key == (pkt::state3d_vertex_elements::kHeader >> 16)) {
      vertex_elements_.assign(p.data() + 1, p.data() + p.size());
      return true;
    }
    if (key == (pkt::cmd3d_primitive::kHeader >> 16)) {
      if (p.size() != pkt::cmd3d_primitive::kDwords) {
        fail("3DPRIMITIVE length", at);
        return false;
      }
      if (!draw(p)) {
        if (!error_dword) error_dword = at;
        return false;
      }
      return true;
    }
    // Any other state: the latest copy.
    state_[key] = std::vector<uint32_t>(p.data(), p.data() + p.size());
    return true;
  }

  bool decode_surface(uint64_t surface_base, uint32_t entry_offset, Surface* s) {
    uint32_t d[16];
    if (!read_dwords(surface_base + entry_offset, d, 16)) return bad("surface state not mapped");
    ArrayView<const uint32_t> v(d, 16);
    namespace r = pkt::render_surface_state;
    s->type = static_cast<uint32_t>(get_field(v, r::kSurfaceType));
    s->format = static_cast<uint32_t>(get_field(v, r::kSurfaceFormat));
    s->width = static_cast<uint32_t>(get_field(v, r::kWidth)) + 1;
    s->height = static_cast<uint32_t>(get_field(v, r::kHeight)) + 1;
    s->pitch = static_cast<uint32_t>(get_field(v, r::kSurfacePitch)) + 1;
    s->tile = static_cast<uint32_t>(get_field(v, r::kTileMode));
    s->aux = static_cast<uint32_t>(get_field(v, r::kAuxiliarySurfaceMode));
    s->address = get_field(v, r::kSurfaceBaseAddress);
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

  // Push constants of a stage (3DSTATE_CONSTANT_ALL): read length (registers) and the floats.
  bool constants_of(uint32_t stage_bit, uint32_t* regs, std::vector<uint32_t>* out) {
    *regs = 0;
    out->clear();
    auto it = constant_all_.find(stage_bit);
    if (it == constant_all_.end()) return true;
    const uint64_t address = it->second.first;
    *regs = it->second.second;
    out->resize(8u * *regs);
    if (*regs && !read_dwords(address, out->data(), 8u * *regs)) return bad("push constants not mapped");
    return true;
  }

  bool fetch_vertex(uint32_t index, uint32_t instance, uint32_t elements[17][4]) {
    (void)instance;
    const uint32_t n = static_cast<uint32_t>(vertex_elements_.size() / 2);
    if (n > 17) return bad("too many vertex elements");
    for (uint32_t e = 0; e < n; ++e) {
      ArrayView<const uint32_t> ve(vertex_elements_.data() + 2 * e, 2);
      namespace v = pkt::vertex_element_state;
      if (!get_field(ve, v::kValid)) return bad("vertex element not valid");
      const uint32_t buffer = static_cast<uint32_t>(get_field(ve, v::kVertexBufferIndex));
      const uint32_t fmt = static_cast<uint32_t>(get_field(ve, v::kSourceElementFormat));
      const uint32_t offset = static_cast<uint32_t>(get_field(ve, v::kSourceElementOffset));
      const uint32_t control[4] = {static_cast<uint32_t>(get_field(ve, v::kComponent0Control)), static_cast<uint32_t>(get_field(ve, v::kComponent1Control)),
                                   static_cast<uint32_t>(get_field(ve, v::kComponent2Control)), static_cast<uint32_t>(get_field(ve, v::kComponent3Control))};
      uint32_t comps = 0;
      if (fmt == pkt::surface_format::kR32FLOAT) comps = 1;
      else if (fmt == pkt::surface_format::kR32G32FLOAT) comps = 2;
      else if (fmt == pkt::surface_format::kR32G32B32FLOAT) comps = 3;
      else if (fmt == pkt::surface_format::kR32G32B32A32FLOAT) comps = 4;
      else return bad("vertex format the model does not know");
      bool src = false;
      for (uint32_t c = 0; c < 4; ++c) src = src || control[c] == pkt::enum_3d_vertex_component_control::kSTORESRC;
      uint32_t raw[4] = {};
      if (src) {
        auto it = vertex_buffers_.find(buffer);
        if (it == vertex_buffers_.end()) return bad("vertex buffer not set");
        ArrayView<const uint32_t> vb(it->second.data(), 4);
        namespace b = pkt::vertex_buffer_state;
        if (get_field(vb, b::kNullVertexBuffer)) return bad("fetch from a null vertex buffer");
        const uint64_t base = get_field(vb, b::kBufferStartingAddress);
        const uint64_t pitch = get_field(vb, b::kBufferPitch);
        const uint64_t size = get_field(vb, b::kBufferSize);
        const uint64_t at = uint64_t{index} * pitch + offset;
        if (at + 4ull * comps > size) return bad("vertex fetch past the buffer size");
        if (!read_dwords(base + at, raw, comps)) return bad("vertex buffer not mapped");
      }
      for (uint32_t c = 0; c < 4; ++c) {
        switch (control[c]) {
          case pkt::enum_3d_vertex_component_control::kSTORESRC:
            if (c >= comps) return bad("STORE_SRC past the format's components");
            elements[e][c] = raw[c];
            break;
          case pkt::enum_3d_vertex_component_control::kSTORE0: elements[e][c] = 0; break;
          case pkt::enum_3d_vertex_component_control::kSTORE1FP: elements[e][c] = 0x3F800000u; break;
          default: return bad("vertex component control the model does not know");
        }
      }
    }
    return true;
  }

  bool run_vertices(const std::vector<uint32_t>& indices, std::vector<Vertex>& out) {
    namespace vs = pkt::state3d_vs;
    if (!field(vs::kHeader, vs::kEnable) || !field(vs::kHeader, vs::kSIMD8DispatchEnable)) return bad("vertex shader not enabled SIMD8");
    const uint64_t ksp = field(vs::kHeader, vs::kKernelStartPointer) << 6;
    const uint64_t ibase = field(pkt::state_base_address::kHeader, pkt::state_base_address::kInstructionBaseAddress);
    const std::vector<Placed>* code = kernel(ibase + ksp);
    if (!code) return bad("vertex kernel does not decode");
    uint32_t cregs = 0;
    std::vector<uint32_t> constants;
    if (!constants_of(1u << 0, &cregs, &constants)) return false;
    const uint32_t start = static_cast<uint32_t>(field(vs::kHeader, vs::kDispatchGRFStartRegisterForURBData));
    if (start != 2 + cregs) return bad("VS URB data start does not follow the push constants");
    const uint32_t elements = static_cast<uint32_t>(vertex_elements_.size() / 2);
    if (2 * field(vs::kHeader, vs::kVertexURBEntryReadLength) < elements) return bad("VS read length below the vertex elements");
    out.assign(indices.size(), Vertex{});
    for (size_t first = 0; first < indices.size(); first += 8) {
      Machine m(traits_.generation);
      const uint32_t lanes = static_cast<uint32_t>(indices.size() - first < 8 ? indices.size() - first : 8);
      m.dispatch = (1u << lanes) - 1;
      for (uint32_t c = 0; c < 8; ++c) m.set_dword(1, c, 0x100 + c);
      for (uint32_t i = 0; i < constants.size(); ++i) m.set_dword(2 + i / 8, i % 8, constants[i]);
      for (uint32_t l = 0; l < lanes; ++l) {
        uint32_t el[17][4] = {};
        if (!fetch_vertex(indices[first + l], 0, el)) return false;
        for (uint32_t e = 0; e < elements; ++e)
          for (uint32_t c = 0; c < 4; ++c) m.set_dword(start + 4 * e + c, l, el[e][c]);
      }
      ++vs_threads;
      if (!m.run(code->data(), static_cast<uint32_t>(code->size()))) return bad(m.error ? m.error : "vertex kernel failed");
      for (uint32_t i = 0; i < m.urb_count; ++i) {
        const fake_intel_eu_shader::UrbWrite& u = m.urb[i];
        if (u.handle < 0x100 || u.handle >= 0x100 + lanes || u.slot >= 32) return bad("URB write outside the thread's entries");
        for (uint32_t c = 0; c < 4; ++c) out[first + (u.handle - 0x100)].slot[u.slot][c] = u.v[c];
      }
    }
    // Perspective divide and viewport transform.
    uint32_t vp[16];
    const uint64_t dbase = field(pkt::state_base_address::kHeader, pkt::state_base_address::kDynamicStateBaseAddress);
    const uint64_t vpp = field(pkt::state3d_viewport_state_pointers_sf_clip::kHeader, pkt::state3d_viewport_state_pointers_sf_clip::kSFClipViewportPointer) << 6;
    if (!read_dwords(dbase + vpp, vp, 16)) return bad("viewport not mapped");
    const bool transform = field(pkt::state3d_sf::kHeader, pkt::state3d_sf::kViewportTransformEnable) != 0;
    for (Vertex& v : out) {
      const float w = v.slot[1][3];
      if (!(w > 0)) return bad("a vertex needs clipping (W <= 0)");
      const float x = v.slot[1][0] / w, y = v.slot[1][1] / w, z = v.slot[1][2] / w;
      v.w = w;
      if (transform) {
        v.sx = bits_float(vp[0]) * x + bits_float(vp[3]);
        v.sy = bits_float(vp[1]) * y + bits_float(vp[4]);
        v.sz = bits_float(vp[2]) * z + bits_float(vp[5]);
      } else {
        v.sx = x, v.sy = y, v.sz = z;
      }
    }
    return true;
  }

  // RT access: compressed or not.
  bool rt_pixel(const Surface& rt, uint32_t x, uint32_t y, uint8_t px[4], bool write) {
    const uint64_t at = rt.address + y_tiled(4ull * x, y, rt.pitch);
    uint8_t* p = byte_at(at);
    if (!p) return bad("render target not mapped");
    if (rt.aux == 5) {
      uint32_t nib = 0;
      uint8_t* c = ccs_byte(at, &nib);
      if (!c) return bad("compressed render target without an aux-table entry");
      if (!aux_invalidated_) return bad("compressed draw without an aux TLB invalidation in the batch");
      const uint32_t code = nib ? (*c >> 4) : (*c & 0xF);
      uint8_t* block = byte_at(at & ~uint64_t{127});
      if (!block) return bad("render target not mapped");
      if (code == 0 && write) {
        for (uint32_t i = 0; i < 128; ++i) block[i] ^= 0xA5;
        *c = static_cast<uint8_t>(nib ? (*c & 0x0F) | 0xA0 : (*c & 0xF0) | 0x0A);
        ++compressed_blocks_written;
      }
      const uint8_t key = (code != 0 || write) ? 0xA5 : 0;
      for (uint32_t i = 0; i < 4; ++i) {
        if (write) p[i] = static_cast<uint8_t>(px[i] ^ key);
        else px[i] = static_cast<uint8_t>(p[i] ^ key);
      }
      return true;
    }
    for (uint32_t i = 0; i < 4; ++i) {
      if (write) p[i] = px[i];
      else px[i] = p[i];
    }
    return true;
  }
  bool resolve_block(const Surface& rt, uint32_t x, uint32_t y) {
    const uint64_t at = rt.address + y_tiled(4ull * x, y, rt.pitch);
    uint32_t nib = 0;
    uint8_t* c = ccs_byte(at, &nib);
    if (!c) return bad("resolve of a surface without an aux-table entry");
    const uint32_t code = nib ? (*c >> 4) : (*c & 0xF);
    if (code == 0) return true;
    uint8_t* block = byte_at(at & ~uint64_t{127});
    if (!block) return bad("render target not mapped");
    for (uint32_t i = 0; i < 128; ++i) block[i] ^= 0xA5;
    *c = static_cast<uint8_t>(nib ? (*c & 0x0F) : (*c & 0xF0));
    return true;
  }

  static float factor(uint32_t f, const float s[4], const float d[4], uint32_t c, bool* ok) {
    namespace bf = pkt::enum_3d_color_buffer_blend_factor;
    switch (f) {
      case bf::kONE: return 1.0f;
      case bf::kZERO: return 0.0f;
      case bf::kSRCALPHA: return s[3];
      case bf::kINVSRCALPHA: return 1.0f - s[3];
      case bf::kSRCCOLOR: return s[c];
      case bf::kDSTALPHA: return d[3];
      default: *ok = false; return 0;
    }
  }

  bool draw(ArrayView<const uint32_t> prim) {
    namespace pr = pkt::cmd3d_primitive;
    namespace sba = pkt::state_base_address;
    ++draws;
    if (!pipeline_selected_) return bad("3DPRIMITIVE before PIPELINE_SELECT 3D");
    if (!have(sba::kHeader)) return bad("3DPRIMITIVE before STATE_BASE_ADDRESS");
    const uint32_t topo = static_cast<uint32_t>(get_field(prim, pr::kPrimitiveTopologyType));
    if (topo != pkt::enum_3d_prim_topo_type::kTRILIST && topo != pkt::enum_3d_prim_topo_type::kRECTLIST) return bad("topology the model does not draw");
    if (field(pkt::state3d_vf_topology::kHeader, pkt::state3d_vf_topology::kPrimitiveTopologyType) != topo) return bad("VF_TOPOLOGY differs");
    const bool random = get_field(prim, pr::kVertexAccessType) != 0;
    const uint32_t count = prim[2], start = prim[3], instances = prim[4];
    const int32_t base_vertex = static_cast<int32_t>(prim[6]);
    if (instances != 1) return bad("instancing is not modelled");
    std::vector<uint32_t> indices;
    for (uint32_t i = 0; i < count; ++i) {
      if (!random) {
        indices.push_back(start + i);
        continue;
      }
      namespace ib = pkt::state3d_index_buffer;
      if (!have(ib::kHeader)) return bad("indexed draw without INDEX_BUFFER");
      const uint32_t fmt = static_cast<uint32_t>(field(ib::kHeader, ib::kIndexFormat));
      const uint32_t bytes = fmt == 2 ? 4 : fmt == 1 ? 2 : 1;
      const uint64_t at = uint64_t{start + i} * bytes;
      if (at + bytes > field(ib::kHeader, ib::kBufferSize)) return bad("index past the index buffer");
      const uint64_t a = field(ib::kHeader, ib::kBufferStartingAddress) + at;
      uint32_t word = 0;
      if (!read32(a & ~uint64_t{3}, &word)) return bad("index buffer not mapped");
      uint32_t v = word >> (8 * (a & 3));
      v &= bytes == 4 ? 0xFFFFFFFFu : bytes == 2 ? 0xFFFFu : 0xFFu;
      indices.push_back(static_cast<uint32_t>(static_cast<int64_t>(v) + base_vertex));
    }
    std::vector<Vertex> verts;
    if (!run_vertices(indices, verts)) return false;

    // Targets.
    const uint64_t sbase = field(sba::kHeader, sba::kSurfaceStateBaseAddress);
    const uint64_t dbase = field(sba::kHeader, sba::kDynamicStateBaseAddress);
    const uint64_t bt = sbase + (field(pkt::state3d_binding_table_pointers_ps::kHeader, pkt::state3d_binding_table_pointers_ps::kPointerToPSBindingTable) << 5);
    uint32_t entry0 = 0;
    if (!read32(bt, &entry0)) return bad("binding table not mapped");
    Surface rt;
    if (!decode_surface(sbase, entry0 & ~63u, &rt)) return false;
    const bool rt_null = rt.type == 7;
    if (!rt_null) {
      if (rt.type != 1 || rt.tile != 3) return bad("render target is not a Y-tiled 2D surface");
      if (rt.format != pkt::surface_format::kB8G8R8A8UNORM && rt.format != pkt::surface_format::kR8G8B8A8UNORM) return bad("render target format");
      if (rt.aux != 0 && rt.aux != 5) return bad("render target aux mode");
      last_rt_address = rt.address;
      last_rt_aux_mode = rt.aux;
    }
    namespace db = pkt::state3d_depth_buffer;
    const bool depth_on = have(db::kHeader) && field(db::kHeader, db::kSurfaceType) == 1;
    Surface depth;
    if (depth_on) {
      if (field(db::kHeader, db::kSurfaceFormat) != 1) return bad("depth format");
      depth.address = field(db::kHeader, db::kSurfaceBaseAddress);
      depth.pitch = static_cast<uint32_t>(field(db::kHeader, db::kSurfacePitch)) + 1;
      depth.width = static_cast<uint32_t>(field(db::kHeader, db::kWidth)) + 1;
      depth.height = static_cast<uint32_t>(field(db::kHeader, db::kHeight)) + 1;
    }
    namespace ds = pkt::state3d_wm_depth_stencil;
    const bool dtest = depth_on && field(ds::kHeader, ds::kDepthTestEnable);
    const bool dwrite = depth_on && field(ds::kHeader, ds::kDepthBufferWriteEnable);
    const uint32_t dfunc = static_cast<uint32_t>(field(ds::kHeader, ds::kDepthTestFunction));
    if ((dtest || dwrite) && !depth_on) return bad("depth test without a depth buffer");

    // Pixel stage state.
    namespace ps = pkt::state3d_ps;
    namespace px = pkt::state3d_ps_extra;
    if (!field(px::kHeader, px::kPixelShaderValid)) return bad("pixel shader not valid");
    if (!field(ps::kHeader, ps::k8PixelDispatchEnable)) return bad("SIMD8 pixel dispatch not enabled");
    const uint32_t resolve = static_cast<uint32_t>(field(ps::kHeader, ps::kRenderTargetResolveType));
    if (resolve != 0 && resolve != 3) return bad("resolve type the model does not know");
    if (resolve && (rt_null || rt.aux != 5)) return bad("resolve of a surface that is not CCS_E");
    const uint64_t ibase = field(sba::kHeader, sba::kInstructionBaseAddress);
    const std::vector<Placed>* pcode = kernel(ibase + (field(ps::kHeader, ps::kKernelStartPointer0) << 6));
    if (!pcode) return bad("pixel kernel does not decode");
    uint32_t pcregs = 0;
    std::vector<uint32_t> pconst;
    if (!constants_of(1u << 4, &pcregs, &pconst)) return false;
    if (!field(ps::kHeader, ps::kPushConstantEnable)) pcregs = 0, pconst.clear();
    const uint32_t bary_modes = static_cast<uint32_t>(field(pkt::state3d_wm::kHeader, pkt::state3d_wm::kBarycentricInterpolationMode));
    if (bary_modes & ~1u) return bad("barycentric mode the model does not know");
    const bool src_depth = field(px::kHeader, px::kPixelShaderUsesSourceDepth) != 0;
    const bool src_w = field(px::kHeader, px::kPixelShaderUsesSourceW) != 0;
    uint32_t next = 2;
    const uint32_t bary_reg = next;
    if (bary_modes) next += 2;
    const uint32_t depth_reg = next;
    if (src_depth) next += 1;
    const uint32_t w_reg = next;
    if (src_w) next += 1;
    const uint32_t const_reg = static_cast<uint32_t>(field(ps::kHeader, ps::kDispatchGRFStartRegisterForConstantSetupData0));
    if (const_reg != next) return bad("PS constant/setup start does not follow the payload");
    const uint32_t setup_reg = const_reg + pcregs;

    // Setup (SBE).
    namespace sbe = pkt::state3d_sbe;
    namespace sw = pkt::state3d_sbe_swiz;
    namespace oa = pkt::sf_output_attribute_detail;
    const uint32_t nattr = static_cast<uint32_t>(field(sbe::kHeader, sbe::kNumberOfSFOutputAttributes));
    const uint32_t read_offset = static_cast<uint32_t>(field(sbe::kHeader, sbe::kVertexURBEntryReadOffset));
    const uint32_t read_length = static_cast<uint32_t>(field(sbe::kHeader, sbe::kVertexURBEntryReadLength));
    const uint32_t flat = static_cast<uint32_t>(field(sbe::kHeader, sbe::kConstantInterpolationEnable));
    if (nattr > 16) return bad("more SF outputs than the model takes");
    const std::vector<uint32_t>* swiz = packet(sw::kHeader);
    if (nattr && (!swiz || !field(sbe::kHeader, sbe::kAttributeSwizzleEnable))) return bad("SBE without swizzling");
    int src_slot[16];
    for (uint32_t a = 0; a < nattr; ++a) {
      const uint32_t detail = ((*swiz)[1 + a / 2] >> (16 * (a % 2))) & 0xFFFF;
      ArrayView<const uint32_t> dv(&detail, 1);
      const bool over = get_field(dv, oa::kComponentOverrideX) && get_field(dv, oa::kComponentOverrideY) && get_field(dv, oa::kComponentOverrideZ) &&
                        get_field(dv, oa::kComponentOverrideW);
      const uint32_t s = static_cast<uint32_t>(get_field(dv, oa::kSourceAttribute));
      if (!over && s >= 2 * read_length) return bad("SBE source past the read length");
      src_slot[a] = over ? -1 : static_cast<int>(2 * read_offset + s);
    }
    const uint32_t provoking = static_cast<uint32_t>(field(pkt::state3d_sf::kHeader, pkt::state3d_sf::kTriangleStripListProvokingVertexSelect));

    // Raster state.
    namespace ra = pkt::state3d_raster;
    const uint32_t cull = static_cast<uint32_t>(field(ra::kHeader, ra::kCullMode));
    const bool ccw_front = field(ra::kHeader, ra::kFrontWinding) != 0;
    uint32_t sc[2] = {0, 0};
    int64_t sx0 = 0, sy0 = 0, sx1 = 1 << 14, sy1 = 1 << 14;
    if (field(ra::kHeader, ra::kScissorRectangleEnable)) {
      const uint64_t scp = field(pkt::state3d_scissor_state_pointers::kHeader, pkt::state3d_scissor_state_pointers::kScissorRectPointer) << 5;
      if (!read_dwords(dbase + scp, sc, 2)) return bad("scissor not mapped");
      sx0 = sc[0] & 0xFFFF, sy0 = sc[0] >> 16, sx1 = int64_t{sc[1] & 0xFFFF} + 1, sy1 = int64_t{sc[1] >> 16} + 1;
    }
    const uint32_t tw = rt_null ? (depth_on ? depth.width : 0) : rt.width, th = rt_null ? (depth_on ? depth.height : 0) : rt.height;
    sx1 = sx1 < tw ? sx1 : tw;
    sy1 = sy1 < th ? sy1 : th;

    // Blend.
    const uint64_t blp = field(pkt::state3d_blend_state_pointers::kHeader, pkt::state3d_blend_state_pointers::kBlendStatePointer) << 6;
    uint32_t bl[3];
    if (!read_dwords(dbase + blp, bl, 3)) return bad("blend state not mapped");
    ArrayView<const uint32_t> be(bl + 1, 2);
    namespace bs = pkt::blend_state_entry;
    const bool blend = get_field(be, bs::kColorBufferBlendEnable) != 0;
    const uint32_t wmask = (get_field(be, bs::kWriteDisableRed) ? 0 : 1) | (get_field(be, bs::kWriteDisableGreen) ? 0 : 2) |
                           (get_field(be, bs::kWriteDisableBlue) ? 0 : 4) | (get_field(be, bs::kWriteDisableAlpha) ? 0 : 8);
    if (blend && (get_field(be, bs::kColorBlendFunction) != 0 || get_field(be, bs::kAlphaBlendFunction) != 0)) return bad("blend function");
    if (blend != (field(pkt::state3d_ps_blend::kHeader, pkt::state3d_ps_blend::kColorBufferBlendEnable) != 0)) return bad("PS_BLEND differs from BLEND_STATE");

    // Primitives.
    const uint32_t step = 3;
    for (size_t t = 0; t + step <= verts.size(); t += step) {
      const Vertex* v[3] = {&verts[t], &verts[t + 1], &verts[t + 2]};
      const float area = (v[1]->sx - v[0]->sx) * (v[2]->sy - v[0]->sy) - (v[2]->sx - v[0]->sx) * (v[1]->sy - v[0]->sy);
      int64_t bx0, by0, bx1, by1;
      const float minx = fminf(v[0]->sx, fminf(v[1]->sx, v[2]->sx)), maxx = fmaxf(v[0]->sx, fmaxf(v[1]->sx, v[2]->sx));
      const float miny = fminf(v[0]->sy, fminf(v[1]->sy, v[2]->sy)), maxy = fmaxf(v[0]->sy, fmaxf(v[1]->sy, v[2]->sy));
      if (topo == pkt::enum_3d_prim_topo_type::kTRILIST) {
        if (area == 0) continue;
        const bool front = ccw_front ? area < 0 : area > 0;   // Y down: a negative area is counter-clockwise on screen
        if (cull == 0 || (cull == 3 && !front) || (cull == 2 && front)) {
          ++culled;
          continue;
        }
      }
      bx0 = static_cast<int64_t>(floorf(minx)), by0 = static_cast<int64_t>(floorf(miny));
      bx1 = static_cast<int64_t>(ceilf(maxx)), by1 = static_cast<int64_t>(ceilf(maxy));
      bx0 = bx0 > sx0 ? bx0 : sx0, by0 = by0 > sy0 ? by0 : sy0;
      bx1 = bx1 < sx1 ? bx1 : sx1, by1 = by1 < sy1 ? by1 : sy1;
      // Pixels in 2x2 subspans, two subspans per SIMD8 thread.
      struct Lane {
        bool live = false;
        uint32_t x = 0, y = 0;
        float b[3] = {}, z = 0, w = 1;
      };
      std::vector<Lane> pending;
      const auto flush = [&]() -> bool {
        if (pending.empty()) return true;
        return shade(pending.data(), static_cast<uint32_t>(pending.size()), v, pcode, pconst, pcregs, bary_reg, depth_reg, w_reg, setup_reg, src_depth, src_w,
                     bary_modes != 0, nattr, src_slot, flat, provoking, rt, rt_null, depth, dtest, dwrite, dfunc, blend, be, wmask, resolve, sbase, dbase, bt);
      };
      for (int64_t y = by0 & ~int64_t{1}; y < by1; y += 2) {
        for (int64_t x = bx0 & ~int64_t{1}; x < bx1; x += 2) {
          Lane quad[4];
          bool any = false;
          for (uint32_t i = 0; i < 4; ++i) {
            Lane& l = quad[i];
            l.x = static_cast<uint32_t>(x + (i & 1));
            l.y = static_cast<uint32_t>(y + (i >> 1));
            if (l.x < bx0 || l.y < by0 || l.x >= bx1 || l.y >= by1) continue;
            const float cx = float(l.x) + 0.5f, cy = float(l.y) + 0.5f;
            if (topo == pkt::enum_3d_prim_topo_type::kRECTLIST) {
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
              const float q0 = l0 / v[0]->w, q1 = l1 / v[1]->w, q2 = l2 / v[2]->w, q = q0 + q1 + q2;
              l.b[0] = q0 / q, l.b[1] = q1 / q, l.b[2] = q2 / q;
              l.w = 1.0f / q;
            }
            l.live = true;
            any = true;
          }
          if (!any) continue;
          for (const Lane& l : quad) pending.push_back(l);
          if (pending.size() == 8) {
            if (!flush()) return false;
            pending.clear();
          }
        }
      }
      if (!flush()) return false;
    }
    if (resolve) ++resolves;
    return true;
  }

  template <typename Lane>
  bool shade(Lane* lanes, uint32_t n, const Vertex* const v[3], const std::vector<Placed>* pcode, const std::vector<uint32_t>& pconst, uint32_t pcregs,
             uint32_t bary_reg, uint32_t depth_reg, uint32_t w_reg, uint32_t setup_reg, bool src_depth, bool src_w, bool bary, uint32_t nattr,
             const int* src_slot, uint32_t flat, uint32_t provoking, const Surface& rt, bool rt_null, const Surface& depth, bool dtest, bool dwrite,
             uint32_t dfunc, bool blend, ArrayView<const uint32_t> be, uint32_t wmask, uint32_t resolve, uint64_t sbase, uint64_t dbase, uint64_t bt) {
    // Early depth test.
    uint32_t mask = 0;
    for (uint32_t i = 0; i < n; ++i) {
      Lane& l = lanes[i];
      if (!l.live) continue;
      if (dtest) {
        uint32_t stored = 0;
        if (!read32(depth.address + y_tiled(4ull * l.x, l.y, depth.pitch), &stored)) return bad("depth buffer not mapped");
        const float d = bits_float(stored), z = l.z;
        bool pass = false;
        namespace cf = pkt::enum_3d_compare_function;
        switch (dfunc) {
          case cf::kALWAYS: pass = true; break;
          case cf::kNEVER: pass = false; break;
          case cf::kLESS: pass = z < d; break;
          case cf::kLEQUAL: pass = z <= d; break;
          case cf::kGREATER: pass = z > d; break;
          case cf::kGEQUAL: pass = z >= d; break;
          case cf::kEQUAL: pass = z == d; break;
          default: pass = z != d; break;
        }
        if (!pass) {
          ++depth_rejected;
          continue;
        }
      }
      mask |= 1u << i;
    }
    if (!mask) return true;
    if (resolve) {
      for (uint32_t i = 0; i < n; ++i)
        if (mask & (1u << i))
          if (!resolve_block(rt, lanes[i].x, lanes[i].y)) return false;
      return true;
    }
    Machine m(traits_.generation);
    m.dispatch = mask;
    m.rt_has_depth = false;
    for (uint32_t s = 0; s < 2 && 4 * s < n; ++s) {
      m.set_word(1, 4 + 2 * s, static_cast<uint16_t>(lanes[4 * s].x));
      m.set_word(1, 5 + 2 * s, static_cast<uint16_t>(lanes[4 * s].y));
    }
    m.set_dword(1, 7, mask & 0xFFFF);
    for (uint32_t i = 0; i < n; ++i) {
      if (bary) {
        m.set_fl(bary_reg, i, lanes[i].b[1]);
        m.set_fl(bary_reg + 1, i, lanes[i].b[2]);
      }
      if (src_depth) m.set_vfl(depth_reg, i, lanes[i].z);
      if (src_w) m.set_vfl(w_reg, i, lanes[i].w);
    }
    for (uint32_t i = 0; i < pconst.size() && i < 8 * pcregs; ++i) m.set_dword(setup_reg - pcregs + i / 8, i % 8, pconst[i]);
    const uint32_t pv = provoking < 3 ? provoking : 0;
    for (uint32_t a = 0; a < nattr; ++a) {
      for (uint32_t c = 0; c < 4; ++c) {
        float a0 = 0, a1 = 0, a2 = 0;
        if (src_slot[a] >= 0) {
          a0 = v[0]->slot[src_slot[a]][c], a1 = v[1]->slot[src_slot[a]][c], a2 = v[2]->slot[src_slot[a]][c];
        }
        float d1 = a1 - a0, d2 = a2 - a0, k = a0;
        if (flat & (1u << a)) d1 = d2 = 0, k = v[pv]->slot[src_slot[a] >= 0 ? src_slot[a] : 0][c] * (src_slot[a] >= 0 ? 1.0f : 0.0f);
        const uint32_t reg = setup_reg + 2 * a + c / 2, dw = 4 * (c % 2);
        m.set_fl(reg, dw, d1);
        m.set_fl(reg, dw + 1, d2);
        m.set_fl(reg, dw + 3, k);
      }
    }
    ++ps_threads;
    if (!m.run(pcode->data(), static_cast<uint32_t>(pcode->size()))) return bad(m.error ? m.error : "pixel kernel failed");
    // Sampler messages: what the device bound.
    for (uint32_t i = 0; i < m.sampler_count; ++i) {
      SampleRecord r;
      r.bti = m.sampler[i].bti;
      r.sampler = m.sampler[i].sampler;
      uint32_t entry = 0;
      if (!read32(bt + 4ull * r.bti, &entry)) return bad("binding table entry not mapped");
      Surface s;
      if (!decode_surface(sbase, entry & ~63u, &s)) return false;
      r.address = s.address, r.format = s.format, r.width = s.width, r.height = s.height, r.pitch = s.pitch, r.tile_mode = s.tile, r.aux_mode = s.aux;
      r.surface_type = s.type;
      uint32_t nib = 0;
      r.ccs_mapped = ccs_byte(s.address, &nib) != nullptr;
      const uint64_t smp = field(pkt::state3d_sampler_state_pointers_ps::kHeader, pkt::state3d_sampler_state_pointers_ps::kPointerToPSSamplerState) << 5;
      uint32_t st[4];
      if (!read_dwords(dbase + smp + 16ull * r.sampler, st, 4)) return bad("sampler state not mapped");
      ArrayView<const uint32_t> sv(st, 4);
      r.min_filter = static_cast<uint32_t>(get_field(sv, pkt::sampler_state::kMinModeFilter));
      r.mag_filter = static_cast<uint32_t>(get_field(sv, pkt::sampler_state::kMagModeFilter));
      r.address_x = static_cast<uint32_t>(get_field(sv, pkt::sampler_state::kTCXAddressControlMode));
      r.address_y = static_cast<uint32_t>(get_field(sv, pkt::sampler_state::kTCYAddressControlMode));
      samples.push_back(r);
    }
    for (uint32_t i = 0; i < m.rt_count; ++i) {
      const fake_intel_eu_shader::RtWrite& w = m.rt[i];
      if (w.null_target) continue;
      if (w.bti != 0) return bad("render target write to a binding table entry other than 0");
      if (w.channel >= n || !(mask & (1u << w.channel))) return bad("render target write for a lane that was not dispatched");
      const Lane& l = lanes[w.channel];
      ++pixels_shaded;
      if (dwrite && !write32(depth.address + y_tiled(4ull * l.x, l.y, depth.pitch), float_bits(l.z))) return bad("depth buffer not mapped");
      if (rt_null) continue;
      uint8_t pxl[4];
      if (!rt_pixel(rt, l.x, l.y, pxl, false)) return false;
      const bool bgra = rt.format == pkt::surface_format::kB8G8R8A8UNORM;
      float d[4] = {pxl[bgra ? 2 : 0] / 255.0f, pxl[1] / 255.0f, pxl[bgra ? 0 : 2] / 255.0f, pxl[3] / 255.0f};
      float s[4];
      for (uint32_t c = 0; c < 4; ++c) s[c] = fminf(fmaxf(w.rgba[c], 0.0f), 1.0f);
      float o[4];
      if (blend) {
        bool ok = true;
        namespace bs = pkt::blend_state_entry;
        const uint32_t sf = static_cast<uint32_t>(get_field(be, bs::kSourceBlendFactor)), df = static_cast<uint32_t>(get_field(be, bs::kDestinationBlendFactor));
        const uint32_t saf = static_cast<uint32_t>(get_field(be, bs::kSourceAlphaBlendFactor)), daf = static_cast<uint32_t>(get_field(be, bs::kDestinationAlphaBlendFactor));
        for (uint32_t c = 0; c < 3; ++c) o[c] = s[c] * factor(sf, s, d, c, &ok) + d[c] * factor(df, s, d, c, &ok);
        o[3] = s[3] * factor(saf, s, d, 3, &ok) + d[3] * factor(daf, s, d, 3, &ok);
        if (!ok) return bad("blend factor the model does not know");
      } else {
        for (uint32_t c = 0; c < 4; ++c) o[c] = s[c];
      }
      for (uint32_t c = 0; c < 4; ++c) {
        if (!(wmask & (1u << c))) o[c] = d[c];
        o[c] = fminf(fmaxf(o[c], 0.0f), 1.0f);
      }
      const auto u8 = [](float f) { return static_cast<uint8_t>(lrintf(f * 255.0f)); };
      pxl[bgra ? 2 : 0] = u8(o[0]);
      pxl[1] = u8(o[1]);
      pxl[bgra ? 0 : 2] = u8(o[2]);
      pxl[3] = u8(o[3]);
      if (!rt_pixel(rt, l.x, l.y, pxl, true)) return false;
    }
    return true;
  }

  // 3DSTATE_CONSTANT_ALL per stage bit: the buffer address and read length (kept apart from state_: one packet updates several stages).
  std::map<uint32_t, std::pair<uint64_t, uint32_t>> constant_all_;
  XeLpPpgtt& vm_;
  eu::DeviceTraits traits_;
  std::map<uint32_t, std::vector<uint32_t>> state_;
  std::map<uint32_t, std::vector<uint32_t>> vertex_buffers_;
  std::vector<uint32_t> vertex_elements_;
  std::map<uint64_t, std::vector<Placed>> kernels_;
  std::map<uint32_t, uint32_t> regs_;
  bool pipeline_selected_ = false;
  bool aux_invalidated_ = false;
};

}  // namespace fake_intel_xelp_3d
