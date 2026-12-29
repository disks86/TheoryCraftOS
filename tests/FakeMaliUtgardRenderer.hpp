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

// Host tests only: a model of what a Mali Utgard GP job and PP job do with the memory they are given, written from docs/Hardware/Arm/MaliUtgard.md
// 9.2, 9.6, 10.3-10.7, 11.1-11.10 and 16 (not from the driver), plugged into FakeMaliUtgardGpu as its Executor. It reads and writes GPU memory through
// the page tables the MMU points at (9.2: a fault ends the job with an error), so a driver that maps, aligns or fills something wrongly is caught:
//   - GP: the VS list (10.3) runs every DRAW's vertices on the GP shader model (FakeMaliUtgardGpShader.hpp) with the attribute descriptors, the
//     uniform buffer and the varying descriptors of 11.1/11.2 and stores the results where the descriptors say; the PLBU list (10.4) keeps its state
//     registers, reads the PLB pointer array of ARRAY_ADDRESS, assembles points, lines, triangles and the 0xF rectangles, culls them by PRIMITIVE_SETUP,
//     and bins each into the PLB blocks its tiles belong to, taking room from the tile heap for every block entry (PLBU_OUT_OF_MEM when the heap
//     range runs out; the PLBU waits for UPDATE_PLBU_ALLOC and continues with the primitive that did not fit);
//   - PP: the tile stream (10.7) or the DLBU words (5.7) name the tiles; each tile's buffer is cleared to the frame's clear values, every primitive of
//     the tile's block is rasterized (pixel centres, top-left rule) with the render state word of 11.5 (shader, varyings, uniforms, textures, depth,
//     stencil, alpha test, blending, colour mask) on the PP shader model (FakeMaliUtgardPpShader.hpp), and the write-back units of 11.9 store the
//     tile (linear or 16x16 u-interleaved, 9.6).
// What the document leaves to the hardware and this model therefore decides (a driver must not depend on anything else):
//   - the PLB keeps the model's own lists (the block's first word is overwritten with its entry count so the block must be writable memory), and
//     every (primitive, block) entry takes `heap_entry_bytes` of the tile heap;
//   - DRAW_ARRAYS reads positions first + k and DRAW_ELEMENTS index i at INDEXED_DEST + (i - first) x 16, varyings at the same vertex number;
//   - screen y grows downwards and is the memory row the write-back writes (origin and flip words are not interpreted); a triangle with a positive
//     signed area (x1 - x0)(y2 - y0) - (x2 - x0)(y1 - y0) is clockwise as seen: PRIMITIVE_SETUP 0x20000 culls those, 0x40000 the counter-clockwise ones;
//   - the 8-bit tile buffer rounds each channel to 8 bits after every write; depth is Z24 (round(z x 0xFFFFFF)) and stencil 8 bits; the Z24S8
//     write-back word is depth | stencil << 24; texel format RGBA8888 is the bytes B, G, R, A (R, G, B, A with swap R/B); Z24S8_RLD samples as
//     (depth, stencil, 0, 0) and a render state with "shader writes depth and stencil" takes depth from x and stencil from y of the colour register;
//   - texture LOD from the coordinates of the neighbouring pixels (the shader runs again at x + 1 and y + 1 to find them); mip levels of a linear
//     texture other than 0 and cube or 3D textures are not modelled and fail the job;
//   - the tile buffer holds four samples per pixel at Direct3D's standard 4x positions (1/16 pixel: (-2, -6), (6, -2), (-6, 2), (2, 6) from the
//     centre; the document gives no positions). A render state with the multisample field 0xD (11.5) covers a triangle's samples by their positions
//     and tests depth and stencil per sample (depth interpolated there), the shader running once per pixel at its centre; field 0, and points, lines
//     and rectangles, cover all four by the pixel centre. The sample mask (word 8) and alpha to coverage (the first round(alpha x 4) covered samples)
//     limit the samples written; alpha to one sets alpha to 1 after that. A write-back unit with MRT bits 0 writes sample 0; with MRT bits it writes
//     each sample named to address + sample x MRT pitch (9.6, 11.9). Any other multisample field value and a non-zero downsampling factor fail;
//   - fp16 tile buffers, logic ops and primitive modes other than 0, 1, 4 and 0xF are not modelled and fail the job.
// Errata emulated on request (16): DX920 716303 (`erratum_716303`: once a zero-area triangle went through the PLBU, points are lost until a triangle or
// rectangle with area does) and DX920 724627 (`erratum_724627`: an element of the last attribute stream that crosses a 16-byte boundary reads as garbage).
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliUtgardGpShader.hpp"
#include "FakeMaliUtgardGpu.hpp"
#include "FakeMaliUtgardPpShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDescriptorFields.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace drivertest {

class FakeMaliUtgardRenderer final : public FakeMaliUtgardGpu::Executor {
 public:
  explicit FakeMaliUtgardRenderer(DmaArena& arena) : pp_tiles(8, 0), arena_(arena) {}

  // --- Switches.
  bool erratum_716303 = false;
  bool erratum_724627 = false;
  uint32_t heap_entry_bytes = 32;
  bool fail_next_gp = false;   // the next GP job ends with PLBU_INVALID_CMD

  // --- What happened.
  std::vector<std::string> errors;
  uint32_t gp_jobs = 0, vs_draws = 0, vertices = 0, plbu_draws = 0, primitives = 0, culled = 0, points_lost = 0, out_of_memory = 0;
  uint32_t pp_runs = 0, tiles = 0, fragments = 0, texture_samples = 0, largest_stack = 0;
  uint32_t corrupted_attributes = 0;
  uint32_t msaa_primitives = 0, mrt_write_backs = 0;   // primitives drawn with the multisample field, write-back units with MRT bits
  std::vector<uint32_t> pp_tiles;   // tiles rendered per PP index (size 8)
  uint32_t last_pp_dte = 0;         // the page directory of the last PP job (for read_gpu)

  FakeMaliUtgardGpu::GpOutcome run_gp(const FakeMaliUtgardGpu::GpStart& s, uint32_t dte) override {
    namespace r = hardware::mali_utgard::reg;
    ++gp_jobs;
    if (fail_next_gp) {
      fail_next_gp = false;
      return {r::kGpIrqPlbInvalidCmd, 0};
    }
    gp_ = Gp();
    zero_area_seen_ = false;
    gp_.dte = dte;
    gp_.heap_pos = s.heap_start;
    gp_.heap_end = s.heap_end;
    if (s.command & r::kGpCmdStartVs) {
      if (!run_vs(s.vs_start, s.vs_end)) return {r::kGpIrqVsInvalidCmd, 0};
    }
    gp_.pc = s.plbu_start;
    gp_.end = s.plbu_end;
    gp_.plbu = (s.command & r::kGpCmdStartPlbu) != 0;
    if (!gp_.plbu) return {r::kGpIrqVsEndCmdLst, 0};
    return run_plbu((s.command & r::kGpCmdStartVs) ? r::kGpIrqVsEndCmdLst : 0u);
  }
  FakeMaliUtgardGpu::GpOutcome resume_gp(uint32_t heap_start, uint32_t heap_end, uint32_t dte) override {
    gp_.dte = dte;
    gp_.heap_pos = heap_start;
    gp_.heap_end = heap_end;
    return run_plbu(gp_.vs_done_bit);
  }

  uint32_t run_pp(const FakeMaliUtgardGpu::PpStart& s, uint32_t dte, const FakeMaliUtgardGpu::DlbuState& dlbu) override {
    namespace r = hardware::mali_utgard::reg;
    ++pp_runs;
    pp_ = Pp();
    pp_.dte = dte;
    last_pp_dte = dte;
    pp_.index = s.pp;
    for (uint32_t i = 0; i < 23; ++i) pp_.frame[i] = s.frame[i];
    for (uint32_t i = 0; i < 36; ++i) pp_.wb[i] = s.wb[i];
    if (!setup_frame()) return r::kPpIrqBusError;
    const uint32_t list = s.frame[0] & ~7u;
    if (list == 0xFFF00000u) {
      if (!dlbu_tiles(dlbu)) return r::kPpIrqInvalidPlistCommand;
    } else {
      const int result = stream_tiles(list);
      if (result < 0) return r::kPpIrqInvalidPlistCommand;
    }
    if (pp_.failed) return r::kPpIrqBusError;
    return r::kPpIrqEndOfFrame;
  }

  // Reads GPU memory as the GP or the last PP saw it (for tests).
  bool read_gpu(uint32_t dte, uint32_t va, void* out, uint32_t bytes) {
    uint8_t* o = static_cast<uint8_t*>(out);
    for (uint32_t i = 0; i < bytes; ++i) {
      uint8_t* p = translate(dte, va + i, false);
      if (!p) return false;
      o[i] = *p;
    }
    return true;
  }

 private:
  // ------------------------------------------------------------------------------------------------------------------------------ memory (9.2)
  bool fail(const std::string& what) {
    errors.push_back(what);
    return false;
  }
  static std::string hex(uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "0x%x", v);
    return b;
  }
  uint8_t* physical(uint64_t address, uint64_t bytes) {
    if (!arena_.device_range_ok(address, bytes)) return nullptr;
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(address));
  }
  uint8_t* translate(uint32_t dte, uint32_t va, bool write) {
    const uint32_t* dir = reinterpret_cast<const uint32_t*>(physical(dte & ~0xFFFu, 4096));
    if (!dir) return nullptr;
    const uint32_t pde = dir[va >> 22];
    if ((pde & 1u) == 0) return nullptr;
    const uint32_t* table = reinterpret_cast<const uint32_t*>(physical(pde & ~0xFFFu, 4096));
    if (!table) return nullptr;
    const uint32_t pte = table[va >> 12 & 0x3FF];
    if ((pte & 1u) == 0 || (pte & 2u) == 0 || (write && (pte & 4u) == 0)) return nullptr;
    return physical((pte & ~0xFFFu) + (va & 0xFFF), 1);
  }
  bool read32(uint32_t dte, uint32_t va, uint32_t* out) {
    if (va & 3u) return fail("unaligned word read at " + hex(va));
    const uint8_t* p = translate(dte, va, false);
    if (!p) return fail("fault reading " + hex(va));
    memcpy(out, p, 4);
    return true;
  }
  bool write32(uint32_t dte, uint32_t va, uint32_t value) {
    if (va & 3u) return fail("unaligned word write at " + hex(va));
    uint8_t* p = translate(dte, va, true);
    if (!p) return fail("fault writing " + hex(va));
    memcpy(p, &value, 4);
    return true;
  }
  bool read_bytes(uint32_t dte, uint32_t va, uint8_t* out, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; ++i) {
      const uint8_t* p = translate(dte, va + i, false);
      if (!p) return fail("fault reading " + hex(va + i));
      out[i] = *p;
    }
    return true;
  }
  bool write_bytes(uint32_t dte, uint32_t va, const uint8_t* in, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; ++i) {
      uint8_t* p = translate(dte, va + i, true);
      if (!p) return fail("fault writing " + hex(va + i));
      *p = in[i];
    }
    return true;
  }
  bool readf(uint32_t dte, uint32_t va, float* out) {
    uint32_t bits;
    if (!read32(dte, va, &bits)) return false;
    memcpy(out, &bits, 4);
    return true;
  }
  static float as_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
  }
  static uint32_t field(const uint32_t* words, hardware::mali_utgard::desc::DescriptorField f) {
    uint64_t value = 0;
    for (uint32_t b = 0; b < f.size; ++b) {
      const uint32_t bit = f.bit + b;
      value |= uint64_t{(words[bit / 32] >> (bit % 32)) & 1u} << b;
    }
    value = (value << f.shift) + f.minus;
    return static_cast<uint32_t>(f.log2 ? uint64_t{1} << (value & 63) : value);
  }

  // ------------------------------------------------------------------------------------------------------------------------------ VS (10.3)
  struct Vs {
    uint32_t uniforms_va = 0, uniform_bytes = 0, shader_va = 0, shader_bytes = 0, instructions = 0;
    uint32_t attributes_va = 0, attributes = 0, varyings_va = 0, varyings = 0;
    bool have_uniforms = false, have_shader = false, have_info = false, have_attributes = false, have_varyings = false;
  };
  bool run_vs(uint32_t start, uint32_t end) {
    if (start > end || ((end - start) & 7u)) return fail("VS list bounds");
    Vs vs;
    for (uint32_t pc = start; pc < end; pc += 8) {
      uint32_t w0, w1;
      if (!read32(gp_.dte, pc, &w0) || !read32(gp_.dte, pc + 4, &w1)) return false;
      const uint32_t top = w1 >> 28;
      if (w1 == 0x50000000u || w1 == 0x60000000u || w1 == 0x10000041u) continue;   // semaphores, UNKNOWN2, UNKNOWN1
      if (w1 == 0x10000040u) {
        vs.instructions = (w0 >> 10 & 0x3FF) + 1;
        vs.have_info = true;
      } else if (w1 == 0x10000042u) {
        // VARYING_ATTRIBUTE_COUNT: checked against the address commands.
      } else if (top == 0x3) {
        vs.uniforms_va = w0, vs.uniform_bytes = w1 >> 12 & 0xFFFF, vs.have_uniforms = true;
      } else if (top == 0x4) {
        vs.shader_va = w0, vs.shader_bytes = w1 >> 12 & 0xFFFF, vs.have_shader = true;
      } else if (top == 0x2) {
        const uint32_t count = w1 >> 17 & 0x1F;
        if ((w1 & 0xF) == 8) vs.varyings_va = w0, vs.varyings = count, vs.have_varyings = true;
        else vs.attributes_va = w0, vs.attributes = count, vs.have_attributes = true;
      } else if ((w1 & 0xFFFFFF00u) == 0) {
        const uint32_t count = (w0 >> 24) | (w1 & 0xFF) << 8;
        if (!vs.have_shader || !vs.have_info || !vs.have_attributes || !vs.have_varyings) return fail("VS DRAW before its state");
        if (!vs_draw(vs, count)) return false;
      } else {
        return fail("unknown VS command " + hex(w1));
      }
    }
    return true;
  }
  bool load_attribute(uint32_t dte, uint32_t va, uint32_t type, uint32_t components, bool last, GpVec4* out) {
    GpVec4 v;
    v[3] = 1.0f;
    uint32_t size = 0;
    for (uint32_t c = 0; c < components; ++c) {
      if (type == 0) {
        if (!readf(dte, va + 4 * c, &v[c])) return false;
        size = 4;
      } else if (type == 3) {
        uint8_t b[2];
        if (!read_bytes(dte, va + 2 * c, b, 2)) return false;
        v[c] = PpShaderModel::half_to_float(static_cast<uint16_t>(b[0] | b[1] << 8));
        size = 2;
      } else if (type == 9) {
        uint8_t b;
        if (!read_bytes(dte, va + c, &b, 1)) return false;
        v[c] = b / 255.0f;
        size = 1;
      } else {
        return fail("attribute type " + hex(type) + " not modelled");
      }
    }
    if (last && erratum_724627 && (va & 15u) + size * components > 16) {
      for (uint32_t c = 0; c < 4; ++c) v[c] = 12345.0f;   // DX920 724627: the stream's data crossed a 16-byte boundary
      ++corrupted_attributes;
    }
    *out = v;
    return true;
  }
  bool vs_draw(const Vs& vs, uint32_t count) {
    ++vs_draws;
    if (vs.shader_bytes != vs.instructions * 16 || (vs.shader_va & 15u)) return fail("VS shader size or alignment");
    std::vector<uint32_t> code(vs.instructions * 4);
    for (uint32_t i = 0; i < code.size(); ++i)
      if (!read32(gp_.dte, vs.shader_va + 4 * i, &code[i])) return false;
    GpVertexInputs in;
    if (vs.have_uniforms && vs.uniform_bytes) {
      in.uniforms.resize(vs.uniform_bytes / 16);
      for (uint32_t row = 0; row < in.uniforms.size(); ++row)
        for (uint32_t c = 0; c < 4; ++c)
          if (!readf(gp_.dte, vs.uniforms_va + 16 * row + 4 * c, &in.uniforms[row][c])) return false;
    }
    uint32_t adesc[16][2] = {}, vdesc[16][2] = {};
    for (uint32_t a = 0; a < vs.attributes && a < 16; ++a)
      if (!read32(gp_.dte, vs.attributes_va + 8 * a, &adesc[a][0]) || !read32(gp_.dte, vs.attributes_va + 8 * a + 4, &adesc[a][1])) return false;
    for (uint32_t d = 0; d < vs.varyings && d < 16; ++d)
      if (!read32(gp_.dte, vs.varyings_va + 8 * d, &vdesc[d][0]) || !read32(gp_.dte, vs.varyings_va + 8 * d + 4, &vdesc[d][1])) return false;
    in.attributes.resize(vs.attributes);
    for (uint32_t v = 0; v < count; ++v) {
      for (uint32_t a = 0; a < vs.attributes; ++a) {
        const uint32_t stride = adesc[a][1] >> 11, type = adesc[a][1] >> 2 & 0x1FF, components = (adesc[a][1] & 3) + 1;
        if (!load_attribute(gp_.dte, adesc[a][0] + v * stride, type, components, a + 1 == vs.attributes, &in.attributes[a])) return false;
      }
      const GpVertexResult r = GpShaderModel::run(code, in);
      if (!r.ok) return fail(std::string("GP shader: ") + r.error);
      ++vertices;
      for (uint32_t d = 0; d < vs.varyings; ++d) {
        const uint32_t stride = vdesc[d][1] >> 11, low = vdesc[d][1] & 0x3F;
        const uint32_t va = vdesc[d][0] + v * stride;
        if (low == 0x20) {
          for (uint32_t c = 0; c < 4; ++c) {
            uint32_t bits;
            memcpy(&bits, &r.varyings[d].v[c], 4);
            if (!write32(gp_.dte, va + 4 * c, bits)) return false;
          }
        } else if (low == 0x21) {
          uint32_t bits;
          memcpy(&bits, &r.varyings[d].v[0], 4);
          if (!write32(gp_.dte, va, bits)) return false;
        } else {
          if ((low & 0x0C) == 0x0C) return fail("fp16 varyings not modelled");
          for (uint32_t c = 0; c < (low & 3) + 1; ++c) {
            uint32_t bits;
            memcpy(&bits, &r.varyings[d].v[c], 4);
            if (!write32(gp_.dte, va + 4 * c, bits)) return false;
          }
        }
      }
    }
    return true;
  }

  // ------------------------------------------------------------------------------------------------------------------------------ PLBU (10.4)
  struct Vertex {
    float x = 0, y = 0, z = 0, iw = 1;
    uint32_t index = 0;   // the vertex number the varyings are read at
  };
  struct Prim {
    uint32_t kind = 0;    // 0 point, 1 line, 2 triangle, 3 rectangle
    uint32_t rsw = 0;
    Vertex v[3];
    uint32_t scissor[4] = {};   // minx, miny, maxx, maxy
    float size = 1;
    bool front = true;
  };
  struct Gp {
    uint32_t dte = 0, pc = 0, end = 0, heap_pos = 0, heap_end = 0;
    bool plbu = false;
    uint32_t vs_done_bit = 0;
    uint32_t state[16] = {};
    bool state_set[16] = {};
    uint32_t block_w = 0, array_va = 0, array_blocks = 0;
    uint32_t rsw = 0, positions = 0;
    uint32_t scissor[4] = {0, 0, 0, 0};
    bool have_scissor = false, have_head = false;
    uint32_t prim_done = 0;   // primitives of the current draw command already binned (resume point)
    uint32_t tiles_w = 0, tiles_h = 0, shift_w = 0, shift_h = 0;
  };
  bool viewport_set() const {
    for (uint32_t r = 5; r <= 8; ++r)
      if (!gp_.state_set[r]) return false;
    return true;
  }
  FakeMaliUtgardGpu::GpOutcome run_plbu(uint32_t vs_bit) {
    namespace r = hardware::mali_utgard::reg;
    gp_.vs_done_bit = vs_bit;
    const FakeMaliUtgardGpu::GpOutcome error{vs_bit | r::kGpIrqPlbInvalidCmd, 0};
    while (gp_.pc < gp_.end) {
      uint32_t w0, w1;
      if (!read32(gp_.dte, gp_.pc, &w0) || !read32(gp_.dte, gp_.pc + 4, &w1)) return error;
      const uint32_t top = w1 >> 28;
      if (w1 == 0x50000000u) return {vs_bit | r::kGpIrqPlbuEndCmdLst, 0};   // END
      if ((w1 & 0xFFFFFF00u) == 0x10000100u) {
        const uint32_t reg = w1 & 0xFF;
        if (reg > 0xF) return fail("PLBU state register " + hex(reg)), error;
        gp_.state[reg] = w0;
        gp_.state_set[reg] = true;
      } else if ((w1 >> 24) == 0x28) {
        if (!job_head(w0, (w1 & 0xFFFFFF) + 1)) return error;
      } else if (top == 0x3) {
        gp_.block_w = w0 & 0xFF;
      } else if (top == 0x6 || top == 0xA || top == 0xD) {
        // semaphores; limadriver's store-state and flush commands
      } else if (top == 0x7) {
        gp_.scissor[0] = (w1 & 0x1FFF) << 2 | w0 >> 30;
        gp_.scissor[2] = (w1 >> 13 & 0x7FFF) + 1;
        gp_.scissor[1] = w0 & 0x3FFF;
        gp_.scissor[3] = (w0 >> 15 & 0x7FFF) + 1;
        gp_.have_scissor = true;
      } else if (top == 0x8) {
        gp_.rsw = w0;
        gp_.positions = (w1 & 0x0FFFFFFFu) << 4;
      } else if (top == 0xF) {
        gp_.pc = w0;
        continue;
      } else if ((w1 & 0xFFE00000u) == 0 || (w1 & 0xFFE00000u) == 0x00200000u) {
        const int result = plbu_draw(w0, w1);
        if (result < 0) return error;
        if (result == 0) {   // out of heap: wait for more, at this command
          ++out_of_memory;
          return {r::kGpIrqPlbuOutOfMem, gp_.heap_pos};
        }
        gp_.prim_done = 0;
      } else {
        return fail("unknown PLBU command " + hex(w1)), error;
      }
      gp_.pc += 8;
    }
    return fail("PLBU list without END"), error;
  }
  bool job_head(uint32_t array_va, uint32_t blocks) {
    if (array_va & 63u) return fail("PLB pointer array not 64-byte aligned (GX525 475814)");
    if (!gp_.state_set[0x9] || !gp_.state_set[0xC] || gp_.block_w == 0) return fail("ARRAY_ADDRESS before the tiled dimensions, block step or stride");
    const uint32_t tiles_w = (gp_.state[0x9] >> 24) + 1, tiles_h = (gp_.state[0x9] >> 8 & 0xFF) + 1;
    const uint32_t shift_w = gp_.state[0xC] & 0x3F, shift_h = gp_.state[0xC] >> 16 & 0x3F;
    const uint32_t block_w = ((tiles_w - 1) >> shift_w) + 1, block_h = ((tiles_h - 1) >> shift_h) + 1;
    if (block_w != gp_.block_w) return fail("BLOCK_STRIDE does not match the tiles and shifts");
    if (blocks < block_w * block_h) return fail("pointer array smaller than the frame's blocks");
    gp_.array_va = array_va;
    gp_.array_blocks = blocks;
    gp_.tiles_w = tiles_w, gp_.tiles_h = tiles_h, gp_.shift_w = shift_w, gp_.shift_h = shift_h;
    for (uint32_t j = 0; j < block_w * block_h; ++j) {
      uint32_t block;
      if (!read32(gp_.dte, array_va + 4 * j, &block)) return false;
      if (block & 511u) return fail("PLB block not 512-byte aligned");
      blocks_[block].clear();
      if (!write32(gp_.dte, block, 0)) return false;
    }
    gp_.have_head = true;
    return true;
  }
  bool position(uint32_t va, Vertex* out) {
    float p[4];
    for (uint32_t c = 0; c < 4; ++c)
      if (!readf(gp_.dte, va + 4 * c, &p[c])) return false;
    out->x = p[0], out->y = p[1], out->z = p[2], out->iw = p[3];
    return true;
  }
  // 1: done; 0: out of heap (resume at this primitive); -1: error.
  int plbu_draw(uint32_t w0, uint32_t w1) {
    const bool indexed = (w1 & 0x00200000u) != 0;
    const uint32_t mode = w1 >> 16 & 0x1F, count = (w0 >> 24) | (w1 & 0xFFFF) << 8, first = w0 & 0xFFFFFF;
    if (!gp_.have_head) return fail("draw before the job head"), -1;
    if (!viewport_set()) return fail("draw before the viewport (GX525 559615)"), -1;
    if (!gp_.have_scissor) return fail("draw without a scissor"), -1;
    if (gp_.rsw & 63u) return fail("RSW not 64-byte aligned"), -1;
    if (gp_.prim_done == 0) ++plbu_draws;
    const uint32_t setup = gp_.state[0xB];
    const uint32_t index_size = (setup & 0x800) ? 4 : (setup & 0x400) ? 2 : 1;
    uint32_t per = 0, kind = 0;
    switch (mode) {
      case 0: per = 1, kind = 0; break;
      case 1: per = 2, kind = 1; break;
      case 4: per = 3, kind = 2; break;
      case 0xF: per = 3, kind = 3; break;
      default: return fail("primitive mode " + hex(mode) + " not modelled"), -1;
    }
    const uint32_t prims = count / per;
    for (uint32_t k = gp_.prim_done; k < prims; ++k) {
      Prim p;
      p.kind = kind;
      p.rsw = gp_.rsw;
      for (uint32_t s = 0; s < 4; ++s) p.scissor[s] = gp_.scissor[s];
      for (uint32_t c = 0; c < per; ++c) {
        uint32_t n = first + k * per + c;
        uint32_t positions = gp_.positions;
        if (indexed) {
          if (!gp_.state_set[0x1] || !gp_.state_set[0x0]) return fail("DRAW_ELEMENTS before INDICES / INDEXED_DEST"), -1;
          uint8_t b[4] = {};
          if (!read_bytes(gp_.dte, gp_.state[0x1] + (k * per + c) * index_size, b, index_size)) return -1;
          const uint32_t i = index_size == 4 ? (b[0] | b[1] << 8 | b[2] << 16 | uint32_t{b[3]} << 24) : index_size == 2 ? (b[0] | b[1] << 8) : b[0];
          if (i < first) return fail("index below the draw's first"), -1;
          n = i - first;
          positions = gp_.state[0x0];
        }
        p.v[c].index = n;
        if (!position(positions + 16 * n, &p.v[c])) return -1;
      }
      if (kind == 0) {
        if (setup & 0x1000) {
          p.size = as_float(gp_.state[0xD]);
        } else {   // INDEXED_PT_SIZE: one float per vertex (indexed draws only, 10.4)
          if (!indexed || !gp_.state_set[0x2]) return fail("per-vertex point sizes without INDEXED_PT_SIZE"), -1;
          if (!readf(gp_.dte, gp_.state[0x2] + 4 * p.v[0].index, &p.size)) return -1;
        }
        if (erratum_716303 && zero_area_seen_) {
          ++points_lost;   // DX920 716303
          continue;
        }
      } else if (kind == 1) {
        p.size = gp_.state_set[0xD] ? as_float(gp_.state[0xD]) : 1.0f;
      } else if (kind == 2) {
        const float area = (p.v[1].x - p.v[0].x) * (p.v[2].y - p.v[0].y) - (p.v[2].x - p.v[0].x) * (p.v[1].y - p.v[0].y);
        if (area == 0.0f) {
          zero_area_seen_ = true;
          ++culled;
          continue;
        }
        zero_area_seen_ = false;
        const bool clockwise = area > 0;
        if ((clockwise && (setup & 0x20000)) || (!clockwise && (setup & 0x40000))) {
          ++culled;
          continue;
        }
        p.front = clockwise != (field_rsw_front_ccw(p.rsw) == 1);
      } else {
        zero_area_seen_ = false;
      }
      // The tiles it touches, inside the scissor and the frame.
      float x0, y0, x1, y1;
      bounds(p, &x0, &y0, &x1, &y1);
      const float sx0 = static_cast<float>(p.scissor[0]), sy0 = static_cast<float>(p.scissor[1]);
      const float sx1 = static_cast<float>(p.scissor[2]), sy1 = static_cast<float>(p.scissor[3]);
      x0 = fmaxf(x0, sx0), y0 = fmaxf(y0, sy0), x1 = fminf(x1, sx1), y1 = fminf(y1, sy1);
      x1 = fminf(x1, static_cast<float>(gp_.tiles_w * 16)), y1 = fminf(y1, static_cast<float>(gp_.tiles_h * 16));
      if (!(x0 < x1 && y0 < y1)) {
        ++culled;
        continue;
      }
      const uint32_t tx0 = static_cast<uint32_t>(x0) / 16, ty0 = static_cast<uint32_t>(y0) / 16;
      const uint32_t tx1 = (static_cast<uint32_t>(ceilf(x1)) + 15) / 16, ty1 = (static_cast<uint32_t>(ceilf(y1)) + 15) / 16;
      std::vector<uint32_t> blocks;
      for (uint32_t ty = ty0; ty < ty1 && ty < gp_.tiles_h; ++ty)
        for (uint32_t tx = tx0; tx < tx1 && tx < gp_.tiles_w; ++tx) {
          const uint32_t j = (ty >> gp_.shift_h) * gp_.block_w + (tx >> gp_.shift_w);
          if (j >= gp_.array_blocks) return fail("block outside the pointer array"), -1;
          uint32_t block;
          if (!read32(gp_.dte, gp_.array_va + 4 * j, &block)) return -1;
          bool seen = false;
          for (uint32_t b : blocks) seen |= b == block;
          if (!seen) blocks.push_back(block);
        }
      const uint64_t need = uint64_t{heap_entry_bytes} * blocks.size();
      if (gp_.heap_pos > gp_.heap_end || gp_.heap_end - gp_.heap_pos < need) {
        gp_.prim_done = k;
        return 0;
      }
      // The entries go to the heap: the bytes must be mapped and writable.
      for (uint64_t at = 0; at < need; at += 4)
        if (!write32(gp_.dte, gp_.heap_pos + static_cast<uint32_t>(at), 0xC0DE0000u | static_cast<uint32_t>(primitives & 0xFFFF))) return -1;
      gp_.heap_pos += static_cast<uint32_t>(need);
      for (uint32_t block : blocks) {
        std::vector<Prim>& list = blocks_[block];
        list.push_back(p);
        if (!write32(gp_.dte, block, static_cast<uint32_t>(list.size()))) return -1;
      }
      ++primitives;
    }
    return 1;
  }
  uint32_t field_rsw_front_ccw(uint32_t rsw) {
    uint32_t w14 = 0;
    (void)read32(gp_.dte, rsw + 14 * 4, &w14);
    return w14 >> 12 & 1u;
  }
  static void bounds(const Prim& p, float* x0, float* y0, float* x1, float* y1) {
    const uint32_t n = p.kind == 0 ? 1 : p.kind == 1 ? 2 : 3;
    *x0 = *x1 = p.v[0].x, *y0 = *y1 = p.v[0].y;
    for (uint32_t i = 1; i < n; ++i) {
      *x0 = fminf(*x0, p.v[i].x), *x1 = fmaxf(*x1, p.v[i].x);
      *y0 = fminf(*y0, p.v[i].y), *y1 = fmaxf(*y1, p.v[i].y);
    }
    const float half = p.kind <= 1 ? fmaxf(p.size, 1.0f) * 0.5f + 1.0f : 0.0f;
    *x0 -= half, *y0 -= half, *x1 += half, *y1 += half;
  }

  // ------------------------------------------------------------------------------------------------------------------------------ PP (10.6, 10.7, 11)
  struct TileBuffer {
    float color[4][256][4];   // [sample][pixel][channel]
    uint32_t depth[4][256];
    uint8_t stencil[4][256];
  };
  static constexpr float kSampleX[4] = {0.375f, 0.875f, 0.125f, 0.625f};
  static constexpr float kSampleY[4] = {0.125f, 0.375f, 0.625f, 0.875f};
  struct Pp {
    uint32_t dte = 0, index = 0;
    uint32_t frame[23] = {}, wb[36] = {};
    uint32_t width = 0, height = 0;
    uint32_t stack_va = 0, stack_slots = 0;
    bool failed = false;
    TileBuffer tile;
    std::map<uint32_t, std::vector<uint32_t>> code;   // fragment programs by address
  };
  bool setup_frame() {
    namespace pf = hardware::mali_utgard::desc::pp_frame;
    if (pp_.frame[3] & 1u) return fail("fp16 tile buffer not modelled");
    pp_.width = field(pp_.frame, pf::kBoundingBoxRight);
    pp_.height = field(pp_.frame, pf::kBoundingBoxBottom);
    pp_.stack_va = field(pp_.frame, pf::kFragmentStackAddress);
    pp_.stack_slots = field(pp_.frame, pf::kFragmentStackSize);
    if (field(pp_.frame, pf::kFragmentStackPointerInitialValue) != pp_.stack_slots) return fail("stack pointer is not the stack size");
    largest_stack = pp_.stack_slots > largest_stack ? pp_.stack_slots : largest_stack;
    // The stack of this PP: slots x 0x400 bytes, mapped and writable (11.7).
    for (uint32_t at = 0; at < pp_.stack_slots * 0x400u; at += 4096)
      if (!translate(pp_.dte, pp_.stack_va + at, true)) return fail("fragment stack not mapped");
    if (pp_.stack_slots && !translate(pp_.dte, pp_.stack_va + pp_.stack_slots * 0x400u - 1, true)) return fail("fragment stack not mapped");
    const uint32_t background = field(pp_.frame, pf::kRenderAddress);
    uint32_t word;
    if (!read32(pp_.dte, background, &word)) return fail("background RSW not mapped");
    return true;
  }
  int stream_tiles(uint32_t list) {
    for (uint32_t at = list;; at += 16) {
      uint32_t w[4];
      for (uint32_t k = 0; k < 4; ++k)
        if (!read32(pp_.dte, at + 4 * k, &w[k])) return -1;
      if (w[0] == 0 && w[1] == 0xBC000000u && w[2] == 0 && w[3] == 0) return 0;
      if (w[0] != 0 || (w[1] & 0xFFFF0000u) != 0xB8000000u || (w[2] & 0xE0000003u) != 0xE0000002u || w[3] != 0xB0000000u)
        return fail("bad tile stream entry"), -1;
      const uint32_t block = (w[2] & 0x1FFFFFFCu) << 3;
      if (!render_tile(w[1] & 0xFF, w[1] >> 8 & 0xFF, block)) return -1;
    }
  }
  bool dlbu_tiles(const FakeMaliUtgardGpu::DlbuState& d) {
    if ((d.pp_mask >> pp_.index & 1u) == 0) return fail("DLBU job on a PP outside PP_ENABLE_MASK");
    const uint32_t tiles_w = (d.fb_dim & 0xFF) + 1, tiles_h = (d.fb_dim >> 16 & 0xFF) + 1;
    const uint32_t shift_w = d.conf & 0x3F, shift_h = d.conf >> 16 & 0x3F, block_bytes = 128u << (d.conf >> 28 & 3);
    const uint32_t block_w = ((tiles_w - 1) >> shift_w) + 1;
    uint32_t rank = 0, members = 0;
    for (uint32_t i = 0; i < 8; ++i) {
      if ((d.pp_mask >> i & 1u) == 0) continue;
      if (i < pp_.index) ++rank;
      ++members;
    }
    for (uint32_t t = 0; t < tiles_w * tiles_h; ++t) {
      if (t % members != rank) continue;
      const uint32_t tx = t % tiles_w, ty = t / tiles_w;
      const uint32_t block = (d.vbase & ~0xFFFu) + ((ty >> shift_h) * block_w + (tx >> shift_w)) * block_bytes;
      if (!render_tile(tx, ty, block)) return false;
    }
    return true;
  }
  bool render_tile(uint32_t tx, uint32_t ty, uint32_t block) {
    namespace pf = hardware::mali_utgard::desc::pp_frame;
    if (tx * 16 >= pp_.width || ty * 16 >= pp_.height) return fail("tile outside the frame");
    auto found = blocks_.find(block);
    if (found == blocks_.end()) return fail("tile of a PLB block no GP job wrote: " + hex(block));
    uint32_t count;
    if (!read32(pp_.dte, block, &count) || count != found->second.size()) return fail("PLB block contents changed");
    ++tiles;
    ++pp_tiles[pp_.index & 7];
    const uint32_t clear = pp_.frame[6];
    for (uint32_t sm = 0; sm < 4; ++sm)
      for (uint32_t i = 0; i < 256; ++i) {
        for (uint32_t c = 0; c < 4; ++c) pp_.tile.color[sm][i][c] = static_cast<float>(clear >> (8 * c) & 0xFF) / 255.0f;
        pp_.tile.depth[sm][i] = field(pp_.frame, pf::kClearValueDepth);
        pp_.tile.stencil[sm][i] = static_cast<uint8_t>(field(pp_.frame, pf::kClearValueStencil));
      }
    for (const Prim& p : found->second)
      if (!rasterize(p, tx, ty)) return false;
    return write_back(tx, ty);
  }

  // --- rasterization
  bool rasterize(const Prim& p, uint32_t tx, uint32_t ty) {
    namespace rs = hardware::mali_utgard::desc::render_state;
    Rsw s;
    if (!rsw(p.rsw, &s)) return pp_.failed = true, false;
    const uint32_t msaa = field(s.w, rs::kMsaa);
    if (msaa != 0 && msaa != 0xD) return fail("multisample field " + hex(msaa) + " not modelled"), pp_.failed = true, false;
    const bool per_sample = msaa == 0xD && p.kind == 2;
    if (msaa) ++msaa_primitives;
    for (uint32_t py = ty * 16; py < ty * 16 + 16; ++py) {
      for (uint32_t px = tx * 16; px < tx * 16 + 16; ++px) {
        if (px >= pp_.width || py >= pp_.height) continue;
        if (px < p.scissor[0] || px >= p.scissor[2] || py < p.scissor[1] || py >= p.scissor[3]) continue;
        float w[3];
        uint32_t mask = 0;
        float z[4] = {};
        if (per_sample) {
          for (uint32_t sm = 0; sm < 4; ++sm) {
            float ws[3];
            if (!cover(p, px + kSampleX[sm], py + kSampleY[sm], ws)) continue;
            mask |= 1u << sm;
          }
          if (mask == 0) continue;
          // Varyings at the centre (extrapolated when the centre is outside), depth at each sample's position.
          if (!weights(p, px + 0.5f, py + 0.5f, w)) continue;
          for (uint32_t sm = 0; sm < 4; ++sm) {
            float ws[3];
            if (!weights(p, px + kSampleX[sm], py + kSampleY[sm], ws)) ws[0] = w[0], ws[1] = w[1], ws[2] = w[2];
            z[sm] = ws[0] * p.v[0].z + ws[1] * p.v[1].z + ws[2] * p.v[2].z;
          }
        } else {
          if (!cover(p, px + 0.5f, py + 0.5f, w)) continue;
          mask = 0xF;
        }
        if (!fragment(p, s, px, py, w, mask, per_sample ? z : nullptr)) return false;
      }
    }
    return true;
  }
  static float edge(const Vertex& a, const Vertex& b, float x, float y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); }
  static bool top_left(const Vertex& a, const Vertex& b, bool positive) {
    // Edge a -> b of a triangle whose signed area has the sign `positive` (y down): a top edge runs horizontally, a left edge downwards.
    const float dx = b.x - a.x, dy = b.y - a.y;
    return positive ? (dy == 0 ? dx > 0 : dy < 0) : (dy == 0 ? dx < 0 : dy > 0);
  }
  // Whether the pixel centre (x, y) is covered, and the weights of the vertices there (screen-space linear).
  bool cover(const Prim& p, float x, float y, float* w) const {
    if (p.kind == 0) {
      const float h = fmaxf(p.size, 1.0f) * 0.5f;
      w[0] = 1, w[1] = w[2] = 0;
      return x >= p.v[0].x - h && x < p.v[0].x + h && y >= p.v[0].y - h && y < p.v[0].y + h;
    }
    if (p.kind == 1) {
      const Vertex &a = p.v[0], &b = p.v[1];
      const float dx = b.x - a.x, dy = b.y - a.y;
      float t;
      if (fabsf(dx) >= fabsf(dy)) {   // x-major: one pixel per column
        if (dx == 0) return false;
        t = (x - a.x) / dx;
        const float yl = a.y + t * dy;
        if (!(t >= 0 && t < 1) || !(floorf(yl) == floorf(y))) return false;
      } else {
        t = (y - a.y) / dy;
        const float xl = a.x + t * dx;
        if (!(t >= 0 && t < 1) || !(floorf(xl) == floorf(x))) return false;
      }
      w[0] = 1 - t, w[1] = t, w[2] = 0;
      return true;
    }
    if (p.kind == 3) {
      // Corners v0 = (x+w, y), v1 = (x, y), v2 = (x, y+h).
      const float x0 = fminf(p.v[1].x, p.v[0].x), x1 = fmaxf(p.v[1].x, p.v[0].x);
      const float y0 = fminf(p.v[1].y, p.v[2].y), y1 = fmaxf(p.v[1].y, p.v[2].y);
      if (!(x >= x0 && x < x1 && y >= y0 && y < y1)) return false;
      const float s = (x - p.v[1].x) / (p.v[0].x - p.v[1].x), t = (y - p.v[1].y) / (p.v[2].y - p.v[1].y);
      w[0] = s, w[1] = 1 - s - t, w[2] = t;
      return true;
    }
    const Vertex &a = p.v[0], &b = p.v[1], &c = p.v[2];
    const float area = edge(a, b, c.x, c.y);
    const bool positive = area > 0;
    const float e0 = edge(b, c, x, y), e1 = edge(c, a, x, y), e2 = edge(a, b, x, y);
    auto inside = [&](float e, const Vertex& u, const Vertex& v) { return positive ? (e > 0 || (e == 0 && top_left(u, v, true))) : (e < 0 || (e == 0 && top_left(u, v, false))); };
    if (!inside(e0, b, c) || !inside(e1, c, a) || !inside(e2, a, b)) return false;
    w[0] = e0 / area, w[1] = e1 / area, w[2] = e2 / area;
    return true;
  }

  // --- the render state word, per fragment
  struct Rsw {
    uint32_t w[16];
  };
  bool rsw(uint32_t va, Rsw* out) {
    for (uint32_t i = 0; i < 16; ++i)
      if (!read32(pp_.dte, va + 4 * i, &out->w[i])) return false;
    return true;
  }
  bool program(uint32_t va, const std::vector<uint32_t>** out) {
    auto found = pp_.code.find(va);
    if (found == pp_.code.end()) {
      std::vector<uint32_t> words;
      for (uint32_t i = 0; i < 4096; ++i) {
        const uint8_t* p = translate(pp_.dte, va + 4 * i, false);
        if (!p) break;
        uint32_t word;
        memcpy(&word, p, 4);
        words.push_back(word);
      }
      if (words.empty()) return fail("fragment shader not mapped");
      found = pp_.code.emplace(va, std::move(words)).first;
    }
    *out = &found->second;
    return true;
  }
  // The varyings of the render state (types in words 10, 11, 15), read at one vertex, by slot.
  bool varyings_at(const Rsw& s, uint32_t vertex, std::vector<PpVec4>* out) {
    namespace rs = hardware::mali_utgard::desc::render_state;
    const uint32_t stride = field(s.w, rs::kVaryingStride), base = field(s.w, rs::kVaryingsAddress);
    out->clear();
    if (!base || !stride) return true;
    const hardware::mali_utgard::desc::DescriptorField types[10] = {rs::kVaryingType0, rs::kVaryingType1, rs::kVaryingType2, rs::kVaryingType3,
                                                                    rs::kVaryingType4, rs::kVaryingType5, rs::kVaryingType6, rs::kVaryingType7,
                                                                    rs::kVaryingType8, rs::kVaryingType9};
    uint32_t offset = 0;
    for (uint32_t i = 0; i < 12; ++i) {
      const uint32_t t = i < 10 ? field(s.w, types[i]) : i == 10 ? (field(s.w, rs::kVaryingType10Low) | field(s.w, rs::kVaryingType10High) << 2)
                                                                  : field(s.w, rs::kVaryingType11);
      uint32_t size, components;
      switch (t) {
        case 0: size = 16, components = 4; break;
        case 1: size = 8, components = 2; break;
        default: return fail("varying type " + std::to_string(t) + " not modelled");
      }
      offset = (offset + size - 1) & ~(size - 1);
      if (offset + size > stride) break;
      PpVec4 v;
      for (uint32_t c = 0; c < components; ++c)
        if (!readf(pp_.dte, base + vertex * stride + offset + 4 * c, &v[c])) return false;
      out->push_back(v);
      offset += size;
    }
    return true;
  }
  bool uniforms(const Rsw& s, std::vector<PpVec4>* out) {
    namespace rs = hardware::mali_utgard::desc::render_state;
    out->clear();
    if (!field(s.w, rs::kHasUniforms)) return true;
    uint32_t block;
    if (!read32(pp_.dte, field(s.w, rs::kUniformsAddress), &block)) return false;
    const uint32_t rows = 1u << field(s.w, rs::kUniformCount);   // the block is 8 x 2^code bytes of float16 (11.5)
    out->resize(rows);
    for (uint32_t row = 0; row < rows; ++row)
      for (uint32_t c = 0; c < 4; ++c) {
        uint8_t b[2];
        if (!read_bytes(pp_.dte, block + 8 * row + 2 * c, b, 2)) return false;
        (*out)[row][c] = PpShaderModel::half_to_float(static_cast<uint16_t>(b[0] | b[1] << 8));
      }
    return true;
  }

  // --- textures (11.6)
  struct Texture {
    uint32_t w[16];
    uint32_t format, width, height, levels_va[11], stride;
    bool swap, tiled, unnorm, min_nearest, mag_nearest, mip_linear;
    uint32_t wrap[2];
    float min_lod, max_lod, bias, border[4];
  };
  bool texture(const Rsw& s, uint32_t sampler, Texture* t) {
    namespace rs = hardware::mali_utgard::desc::render_state;
    namespace td = hardware::mali_utgard::desc::texture_descriptor;
    if (!field(s.w, rs::kHasSamplers) || sampler >= field(s.w, rs::kSamplerCount)) return fail("sampler outside the render state's count");
    uint32_t descriptor;
    if (!read32(pp_.dte, field(s.w, rs::kTexturesAddress) + 4 * sampler, &descriptor)) return false;
    if (descriptor & 63u) return fail("texture descriptor not 64-byte aligned");
    for (uint32_t i = 0; i < 16; ++i)
      if (!read32(pp_.dte, descriptor + 4 * i, &t->w[i])) return false;
    t->format = field(t->w, td::kTexelFormat);
    t->swap = field(t->w, td::kSwapRb) != 0;
    t->tiled = field(t->w, td::kLayout) == 3;
    t->stride = field(t->w, td::kStride);
    if (!t->tiled && !field(t->w, td::kHasStride)) return fail("linear texture without a stride");
    t->unnorm = field(t->w, td::kUnnormCoords) != 0;
    if (field(t->w, td::kCubeMap) || field(t->w, td::kSamplerDim) == 2) return fail("cube and 3D textures not modelled");
    t->width = field(t->w, td::kWidth), t->height = field(t->w, td::kHeight);
    const hardware::mali_utgard::desc::DescriptorField mips[11] = {td::kMip0, td::kMip1, td::kMip2, td::kMip3, td::kMip4, td::kMip5,
                                                                   td::kMip6, td::kMip7, td::kMip8, td::kMip9, td::kMip10};
    for (uint32_t i = 0; i < 11; ++i) t->levels_va[i] = field(t->w, mips[i]);
    t->min_nearest = field(t->w, td::kMinImgFilterNearest) != 0;
    t->mag_nearest = field(t->w, td::kMagImgFilterNearest) != 0;
    t->mip_linear = field(t->w, td::kMipfilter) == 3;
    t->wrap[0] = field(t->w, td::kWrapS), t->wrap[1] = field(t->w, td::kWrapT);
    t->min_lod = field(t->w, td::kMinLod) / 16.0f;
    t->max_lod = field(t->w, td::kMaxLod) / 16.0f;
    const uint32_t bias = field(t->w, td::kLodBias);
    t->bias = static_cast<float>(static_cast<int32_t>(bias << 23) >> 23) / 16.0f;
    const hardware::mali_utgard::desc::DescriptorField borders[4] = {td::kBorderRed, td::kBorderGreen, td::kBorderBlue, td::kBorderAlpha};
    for (uint32_t c = 0; c < 4; ++c) t->border[c] = field(t->w, borders[c]) / 65535.0f;
    if (t->width == 0 || t->height == 0) return fail("texture of size 0");
    return true;
  }
  static uint32_t interleave(uint32_t x, uint32_t y) {   // 9.6
    uint32_t spread = 0, inter = 0;
    for (uint32_t k = 0; k < 4; ++k) {
      spread |= (x >> k & 1u) << (2 * k);
      inter |= (y >> k & 1u) << (2 * k) | (y >> k & 1u) << (2 * k + 1);
    }
    return inter ^ spread;
  }
  bool texel(const Texture& t, uint32_t level, int32_t x, int32_t y, PpVec4* out) {
    const uint32_t w = t.width >> level ? t.width >> level : 1, h = t.height >> level ? t.height >> level : 1;
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= w || static_cast<uint32_t>(y) >= h) return fail("texel outside its level");
    uint32_t offset;
    if (t.tiled) {
      const uint32_t stride = ((w + 15) & ~15u) * 4;
      offset = (static_cast<uint32_t>(y) / 16) * stride * 16 + (static_cast<uint32_t>(x) / 16) * 256 * 4 + interleave(x % 16, y % 16) * 4;
    } else {
      if (level != 0) return fail("mip levels of linear textures not modelled");
      offset = static_cast<uint32_t>(y) * t.stride + static_cast<uint32_t>(x) * 4;
    }
    uint32_t word;
    if (!read32(pp_.dte, t.levels_va[level] + offset, &word)) return false;
    if (t.format == 0x16 || t.format == 0x17) {
      const float b0 = (word & 0xFF) / 255.0f, b1 = (word >> 8 & 0xFF) / 255.0f, b2 = (word >> 16 & 0xFF) / 255.0f, b3 = (word >> 24) / 255.0f;
      *out = PpVec4{{t.swap ? b0 : b2, b1, t.swap ? b2 : b0, t.format == 0x17 ? 1.0f : b3}};
    } else if (t.format == 0x32) {
      *out = PpVec4{{(word & 0xFFFFFF) / 16777215.0f, static_cast<float>(word >> 24), 0, 0}};
    } else {
      return fail("texel format " + hex(t.format) + " not modelled");
    }
    return true;
  }
  static int32_t wrap_coord(int32_t i, uint32_t size, uint32_t mode, bool* border) {
    const int32_t n = static_cast<int32_t>(size);
    switch (mode) {
      case 0: return ((i % n) + n) % n;
      case 1: case 2: return i < 0 ? 0 : i >= n ? n - 1 : i;
      case 3: if (i < 0 || i >= n) *border = true; return i < 0 ? 0 : i >= n ? n - 1 : i;
      case 4: {
        const int32_t period = 2 * n, m = ((i % period) + period) % period;
        return m < n ? m : period - 1 - m;
      }
      default: {   // mirror clamp-to-edge (and the mirror clamps read the same way here)
        const int32_t m = i < 0 ? -1 - i : i;
        return m >= n ? n - 1 : m;
      }
    }
  }
  bool fetch(const Texture& t, uint32_t level, int32_t x, int32_t y, PpVec4* out) {
    const uint32_t w = t.width >> level ? t.width >> level : 1, h = t.height >> level ? t.height >> level : 1;
    bool border = false;
    const int32_t wx = wrap_coord(x, w, t.wrap[0], &border), wy = wrap_coord(y, h, t.wrap[1], &border);
    if (border) {
      *out = PpVec4{{t.border[0], t.border[1], t.border[2], t.border[3]}};
      return true;
    }
    return texel(t, level, wx, wy, out);
  }
  bool filter(const Texture& t, uint32_t level, float u, float v, bool nearest, PpVec4* out) {
    const uint32_t w = t.width >> level ? t.width >> level : 1, h = t.height >> level ? t.height >> level : 1;
    const float x = t.unnorm ? u : u * w, y = t.unnorm ? v : v * h;
    if (nearest) return fetch(t, level, static_cast<int32_t>(floorf(x)), static_cast<int32_t>(floorf(y)), out);
    const float fx = x - 0.5f, fy = y - 0.5f;
    const int32_t x0 = static_cast<int32_t>(floorf(fx)), y0 = static_cast<int32_t>(floorf(fy));
    const float ax = fx - x0, ay = fy - y0;
    PpVec4 a, b, c, d;
    if (!fetch(t, level, x0, y0, &a) || !fetch(t, level, x0 + 1, y0, &b) || !fetch(t, level, x0, y0 + 1, &c) || !fetch(t, level, x0 + 1, y0 + 1, &d))
      return false;
    for (uint32_t k = 0; k < 4; ++k) (*out)[k] = (a[k] * (1 - ax) + b[k] * ax) * (1 - ay) + (c[k] * (1 - ax) + d[k] * ax) * ay;
    return true;
  }
  bool sample(const Texture& t, float u, float v, float lambda, PpVec4* out) {
    ++texture_samples;
    if (t.unnorm) return filter(t, 0, u, v, true, out);
    lambda += t.bias;
    const bool magnify = lambda <= 0;
    const bool nearest = magnify ? t.mag_nearest : t.min_nearest;
    float l = lambda < t.min_lod ? t.min_lod : lambda > t.max_lod ? t.max_lod : lambda;
    if (!t.mip_linear || magnify) {
      const uint32_t level = static_cast<uint32_t>(floorf(l + 0.5f));
      if (level > 10 || !t.levels_va[level]) return fail("mip level without an address");
      return filter(t, level, u, v, nearest, out);
    }
    const uint32_t l0 = static_cast<uint32_t>(floorf(l)), l1 = l0 + 1 <= static_cast<uint32_t>(t.max_lod) ? l0 + 1 : l0;
    PpVec4 a, b;
    if (l0 > 10 || l1 > 10 || !filter(t, l0, u, v, nearest, &a) || !filter(t, l1, u, v, nearest, &b)) return false;
    const float f = l - static_cast<float>(l0);
    for (uint32_t k = 0; k < 4; ++k) (*out)[k] = a[k] * (1 - f) + b[k] * f;
    return true;
  }

  // --- one fragment
  bool interpolate(const Prim& p, const Rsw& s, const float* w, std::vector<PpVec4>* out, float* z, float* iw) {
    const uint32_t n = p.kind == 0 ? 1 : p.kind == 1 ? 2 : 3;
    std::vector<PpVec4> at[3];
    for (uint32_t i = 0; i < n; ++i)
      if (!varyings_at(s, p.v[i].index, &at[i])) return false;
    float denominator = 0;
    for (uint32_t i = 0; i < n; ++i) denominator += w[i] * p.v[i].iw;
    *iw = denominator;
    *z = 0;
    for (uint32_t i = 0; i < n; ++i) *z += w[i] * p.v[i].z;
    out->assign(at[0].size(), PpVec4());
    for (uint32_t slot = 0; slot < at[0].size(); ++slot)
      for (uint32_t c = 0; c < 4; ++c) {
        float sum = 0;
        for (uint32_t i = 0; i < n; ++i) sum += w[i] * p.v[i].iw * at[i][slot][c];
        (*out)[slot][c] = p.kind == 3 || denominator == 0 ? [&] {   // rectangles: plain (the corners share w)
          float plain = 0;
          for (uint32_t i = 0; i < n; ++i) plain += w[i] * at[i][slot][c];
          return plain;
        }()
                                                             : sum / denominator;
      }
    return true;
  }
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
  static uint8_t stencil_op(uint32_t op, uint8_t value, uint8_t reference) {
    switch (op) {
      case 1: return reference;
      case 2: return 0;
      case 3: return static_cast<uint8_t>(~value);
      case 4: return static_cast<uint8_t>(value + 1);
      case 5: return static_cast<uint8_t>(value - 1);
      case 6: return value == 255 ? 255 : static_cast<uint8_t>(value + 1);
      case 7: return value == 0 ? 0 : static_cast<uint8_t>(value - 1);
      default: return value;
    }
  }
  static float blend_factor(uint32_t factor, bool alpha_channel, const float* src, const float* dst, const float* constant, uint32_t channel) {
    const uint32_t select = factor & 7;
    const bool invert = (factor & 8) != 0, use_alpha = (factor & 16) != 0 || alpha_channel;
    const uint32_t ch = use_alpha ? 3 : channel;
    float f;
    switch (select) {
      case 0: f = src[ch]; break;
      case 1: f = dst[ch]; break;
      case 2: f = constant[ch]; break;
      case 3: f = 0; break;
      case 4: f = channel == 3 ? 1.0f : fminf(src[3], 1.0f - dst[3]); break;
      default: f = 0; break;
    }
    return invert ? 1.0f - f : f;
  }
  // One pixel: the shader once; depth, stencil and colour for each sample of `mask` (sample_z: the depth at each sample, else the centre's).
  bool fragment(const Prim& p, const Rsw& s, uint32_t px, uint32_t py, const float* w, uint32_t mask, const float* sample_z) {
    namespace rs = hardware::mali_utgard::desc::render_state;
    ++fragments;
    PpFragmentInputs in;
    float z, iw;
    if (!interpolate(p, s, w, &in.varyings, &z, &iw)) return pp_.failed = true, false;
    // Depth clipping against the render state's range (words 3 and 4).
    const float near = field(s.w, rs::kViewportNear) / 65535.0f, far = field(s.w, rs::kViewportFar) / 65535.0f;
    if ((!field(s.w, rs::kDepthTestNearClipDisable) && z < near) || (!field(s.w, rs::kDepthTestFarClipDisable) && z > far)) return true;
    if (!uniforms(s, &in.uniforms)) return pp_.failed = true, false;
    in.frag_coord = PpVec4{{px + 0.5f, py + 0.5f, z, iw != 0 ? 1.0f / iw : 0.0f}};
    in.front_facing = p.front;
    in.stack_slots = pp_.stack_slots;
    const std::vector<uint32_t>* code;
    if (!program(field(s.w, rs::kShaderAddress), &code)) return pp_.failed = true, false;
    // The texture coordinates of the neighbours, for the level of detail.
    std::vector<PpVec4> probe[2];
    bool sampling_failed = false;
    for (uint32_t k = 0; k < 2; ++k) {
      float wn[3];
      PpFragmentInputs ni = in;
      if (p.kind == 2 || p.kind == 3) {
        const float nx = px + 0.5f + (k == 0 ? 1.0f : 0.0f), ny = py + 0.5f + (k == 1 ? 1.0f : 0.0f);
        Prim open = p;
        if (!weights(open, nx, ny, wn)) continue;
        float nz, niw;
        if (!interpolate(p, s, wn, &ni.varyings, &nz, &niw)) return pp_.failed = true, false;
      }
      ni.sample = [&probe, k](const PpSampleRequest& r) {
        probe[k].push_back(r.coords);
        return PpVec4{{0, 0, 0, 1}};
      };
      (void)PpShaderModel::run(*code, ni);
    }
    uint32_t call = 0;
    in.sample = [&](const PpSampleRequest& r) {
      Texture t;
      PpVec4 out{{0, 0, 0, 1}};
      if (!texture(s, r.sampler, &t)) {
        sampling_failed = true;
        return out;
      }
      float lambda = 0;
      if (!t.unnorm) {
        float rho = 0;
        for (uint32_t k = 0; k < 2; ++k) {
          if (call >= probe[k].size()) continue;
          const float du = (probe[k][call][0] - r.coords[0]) * t.width, dv = (probe[k][call][1] - r.coords[1]) * t.height;
          rho = fmaxf(rho, sqrtf(du * du + dv * dv));
        }
        lambda = rho > 0 ? log2f(rho) : -100.0f;
        if (r.lod_given) lambda = r.explicit_lod ? r.lod : lambda + r.lod;
      }
      ++call;
      if (!sample(t, r.coords[0], r.coords[1], lambda, &out)) sampling_failed = true;
      return out;
    };
    const PpFragmentResult result = PpShaderModel::run(*code, in);
    if (!result.ok) return fail(std::string("PP shader: ") + result.error), pp_.failed = true, false;
    if (sampling_failed) return pp_.failed = true, false;
    if (result.discarded) return true;
    const uint32_t color_register = field(s.w, rs::kFragColorRegister0);
    PpVec4 color = result.regs[color_register & 0xF];
    auto to_z24 = [](float v) { return static_cast<uint32_t>(lrintf(fminf(fmaxf(v, 0.0f), 1.0f) * 16777215.0f)); };
    uint32_t depth24 = to_z24(z);
    bool shader_depth = false;
    bool shader_stencil = false;
    uint8_t stencil_value = 0;
    if (field(s.w, rs::kShaderWritesDepthStencil)) {
      depth24 = to_z24(color[0]);
      stencil_value = static_cast<uint8_t>(lrintf(color[1]));
      shader_stencil = shader_depth = true;
    } else if (field(s.w, rs::kShaderWritesDepth)) {
      depth24 = to_z24(result.regs[field(s.w, rs::kFragDepthRegister) & 0xF][0]);
      shader_depth = true;
    }
    // Alpha test.
    const float alpha_reference = field(s.w, rs::kAlphaReferenceValue) / 255.0f;
    if (!compare(field(s.w, rs::kAlphaTestFunc), color[3], alpha_reference)) return true;
    // The samples written: the covered ones within the sample mask, then alpha to coverage keeps the first round(alpha x 4) of them.
    mask &= field(s.w, rs::kSampleMask);
    if (field(s.w, rs::kAlphaToCoverage)) {
      const uint32_t keep = static_cast<uint32_t>(lrintf(fminf(fmaxf(color[3], 0.0f), 1.0f) * 4.0f));
      uint32_t kept = 0, taken = 0;
      for (uint32_t sm = 0; sm < 4; ++sm)
        if ((mask >> sm & 1u) && taken < keep) kept |= 1u << sm, ++taken;
      mask = kept;
    }
    if (field(s.w, rs::kAlphaToOne)) color[3] = 1.0f;
    for (uint32_t sm = 0; sm < 4; ++sm) {
      if (!(mask >> sm & 1u)) continue;
      const uint32_t d = shader_depth || !sample_z ? depth24 : to_z24(sample_z[sm]);
      if (!sample_ops(s, p, px, py, sm, color, d, shader_stencil, stencil_value)) return false;
    }
    return true;
  }
  bool sample_ops(const Rsw& s, const Prim& p, uint32_t px, uint32_t py, uint32_t sm, const PpVec4& color, uint32_t depth24, bool shader_stencil,
                  uint8_t stencil_value) {
    namespace rs = hardware::mali_utgard::desc::render_state;
    const uint32_t i = (py % 16) * 16 + (px % 16);
    uint8_t* stencil_at = &pp_.tile.stencil[sm][i];
    uint32_t* depth_at = &pp_.tile.depth[sm][i];
    float* color_at = pp_.tile.color[sm][i];
    // Stencil and depth.
    const uint32_t face = p.front ? s.w[5] : s.w[6];
    const uint32_t write_mask = p.front ? field(s.w, rs::kStencilWriteMaskFront) : field(s.w, rs::kStencilWriteMaskBack);
    const uint8_t reference = static_cast<uint8_t>(face >> 16), mask = static_cast<uint8_t>(face >> 24);
    const uint8_t old = *stencil_at;
    const bool stencil_pass = compare(face & 7, static_cast<float>(reference & mask), static_cast<float>(old & mask));
    const bool depth_pass = compare(field(s.w, rs::kDepthCompareFunc), static_cast<float>(depth24), static_cast<float>(*depth_at));
    const uint32_t op = !stencil_pass ? (face >> 3 & 7) : !depth_pass ? (face >> 6 & 7) : (face >> 9 & 7);
    const uint8_t replaced = shader_stencil ? stencil_value : reference;
    const uint8_t updated = stencil_op(op, old, replaced);
    *stencil_at = static_cast<uint8_t>((old & ~write_mask) | (updated & write_mask));
    if (!stencil_pass || !depth_pass) return true;
    if (field(s.w, rs::kDepthTest)) *depth_at = depth24;
    // Blending and the colour mask (word 2).
    const uint32_t func_rgb = field(s.w, rs::kBlendFuncRgb), func_a = field(s.w, rs::kBlendFuncA);
    if (func_rgb == 3 || func_a == 3) return fail("logic ops not modelled"), pp_.failed = true, false;
    const float constant[4] = {field(s.w, rs::kBlendColorR) / 255.0f, field(s.w, rs::kBlendColorG) / 255.0f, field(s.w, rs::kBlendColorB) / 255.0f,
                               field(s.w, rs::kBlendColorA) / 255.0f};
    float src[4], dst[4];
    for (uint32_t c = 0; c < 4; ++c) src[c] = fminf(fmaxf(color[c], 0.0f), 1.0f), dst[c] = color_at[c];
    const uint32_t mask_bits = field(s.w, rs::kColorMask);
    for (uint32_t c = 0; c < 4; ++c) {
      const bool alpha = c == 3;
      const uint32_t func = alpha ? func_a : func_rgb;
      const uint32_t sf = alpha ? field(s.w, rs::kBlendFactorSrcA) | 16u : field(s.w, rs::kBlendFactorSrcRgb);
      const uint32_t df = alpha ? field(s.w, rs::kBlendFactorDstA) | 16u : field(s.w, rs::kBlendFactorDstRgb);
      const float a = src[c] * blend_factor(sf, alpha, src, dst, constant, c), b = dst[c] * blend_factor(df, alpha, src, dst, constant, c);
      float v;
      switch (func) {
        case 0: v = a - b; break;
        case 1: v = b - a; break;
        case 2: v = a + b; break;
        case 4: v = fminf(a + b, dst[c]); break;
        case 5: v = fmaxf(a + b, dst[c]); break;
        default: return fail("blend function " + std::to_string(func)), pp_.failed = true, false;
      }
      v = fminf(fmaxf(v, 0.0f), 1.0f);
      if (mask_bits >> c & 1u) color_at[c] = roundf(v * 255.0f) / 255.0f;
    }
    return true;
  }
  // Weights at a point that may lie outside the primitive (for the neighbours of the level of detail).
  bool weights(const Prim& p, float x, float y, float* w) const {
    if (p.kind == 3) {
      w[0] = (x - p.v[1].x) / (p.v[0].x - p.v[1].x);
      w[2] = (y - p.v[1].y) / (p.v[2].y - p.v[1].y);
      w[1] = 1 - w[0] - w[2];
      return true;
    }
    const float area = edge(p.v[0], p.v[1], p.v[2].x, p.v[2].y);
    if (area == 0) return false;
    w[0] = edge(p.v[1], p.v[2], x, y) / area, w[1] = edge(p.v[2], p.v[0], x, y) / area, w[2] = edge(p.v[0], p.v[1], x, y) / area;
    return true;
  }

  // --- write-back (11.9)
  bool write_back(uint32_t tx, uint32_t ty) {
    for (uint32_t u = 0; u < 3; ++u) {
      const uint32_t* wb = &pp_.wb[u * 12];
      if (wb[0] == 0) continue;
      const bool depth = wb[0] == 1;
      const uint32_t format = wb[2], layout = wb[4], pitch = wb[5];
      const bool swap = (wb[6] >> 2 & 1u) != 0;
      if (wb[3] != 0) return fail("downsampling not modelled"), pp_.failed = true, false;
      const uint32_t mrt = wb[7] & 0xF, mrt_pitch = wb[8];
      if (wb[7] > 0xF) return fail("MRT bits beyond four samples"), pp_.failed = true, false;
      if (mrt) ++mrt_write_backs;
      if (depth ? format != 0x0F : format != 0x03) return fail("write-back format " + hex(format) + " not modelled"), pp_.failed = true, false;
      if (layout != 0 && layout != 2) return fail("write-back layout " + hex(layout)), pp_.failed = true, false;
      for (uint32_t sm = 0; sm < 4; ++sm) {
        if (mrt ? !(mrt >> sm & 1u) : sm != 0) continue;
        const uint32_t base = wb[1] + (mrt ? sm * mrt_pitch : 0);
        for (uint32_t y = 0; y < 16; ++y)
          for (uint32_t x = 0; x < 16; ++x) {
            const uint32_t fx = tx * 16 + x, fy = ty * 16 + y;
            if (fx >= pp_.width || fy >= pp_.height) continue;
            const uint32_t i = y * 16 + x;
            uint32_t word;
            if (depth) {
              word = (pp_.tile.depth[sm][i] & 0xFFFFFF) | uint32_t{pp_.tile.stencil[sm][i]} << 24;
            } else {
              uint32_t c[4];
              for (uint32_t k = 0; k < 4; ++k) c[k] = static_cast<uint32_t>(lrintf(pp_.tile.color[sm][i][k] * 255.0f));
              word = swap ? (c[0] | c[1] << 8 | c[2] << 16 | c[3] << 24) : (c[2] | c[1] << 8 | c[0] << 16 | c[3] << 24);
            }
            const uint32_t offset = layout == 0 ? fy * pitch * 8 + fx * 4 : (ty * pitch + tx) * 256 * 4 + interleave(x, y) * 4;
            if (!write32(pp_.dte, base + offset, word)) return pp_.failed = true, false;
          }
      }
    }
    return true;
  }

  DmaArena& arena_;
  Gp gp_;
  Pp pp_;
  std::map<uint32_t, std::vector<Prim>> blocks_;   // PLB block VA -> its primitives (the model's own list format)
  bool zero_area_seen_ = false;
};

}  // namespace drivertest
