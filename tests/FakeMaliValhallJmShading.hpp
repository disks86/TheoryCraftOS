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

// Host tests only: the shading part of the Valhall job-manager GPU model (FakeMaliValhallJmGpu.hpp). It runs the compiled Valhall programs that
// malloc vertex jobs and fragment jobs name, one thread at a time, through the MaliIsa unit's instruction model (FakeMaliIsaValhallCore.hpp), and
// rasterizes the triangles, so that a test can check drawn pixels. Written from docs/Hardware/Arm/MaliValhallJm.md (11.3 to 11.8) and its
// Descriptors companion, with the MaliIsa back end's interface conventions (MaliIsaValhallBackend.hpp), not from the driver.
//
// Malloc vertex job (11.5): the position and varying Shader Environments (FAU words from the FAU pointer, FAU count 64-bit slots; the resource
// table of the environment) and their Shader Programs (type Shader, stage vertex; the code from Binary up to the first instruction whose flow is
// .end). For every vertex of every instance: the vertex ID is the index (u8/u16/u32 from Indices, primitive restart honoured) plus Base vertex
// offset, or Base vertex offset + n without indices; the instance ID counts from 0. Each LD_ATTR of the program reads its Attribute descriptor
// of resource table 1: type Attribute, Table naming the Buffer descriptors (type Buffer), the element (1D: the vertex ID; POT divisor: Instance
// offset + (instance >> R); NPOT divisor: Instance offset + ((instance + E) x (D + 2^31)) >> (32 + R)) at Address + Offset + element x Stride, as
// R32F, RG32F, RGB32F or RGBA32F (missing components 0, 0, 1), past the buffer's Size a violation that reads 0. A Null descriptor reads 0, 0, 0,
// 1. The position is the 16-byte store at the vertex's position FIFO entry (framebuffer x, y, depth and 1/w: the driver appends the viewport
// transform); the varying record (Allocation's attribute stride bytes) is what the varying program stores to the varying buffer.
// Primitives: Triangles, Triangle strip (odd triangles with their first two vertices swapped) and Triangle fan are assembled and kept in the
// Tiler Context the job names, with the scissor, the Draw record and the depth-cull flags; Points, lines, adjacency, polygons and quads are counted
// in `unrasterized` and not drawn. A triangle with a vertex at 1/w <= 0 (behind the eye; the model does not clip) is counted in `unclipped`.
// Facing: signed area A = sum(x_i y_(i+1) - x_(i+1) y_i) / 2 in framebuffer coordinates (+y down); "Front face CCW" makes A < 0 (counter-clockwise
// as seen) the front face, else A > 0. Cull front / back and zero-area triangles are dropped.
//
// Fragment job: the triangles binned into its Tiler Context (in submission order). A tile is dirty when a triangle's bounding box, inside its
// scissor and the job's pixels, reaches it. Then the frame shaders that are compiled programs (a test program, kFakeProgramMagic, is run by the GPU
// model): pre-frame 0 and 1 in mode Always or Early ZS always on every tile of the job, in mode Intersect on dirty tiles; every such pixel runs
// the program and its blend (a frame shader without Clean Fragment Write makes the tiles it runs on dirty). Then each triangle: pixel centres
// (x + 0.5, y + 0.5) inside the triangle (edge functions, a centre on an edge counted for top and left edges only), inside the scissor and the job.
// Depth z = sum(b_i z_i) (screen-space barycentrics); with Low / High Depth Cull a z below 0 / above 1 is dropped, then z is clamped to the Draw
// record's Minimum and Maximum Z. Varyings are interpolated perspective-correct with the 1/w of the vertices (every 32-bit word as a float; flat
// varyings are not modelled); frag_w (gl_FragCoord.w) = sum(b_i / w_i). The fragment program runs with the pixel position, the facing, coverage
// 1, the FAU words and the textures of its environment. A discard ends the fragment. The Depth/stencil descriptor: with a depth buffer, Depth
// function (Func, Never .. Always) compares the fragment's depth with the stored one, the depth is the shader's (ZS_EMIT) when Depth source is
// Shader, and Depth write enable stores it; the stencil test is not modelled (counted as unmodelled when enabled). Then for each BLEND of the
// program: Blend descriptor <n> of the Draw record (Enable; Mode Off writes nothing, Opaque the colour, Fixed-Function A + B x C per channel with
// the RGB function for R, G, B and the Alpha function for A, Color Mask; Mode Shader is unmodelled), into the target its RT field names, when the
// Draw record's render-target mask has that bit. Colours are clamped to [0, 1] and stored as UNORM8 (x 255, rounded half up).
//
// Textures (TEX_SINGLE, sampler n of table 3 and texture n of table 4 of the environment): a Texture of format RGBA8_UNORM in component order
// RGBA or BGRA with one Generic plane (RAW32 clumps, linear or 16x16 U-interleaved), its Swizzle applied; the Sampler's wrap modes S and T,
// Normalized Coordinates, and nearest filtering when both "Minify nearest" and "Magnify nearest" are set, bilinear when neither (one level, no
// LOD); Clamp to Border uses the Border Color. Anything else is a violation and samples 0.
//
// Model assumptions beyond the document: the program extent, the instance ID and divisor arithmetic, the winding convention, the tie-break of
// pixel centres on edges (11.8's Tie-Break Rule is not modelled), UNORM8 rounding, and that a fragment job consumes the triangles of its Tiler
// Context. A program the instruction model cannot run fails the job with DATA_INVALID_FAULT (0x58) and a violation naming the instruction.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>
#include "FakeMaliIsaValhallCore.hpp"
#include "FakeMaliValhallJmGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaVarying.hpp"

namespace drivertest {

class FakeMaliValhallJmShading final : public IFakeMaliValhallJmShading {
 public:
  static constexpr uint32_t kDataInvalid = 0x58;
  static constexpr uint32_t kMaxProgramWords = 4096;

  FakeMaliValhallJmShading(FakeMaliValhallJmGpu& gpu, uint8_t arch) : gpu_(gpu), arch_(arch), codec_(hardware::mali_isa::table::kValhallTables) {
    gpu_.shading = this;
  }
  ~FakeMaliValhallJmShading() override {
    if (gpu_.shading == this) gpu_.shading = nullptr;
  }
  FakeMaliValhallJmShading(const FakeMaliValhallJmShading&) = delete;
  FakeMaliValhallJmShading& operator=(const FakeMaliValhallJmShading&) = delete;

  struct Stats {
    uint64_t vertices = 0;          // position programs run
    uint64_t varying_runs = 0;      // varying programs run
    uint64_t triangles = 0;         // triangles binned
    uint64_t culled = 0;            // dropped by facing or zero area
    uint64_t unrasterized = 0;      // points, lines and the other primitive kinds not drawn
    uint64_t unclipped = 0;         // triangles with a vertex behind the eye
    uint64_t fragments = 0;         // fragment programs run for triangles
    uint64_t discarded = 0;
    uint64_t depth_failed = 0;
    uint64_t frame_shader_pixels = 0;
    uint64_t blends = 0;            // colours written into tile buffers
  };
  Stats stats() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return stats_;
  }
  std::string last_error() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return error_;
  }

  // ---- IFakeMaliValhallJmShading

  uint32_t vertex_job(uint32_t as, uint64_t job, const uint8_t (&rec)[384], uint32_t* code, uint64_t* fault_at) override {
    (void)job;
    Access m{gpu_, as, code, fault_at};
    const uint8_t* prim = rec + 32;
    const uint32_t draw_mode = static_cast<uint32_t>(field(prim, 0, 8));
    const uint32_t index_type = static_cast<uint32_t>(field(prim, 8, 3));
    const bool restart = field(prim, 19, 1) != 0;
    const bool secondary = field(prim, 18, 1) != 0;
    const int32_t base_vertex = static_cast<int32_t>(static_cast<uint32_t>(field(prim, 32, 32)));
    const uint32_t instance_offset = static_cast<uint32_t>(field(prim, 64, 32));
    const uint32_t count = static_cast<uint32_t>(field(prim, 96, 32));
    const uint32_t instances = static_cast<uint32_t>(field(rec + 48, 0, 32));
    const uint32_t varying_bytes = static_cast<uint32_t>(field(rec + 52, 16, 16));
    const uint64_t tiler = field(rec + 56, 0, 64);
    const uint64_t indices = field(rec + 120, 0, 64);
    Triangle shape{};
    for (uint32_t i = 0; i < 4; ++i) shape.scissor[i] = static_cast<uint32_t>(field(rec + 104, 16 * i, 16));
    memcpy(shape.draw, rec + 128, 128);
    shape.low_cull = field(prim, 16, 1) != 0;
    shape.high_cull = field(prim, 17, 1) != 0;
    const bool triangles = draw_mode == 8 || draw_mode == 10 || draw_mode == 12;
    if (!triangles) {
      std::lock_guard<std::mutex> guard(mutex_);
      stats_.unrasterized += count * uint64_t{instances};
      return 0;
    }
    // The programs and their FAU words.
    Program position, varying;
    uint32_t result = load_environment(m, rec + 256, 3, position);
    if (result != 0) return result;
    if (secondary) {
      result = load_environment(m, rec + 320, 3, varying);
      if (result != 0) return result;
    }
    // Index list (restart splits it).
    static constexpr uint32_t kIndexBytes[4] = {0, 1, 2, 4};
    const uint32_t index_bytes = index_type < 4 ? kIndexBytes[index_type] : 0;
    const uint32_t restart_value = index_bytes == 1 ? 0xFFu : index_bytes == 2 ? 0xFFFFu : 0xFFFFFFFFu;
    std::vector<int64_t> ids(count);   // -1: a restart
    for (uint32_t n = 0; n < count; ++n) {
      if (index_bytes == 0) {
        ids[n] = int64_t{base_vertex} + n;
        continue;
      }
      uint32_t value = 0;
      const uint64_t va = indices + uint64_t{n} * index_bytes;
      uint32_t word = 0;
      if (!m.read32(va & ~uint64_t{3}, &word)) return kShadingMemoryFault;
      value = (word >> (8 * (va & 3))) & (index_bytes == 4 ? 0xFFFFFFFFu : (1u << (8 * index_bytes)) - 1);
      ids[n] = restart && value == restart_value ? -1 : int64_t{value} + base_vertex;
    }
    std::vector<Triangle> made;
    for (uint32_t instance = 0; instance < instances; ++instance) {
      std::map<int64_t, Vertex> shaded;
      auto shade = [&](int64_t id, Vertex** out) -> uint32_t {
        auto found = shaded.find(id);
        if (found != shaded.end()) { *out = &found->second; return 0; }
        Vertex v;
        const uint32_t r = shade_vertex(m, position, secondary ? &varying : nullptr, static_cast<uint32_t>(id), instance, instance_offset,
                                        static_cast<uint32_t>(shaded.size() % 64), varying_bytes, v);
        if (r != 0) return r;
        *out = &shaded.emplace(id, std::move(v)).first->second;
        return 0;
      };
      // Primitive assembly over each run between restarts.
      size_t start = 0;
      while (start < ids.size()) {
        size_t end = start;
        while (end < ids.size() && ids[end] >= 0) ++end;
        const size_t n = end - start;
        // The vertex positions of each triangle in the run: lists in threes, strips with every odd triangle's first two swapped, fans around
        // the first vertex.
        std::vector<std::array<size_t, 3>> corners;
        if (draw_mode == 8) {
          for (size_t k = 0; k + 2 < n; k += 3) corners.push_back({k, k + 1, k + 2});
        } else if (draw_mode == 10) {
          for (size_t k = 0; k + 2 < n; ++k) corners.push_back((k & 1) ? std::array<size_t, 3>{k + 1, k, k + 2} : std::array<size_t, 3>{k, k + 1, k + 2});
        } else {
          for (size_t k = 1; k + 1 < n; ++k) corners.push_back({0, k, k + 1});
        }
        for (const std::array<size_t, 3>& at : corners) {
          Triangle t = shape;
          for (uint32_t j = 0; j < 3; ++j) {
            Vertex* v = nullptr;
            const uint32_t r = shade(ids[start + at[j]], &v);
            if (r != 0) return r;
            t.v[j] = *v;
          }
          if (accept(t)) made.push_back(std::move(t));
        }
        start = end + 1;
      }
    }
    std::lock_guard<std::mutex> guard(mutex_);
    stats_.triangles += made.size();
    std::vector<Triangle>& bin = bins_[tiler];
    for (Triangle& t : made) bin.push_back(std::move(t));
    return 0;
  }

  uint32_t fragment_job(uint32_t as, uint64_t tiler, MaliValhallJmTileBuffers& buffers, uint32_t* code, uint64_t* fault_at) override {
    Access m{gpu_, as, code, fault_at};
    std::vector<Triangle> triangles;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (tiler != 0) {
        auto found = bins_.find(tiler);
        if (found != bins_.end()) {
          triangles = std::move(found->second);
          bins_.erase(found);
        }
      }
    }
    // Binning: the tiles each triangle's bounding box reaches.
    const uint32_t tile = buffers.tile_size, tiles_x = buffers.tiles_x();
    for (const Triangle& t : triangles) {
      uint32_t box[4];
      if (!bounds(t, buffers, box)) continue;
      for (uint32_t ty = box[1] / tile; ty <= box[3] / tile; ++ty)
        for (uint32_t tx = box[0] / tile; tx <= box[2] / tile; ++tx) (*buffers.dirty)[uint64_t{ty} * tiles_x + tx] = 1;
    }
    // Pre-frame shaders.
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t r = frame_shader(m, buffers, i, buffers.pre_frame[i]);
      if (r != 0) return r;
    }
    for (const Triangle& t : triangles) {
      const uint32_t r = rasterize(m, buffers, t);
      if (r != 0) return r;
    }
    return frame_shader(m, buffers, 2, buffers.post_frame);
  }

 private:
  struct Access {
    FakeMaliValhallJmGpu& gpu;
    uint32_t as;
    uint32_t* code;
    uint64_t* fault_at;
    bool read32(uint64_t va, uint32_t* value) {
      if (gpu.gpu_read32(as, va, value, code)) return true;
      *fault_at = va;
      return false;
    }
    bool read(uint64_t va, uint8_t* out, uint32_t bytes) {
      for (uint32_t i = 0; i < bytes; i += 4) {
        uint32_t word = 0;
        if (!read32(va + i, &word)) return false;
        for (uint32_t k = 0; k < 4 && i + k < bytes; ++k) out[i + k] = static_cast<uint8_t>(word >> (8 * k));
      }
      return true;
    }
  };
  struct Program {
    std::vector<uint64_t> words;
    std::vector<uint32_t> uniforms;
    uint64_t resources = 0;
    bool fake = false;   // a test program of the GPU model (kFakeProgramMagic)
  };
  struct Vertex {
    float x = 0, y = 0, z = 0, w = 0;   // framebuffer x, y, depth, 1/w
    std::vector<uint8_t> varyings;
  };
  struct Triangle {
    Vertex v[3];
    uint32_t scissor[4];
    uint8_t draw[128];
    bool low_cull, high_cull, back_facing;
    float area;   // signed, framebuffer coordinates
  };

  static uint64_t field(const uint8_t* bytes, uint32_t bit, uint32_t width) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < width; ++i) value |= uint64_t((bytes[(bit + i) / 8] >> ((bit + i) % 8)) & 1) << i;
    return value;
  }
  static float as_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
  }
  static uint32_t as_bits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
  }
  uint32_t fail(const std::string& what) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      error_ = what;
    }
    gpu_.report_violation("shading: " + what);
    return kDataInvalid;
  }
  void count(uint64_t Stats::*member, uint64_t n = 1) {
    std::lock_guard<std::mutex> guard(mutex_);
    stats_.*member += n;
  }

  // The words of a program, up to its first instruction with the .end flow.
  bool ends_here(uint64_t word) {
    DmaArena arena(1u << 20);
    char text[256];
    hardware::mali_isa::TextWriter out(::ArrayView<char>(text, sizeof(text)));
    if (!hardware::mali_isa::valhall::disassemble_program(codec_, arch_, arena, ::ArrayView<const uint64_t>(&word, 1), out)) return true;
    std::string line(out.text().data(), out.text().size());
    const size_t newline = line.find('\n');
    if (newline != std::string::npos) line.resize(newline);
    const size_t space = line.find(' ', 2);
    const std::string head = line.substr(0, space);
    size_t dot = head.find('.');
    while (dot != std::string::npos) {
      const size_t next = head.find('.', dot + 1);
      if (head.substr(dot + 1, next == std::string::npos ? std::string::npos : next - dot - 1) == "end") return true;
      dot = next;
    }
    return false;
  }
  // A Shader Environment of `stage`: its program's code, its FAU words and its resource table.
  uint32_t load_environment(Access& m, const uint8_t* env, uint32_t stage, Program& out) {
    out.resources = field(env, 256, 64);
    const uint64_t shader = field(env, 320, 64);
    const uint32_t fau_count = static_cast<uint32_t>(field(env, 32, 8));
    const uint64_t fau = field(env, 448, 64);
    uint8_t program[32] = {};
    if (shader == 0) return fail("Shader Environment without a Shader Program");
    if (!m.read(shader, program, 32)) return kShadingMemoryFault;
    if (field(program, 0, 4) != 8 || field(program, 4, 4) != stage) return fail("Shader Program of another type or stage");
    const uint64_t binary = field(program, 64, 64);
    if (binary == 0 || (binary & 7) != 0) return fail("Shader Program binary 0 or not 8-byte aligned");
    out.uniforms.assign(2u * fau_count, 0);
    for (uint32_t i = 0; i < 2u * fau_count; ++i)
      if (!m.read32(fau + 4ull * i, &out.uniforms[i])) return kShadingMemoryFault;
    uint32_t first = 0;
    if (!m.read32(binary, &first)) return kShadingMemoryFault;
    if (first == FakeMaliValhallJmGpu::kFakeProgramMagic) {
      out.fake = true;
      return 0;
    }
    for (uint32_t i = 0; i < kMaxProgramWords; ++i) {
      uint32_t lo = 0, hi = 0;
      if (!m.read32(binary + 8ull * i, &lo) || !m.read32(binary + 8ull * i + 4, &hi)) return kShadingMemoryFault;
      const uint64_t word = uint64_t{hi} << 32 | lo;
      out.words.push_back(word);
      if (ends_here(word)) return 0;
    }
    return fail("program without an instruction that ends it");
  }

  // ---- Vertices

  uint32_t attribute(Access& m, uint64_t resources, uint32_t index, uint32_t vertex_id, uint32_t instance, uint32_t instance_offset,
                     std::vector<uint32_t>& out) {
    out.assign({0, 0, 0, as_bits(1.0f)});
    uint8_t d[32] = {};
    const uint32_t r = descriptor(m, resources, 1, index, d);
    if (r != 0) return r;
    if (field(d, 0, 4) == 0) return 0;   // a Null descriptor: (0, 0, 0, 1)
    if (field(d, 0, 4) != 5) return fail("vertex attribute descriptor of another type");
    const uint32_t type = static_cast<uint32_t>(field(d, 4, 4));
    const uint32_t word = static_cast<uint32_t>(field(d, 10, 22));
    const uint32_t table = static_cast<uint32_t>(field(d, 32, 6));
    const uint32_t divisor_r = static_cast<uint32_t>(field(d, 56, 5)), divisor_e = static_cast<uint32_t>(field(d, 61, 1));
    const int64_t offset = field(d, 8, 1) ? static_cast<int32_t>(static_cast<uint32_t>(field(d, 64, 32))) : 0;
    const uint32_t buffer_index = static_cast<uint32_t>(field(d, 96, 32));
    const uint64_t stride = field(d, 128, 32);
    const uint64_t divisor_d = field(d, 160, 32);
    uint64_t element = 0;
    if (type == 1) element = vertex_id;
    else if (type == 2) element = uint64_t{instance_offset} + (instance >> divisor_r);
    else if (type == 3) element = uint64_t{instance_offset} + (((uint64_t{instance} + divisor_e) * (divisor_d + (1ull << 31))) >> (32 + divisor_r));
    else return fail("vertex attribute of an attribute type the model does not run");
    uint32_t components = 0;
    switch ((word >> 12) & 0xFF) {
      case 167: components = 1; break;
      case 175: components = 2; break;
      case 183: components = 3; break;
      case 191: components = 4; break;
      default: return fail("vertex attribute format other than R32F..RGBA32F");
    }
    uint8_t b[32] = {};
    const uint32_t rb = descriptor(m, resources, table, buffer_index, b);
    if (rb != 0) return rb;
    if (field(b, 0, 4) != 9) return fail("attribute buffer that is not a Buffer descriptor");
    const uint64_t size = field(b, 32, 32), address = field(b, 64, 64);
    const int64_t at = offset + static_cast<int64_t>(element * stride);
    if (at < 0 || uint64_t(at) + 4ull * components > size) {
      gpu_.report_violation("shading: vertex attribute read past its buffer");
      for (uint32_t c = 0; c < components; ++c) out[c] = 0;
      return 0;
    }
    for (uint32_t c = 0; c < components; ++c)
      if (!m.read32(address + uint64_t(at) + 4 * c, &out[c])) return kShadingMemoryFault;
    return 0;
  }
  // Descriptor `index` (32 bytes) of resource table entry `table`.
  uint32_t descriptor(Access& m, uint64_t resources, uint32_t table, uint32_t index, uint8_t (&out)[32]) {
    const uint64_t base = resources & ~uint64_t{63};
    const uint32_t entries = static_cast<uint32_t>(resources & 63);
    if (base == 0 || table >= entries) return fail("resource table without the entry a program reads");
    uint8_t entry[16] = {};
    if (!m.read(base + 16ull * table, entry, 16)) return kShadingMemoryFault;
    const uint64_t address = field(entry, 0, 56), size = field(entry, 64, 64);
    if (field(entry, 56, 1) != 1 || address == 0 || (uint64_t{index} + 1) * 32 > size) return fail("resource entry without the descriptor a program reads");
    if (!m.read(address + 32ull * index, out, 32)) return kShadingMemoryFault;
    return 0;
  }
  uint32_t shade_vertex(Access& m, const Program& position, const Program* varying, uint32_t vertex_id, uint32_t instance, uint32_t instance_offset,
                        uint32_t vindex, uint32_t varying_bytes, Vertex& out) {
    if (position.fake || (varying && varying->fake)) return fail("a test program in a malloc vertex job");
    maliisatest::ValhallCore core(codec_, arch_);
    std::vector<std::vector<uint32_t>> attributes;
    const uint32_t read = read_attributes(m, position.resources, vertex_id, instance, instance_offset, attributes);
    if (read != 0) return read;
    core.uniforms = position.uniforms;
    core.attributes = attributes;
    core.preload_vertex(vertex_id, instance, vindex);
    if (!core.run(position.words.data(), position.words.size())) return fail("position program: " + core.error);
    const uint32_t key = hardware::mali_isa::varying::kPositionFifoIndex;
    const uint32_t at = vindex * maliisatest::ValhallCore::kStride;
    if (!core.has_store(key, at)) return fail("position program stored no position");
    out.x = as_float(core.stored(key, at));
    out.y = as_float(core.stored(key, at + 4));
    out.z = as_float(core.stored(key, at + 8));
    out.w = as_float(core.stored(key, at + 12));
    count(&Stats::vertices);
    out.varyings.assign(varying_bytes, 0);
    if (!varying) return 0;
    maliisatest::ValhallCore second(codec_, arch_);
    std::vector<std::vector<uint32_t>> second_attributes;
    const uint32_t read2 = read_attributes(m, varying->resources, vertex_id, instance, instance_offset, second_attributes);
    if (read2 != 0) return read2;
    second.uniforms = varying->uniforms;
    second.attributes = second_attributes;
    second.preload_vertex(vertex_id, instance, vindex);
    if (!second.run(varying->words.data(), varying->words.size())) return fail("varying program: " + second.error);
    const uint32_t vkey = hardware::mali_isa::varying::varying_buffer_index(arch_) + maliisatest::ValhallCore::kEStream;
    auto found = second.buffers.find(vkey);
    if (found != second.buffers.end())
      for (uint32_t b = 0; b < varying_bytes && at + b < found->second.size(); ++b) out.varyings[b] = found->second[at + b];
    count(&Stats::varying_runs);
    return 0;
  }
  uint32_t read_attributes(Access& m, uint64_t resources, uint32_t vertex_id, uint32_t instance, uint32_t instance_offset,
                           std::vector<std::vector<uint32_t>>& out) {
    // Every descriptor of table 1 (the attributes the program may load).
    const uint64_t base = resources & ~uint64_t{63};
    const uint32_t entries = static_cast<uint32_t>(resources & 63);
    if (base == 0 || entries <= 1) return 0;
    uint8_t entry[16] = {};
    if (!m.read(base + 16, entry, 16)) return kShadingMemoryFault;
    const uint64_t size = field(entry, 64, 64);
    const uint32_t n = static_cast<uint32_t>(size / 32 > 64 ? 64 : size / 32);
    out.resize(n);
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t r = attribute(m, resources, i, vertex_id, instance, instance_offset, out[i]);
      if (r != 0) return r;
    }
    return 0;
  }
  // Facing and culling; false: the triangle is dropped.
  bool accept(Triangle& t) {
    for (const Vertex& v : t.v)
      if (!(v.w > 0.0f)) { count(&Stats::unclipped); return false; }
    float area = 0;
    for (uint32_t i = 0; i < 3; ++i) {
      const Vertex& a = t.v[i];
      const Vertex& b = t.v[(i + 1) % 3];
      area += a.x * b.y - b.x * a.y;
    }
    t.area = area / 2;
    const bool ccw_front = field(t.draw, 16, 1) != 0, cull_front = field(t.draw, 17, 1) != 0, cull_back = field(t.draw, 18, 1) != 0;
    const bool front = ccw_front ? t.area < 0 : t.area > 0;
    t.back_facing = !front;
    if (t.area == 0 || (front && cull_front) || (!front && cull_back)) { count(&Stats::culled); return false; }
    return true;
  }
  // The triangle's pixels inside its scissor and the job; false when none.
  static bool bounds(const Triangle& t, const MaliValhallJmTileBuffers& b, uint32_t (&box)[4]) {
    float lo_x = t.v[0].x, hi_x = t.v[0].x, lo_y = t.v[0].y, hi_y = t.v[0].y;
    for (const Vertex& v : t.v) {
      lo_x = fminf(lo_x, v.x), hi_x = fmaxf(hi_x, v.x), lo_y = fminf(lo_y, v.y), hi_y = fmaxf(hi_y, v.y);
    }
    const int64_t x0 = std::max<int64_t>({static_cast<int64_t>(floorf(lo_x)), t.scissor[0], b.min_x});
    const int64_t y0 = std::max<int64_t>({static_cast<int64_t>(floorf(lo_y)), t.scissor[1], b.min_y});
    const int64_t x1 = std::min<int64_t>({static_cast<int64_t>(ceilf(hi_x)), t.scissor[2], b.max_x});
    const int64_t y1 = std::min<int64_t>({static_cast<int64_t>(ceilf(hi_y)), t.scissor[3], b.max_y});
    if (x0 > x1 || y0 > y1) return false;
    box[0] = static_cast<uint32_t>(x0), box[1] = static_cast<uint32_t>(y0), box[2] = static_cast<uint32_t>(x1), box[3] = static_cast<uint32_t>(y1);
    return true;
  }

  // ---- Fragments

  static float edge(const Vertex& a, const Vertex& b, float px, float py) { return (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x); }
  // A centre exactly on an edge belongs to the triangle for a top edge (horizontal, interior below) or a left edge; `sign` orients the edge so
  // that the interior is positive.
  static bool top_left(const Vertex& a, const Vertex& b, float sign) {
    const float dx = (b.x - a.x) * sign, dy = (b.y - a.y) * sign;
    return (dy == 0 && dx < 0) || dy > 0;
  }
  uint32_t rasterize(Access& m, MaliValhallJmTileBuffers& buffers, const Triangle& t) {
    uint32_t box[4];
    if (!bounds(t, buffers, box)) return 0;
    Program fragment;
    const uint32_t loaded = load_environment(m, t.draw + 64, 2, fragment);
    if (loaded != 0) return loaded;
    if (fragment.fake) return fail("a test program as a triangle's fragment program");
    const float sign = t.area > 0 ? 1.0f : -1.0f;
    const float area2 = 2 * t.area * sign;
    const float min_z = as_float(static_cast<uint32_t>(field(t.draw, 192, 32))), max_z = as_float(static_cast<uint32_t>(field(t.draw, 224, 32)));
    const size_t record = t.v[0].varyings.size();
    for (uint32_t y = box[1]; y <= box[3]; ++y)
      for (uint32_t x = box[0]; x <= box[2]; ++x) {
        const float px = x + 0.5f, py = y + 0.5f;
        float e[3];
        bool inside = true;
        for (uint32_t i = 0; i < 3; ++i) {
          const Vertex& a = t.v[(i + 1) % 3];
          const Vertex& b = t.v[(i + 2) % 3];
          e[i] = edge(a, b, px, py) * sign;
          inside &= e[i] > 0 || (e[i] == 0 && top_left(a, b, sign));
        }
        if (!inside) continue;
        const float b0 = e[0] / area2, b1 = e[1] / area2, b2 = e[2] / area2;
        float z = b0 * t.v[0].z + b1 * t.v[1].z + b2 * t.v[2].z;
        if ((t.low_cull && z < 0.0f) || (t.high_cull && z > 1.0f)) continue;
        z = fminf(fmaxf(z, min_z), max_z);
        const float wq = b0 * t.v[0].w + b1 * t.v[1].w + b2 * t.v[2].w;
        const float l[3] = {b0 * t.v[0].w / wq, b1 * t.v[1].w / wq, b2 * t.v[2].w / wq};
        std::vector<uint8_t> varyings(record, 0);
        for (size_t k = 0; k + 4 <= record; k += 4) {
          float f = 0;
          for (uint32_t i = 0; i < 3; ++i) {
            uint32_t bits;
            memcpy(&bits, t.v[i].varyings.data() + k, 4);
            f += l[i] * as_float(bits);
          }
          const uint32_t bits = as_bits(f);
          memcpy(varyings.data() + k, &bits, 4);
        }
        count(&Stats::fragments);
        const uint32_t r = shade_pixel(m, buffers, fragment, t.draw, x, y, t.back_facing, z, wq, std::move(varyings), true);
        if (r != 0) return r;
      }
    return 0;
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
  static float operand_a(uint32_t a, float src, float dst) { return a == 2 ? src : a == 3 ? dst : 0.0f; }
  static float operand_b(uint32_t b, float src, float dst) { return b == 0 ? src - dst : b == 1 ? src + dst : b == 2 ? src : dst; }
  static float operand_c(uint32_t c, float src, float dst, float src_alpha, float dst_alpha, float constant) {
    switch (c) {
      case 2: return src;
      case 3: return dst;
      case 4: return 2 * src;
      case 5: return src_alpha;
      case 6: return dst_alpha;
      case 7: return constant;
      default: return 0.0f;
    }
  }
  static float blend_channel(uint32_t function, float src, float dst, float src_alpha, float dst_alpha, float constant) {
    const uint32_t a = function & 3, b = (function >> 4) & 3, c = (function >> 8) & 7;
    float va = operand_a(a, src, dst), vb = operand_b(b, src, dst), vc = operand_c(c, src, dst, src_alpha, dst_alpha, constant);
    if (function & (1u << 3)) va = -va;
    if (function & (1u << 7)) vb = -vb;
    if (function & (1u << 11)) vc = 1.0f - vc;
    return va + vb * vc;
  }
  static uint8_t unorm8(float f) {
    const float c = f != f ? 0.0f : fminf(fmaxf(f, 0.0f), 1.0f);
    return static_cast<uint8_t>(floorf(c * 255.0f + 0.5f));
  }
  // One fragment: the program, the depth test and the blends into the tile buffers.
  uint32_t shade_pixel(Access& m, MaliValhallJmTileBuffers& buffers, const Program& program, const uint8_t* draw, uint32_t x, uint32_t y, bool back,
                       float z, float wq, std::vector<uint8_t> varyings, bool depth_test) {
    maliisatest::ValhallCore core(codec_, arch_);
    core.uniforms = program.uniforms;
    core.varyings = std::move(varyings);
    core.frag_z = as_bits(z);
    core.frag_w = as_bits(wq);
    core.preload_fragment(x, y, back, 1);
    std::string sample_error;
    uint32_t sample_fault = 0;
    core.sample = [&](uint32_t unit, const float* coords, float bias, float* rgba) {
      (void)bias;
      const uint32_t r = sample(m, program.resources, unit, coords, rgba, &sample_error);
      if (r != 0 && sample_fault == 0) sample_fault = r;
    };
    if (!core.run(program.words.data(), program.words.size())) return fail("fragment program: " + core.error);
    if (sample_fault == kShadingMemoryFault) return kShadingMemoryFault;
    if (sample_fault != 0) return fail(sample_error);
    if (core.discarded) {
      count(&Stats::discarded);
      return 0;
    }
    const uint64_t pixel = uint64_t{y} * buffers.width + x;
    // Depth.
    const uint64_t zs_va = field(draw, 320, 64);
    uint8_t zs[32] = {};
    if (zs_va == 0) return fail("Draw record without a Depth/stencil descriptor");
    if (!m.read(zs_va, zs, 32)) return kShadingMemoryFault;
    if (field(zs, 31, 1)) ++buffers.unmodelled;   // the stencil test
    float depth = z;
    if (field(zs, 153, 2) == 3 && core.wrote_depth) depth = as_float(core.depth);
    if (buffers.depth != nullptr && depth_test) {
      float& stored = (*buffers.depth)[pixel];
      if (!compare(static_cast<uint32_t>(field(zs, 157, 3)), depth, stored)) {
        count(&Stats::depth_failed);
        return 0;
      }
      if (field(zs, 155, 1)) stored = depth;
    } else if (buffers.depth != nullptr && field(zs, 155, 1) && core.wrote_depth) {
      (*buffers.depth)[pixel] = depth;
    }
    // Colour.
    const uint32_t blend_count = static_cast<uint32_t>(field(draw, 384, 4));
    const uint64_t blend_va = field(draw, 388, 60) << 4;
    const uint32_t rt_mask = static_cast<uint32_t>(field(draw, 48, 8));
    for (uint32_t n = 0; n < 8; ++n) {
      if ((core.blended >> n & 1) == 0) continue;
      if (n >= blend_count) return fail("BLEND of a descriptor beyond the Draw record's blend count");
      uint8_t blend[16] = {};
      if (!m.read(blend_va + 16ull * n, blend, 16)) return kShadingMemoryFault;
      const uint32_t mode = static_cast<uint32_t>(field(blend, 64, 2));
      const uint32_t target = static_cast<uint32_t>(field(blend, 80, 4));
      if (!field(blend, 9, 1) || mode == 3 || (rt_mask >> target & 1) == 0) continue;
      if (mode == 0) { ++buffers.unmodelled; continue; }
      if (target >= buffers.render_targets || buffers.colour[target] == nullptr) { ++buffers.unmodelled; continue; }
      uint8_t* tib = &(*buffers.colour[target])[pixel * 4];
      float src[4], dst[4];
      for (uint32_t c = 0; c < 4; ++c) {
        const float f = as_float(core.colour[n][c]);
        src[c] = f != f ? 0.0f : fminf(fmaxf(f, 0.0f), 1.0f);
        dst[c] = tib[c] / 255.0f;
      }
      if (mode == 1) {
        for (uint32_t c = 0; c < 4; ++c) tib[c] = unorm8(src[c]);
      } else {
        const uint32_t equation = static_cast<uint32_t>(field(blend, 32, 32));
        const float constant = static_cast<float>(field(blend, 16, 16) >> 8) / 255.0f;
        const uint32_t mask = equation >> 28;
        for (uint32_t c = 0; c < 4; ++c) {
          if ((mask >> c & 1) == 0) continue;
          const uint32_t function = c < 3 ? (equation & 0xFFF) : ((equation >> 12) & 0xFFF);
          tib[c] = unorm8(blend_channel(function, src[c], dst[c], src[3], dst[3], constant));
        }
      }
      count(&Stats::blends);
    }
    return 0;
  }
  // A frame shader (index 0, 1 pre-frame, 2 post-frame) in `mode`, when it is a compiled program.
  uint32_t frame_shader(Access& m, MaliValhallJmTileBuffers& buffers, uint32_t index, uint32_t mode) {
    if (mode == 0 || buffers.frame_shader_dcds == 0) return 0;
    uint8_t dcd[128] = {};
    if (!m.read(buffers.frame_shader_dcds + 128ull * index, dcd, 128)) return kShadingMemoryFault;
    Program program;
    const uint32_t loaded = load_environment(m, dcd + 64, 2, program);
    if (loaded != 0) return loaded;
    if (program.fake) return 0;   // the GPU model's test program
    const bool intersect = mode == 2;
    const bool clean_fragment_write = field(dcd, 9, 1) != 0;
    const uint32_t tile = buffers.tile_size, tiles_x = buffers.tiles_x();
    std::vector<uint8_t> run_on = *buffers.dirty;
    for (uint32_t y = buffers.min_y; y <= buffers.max_y; ++y)
      for (uint32_t x = buffers.min_x; x <= buffers.max_x; ++x) {
        const uint64_t t = uint64_t{y / tile} * tiles_x + x / tile;
        if (intersect && run_on[t] == 0) continue;
        count(&Stats::frame_shader_pixels);
        const uint32_t r = shade_pixel(m, buffers, program, dcd, x, y, false, 0.0f, 1.0f, std::vector<uint8_t>(), false);
        if (r != 0) return r;
        if (!clean_fragment_write) (*buffers.dirty)[t] = 1;
      }
    return 0;
  }

  // ---- Textures

  static int32_t wrap(uint32_t mode, int32_t i, int32_t size, bool* border) {
    *border = false;
    switch (mode) {
      case 8: return ((i % size) + size) % size;   // repeat
      case 12: {                                   // mirrored repeat
        const int32_t period = 2 * size;
        int32_t k = ((i % period) + period) % period;
        return k < size ? k : period - 1 - k;
      }
      case 13: {                                   // mirrored clamp to edge
        const int32_t k = i < 0 ? -1 - i : i;
        return k >= size ? size - 1 : k;
      }
      case 11:                                     // clamp to border
      case 15: {                                   // mirrored clamp to border
        const int32_t k = mode == 15 && i < 0 ? -1 - i : i;
        if (k < 0 || k >= size) { *border = true; return 0; }
        return k;
      }
      default: return i < 0 ? 0 : i >= size ? size - 1 : i;   // clamp to edge (9)
    }
  }
  static uint64_t texel_address(uint32_t ordering, uint64_t base, uint64_t row_stride, uint32_t x, uint32_t y) {
    if (ordering == 2) return base + uint64_t{y} * row_stride + uint64_t{x} * 4;
    uint32_t index = 0;
    for (int bit = 3; bit >= 0; --bit) {
      const uint32_t xb = ((x % 16) >> bit) & 1, yb = ((y % 16) >> bit) & 1;
      index = (index << 2) | (yb << 1) | (xb ^ yb);
    }
    return base + uint64_t{y / 16} * row_stride + uint64_t{x / 16} * 256 * 4 + uint64_t{index} * 4;
  }
  uint32_t sample(Access& m, uint64_t resources, uint32_t unit, const float* coords, float* rgba, std::string* error) {
    for (uint32_t c = 0; c < 4; ++c) rgba[c] = 0;
    uint8_t s[32] = {}, t[32] = {}, plane[32] = {};
    uint32_t r = descriptor(m, resources, hardware::mali_isa::valhall_target::kSamplerTable, unit, s);
    if (r == 0) r = descriptor(m, resources, hardware::mali_isa::valhall_target::kTextureTable, unit, t);
    if (r != 0) { *error = "texture or sampler descriptor missing"; return r == kShadingMemoryFault ? r : kDataInvalid; }
    if (field(s, 0, 4) != 1) { *error = "sampler handle names no Sampler descriptor"; return kDataInvalid; }
    if (field(t, 0, 4) != 2) { *error = "texture handle names no Texture descriptor"; return kDataInvalid; }
    const uint32_t word = static_cast<uint32_t>(field(t, 10, 22)), order = word & 0xFFF;
    if (((word >> 12) & 0xFF) != 187 || (order != 0 && order != 4)) { *error = "texture format other than RGBA8_UNORM in RGBA or BGRA order"; return kDataInvalid; }
    const uint32_t dimension = static_cast<uint32_t>(field(t, 4, 3));
    if (dimension != 1 && dimension != 2) { *error = "texture dimension other than 1D and 2D"; return kDataInvalid; }
    const int32_t width = static_cast<int32_t>(field(t, 32, 16)) + 1, height = static_cast<int32_t>(field(t, 48, 16)) + 1;
    const uint32_t swizzle = static_cast<uint32_t>(field(t, 64, 12));
    const uint64_t surfaces = field(t, 128, 64);
    if (surfaces == 0 || !m.read(surfaces, plane, 32)) { *error = "texture without a readable plane"; return surfaces == 0 ? kDataInvalid : kShadingMemoryFault; }
    if (field(plane, 0, 4) != 10 || field(plane, 4, 4) != 1 || field(plane, 24, 8) != 2) { *error = "texture plane other than generic RAW32"; return kDataInvalid; }
    const uint32_t ordering = static_cast<uint32_t>(field(plane, 8, 4));
    if (ordering != 1 && ordering != 2) { *error = "texture plane ordering other than linear and U-interleaved"; return kDataInvalid; }
    const uint64_t pointer = field(plane, 64, 64), row_stride = field(plane, 128, 32), plane_size = field(plane, 32, 32);
    const uint32_t wrap_t = static_cast<uint32_t>(field(s, 12, 4)), wrap_s = static_cast<uint32_t>(field(s, 16, 4));
    const bool normalized = field(s, 25, 1) != 0;
    const bool min_nearest = field(s, 27, 1) != 0, mag_nearest = field(s, 28, 1) != 0;
    if (min_nearest != mag_nearest) { *error = "sampler with different minify and magnify filters"; return kDataInvalid; }
    float border[4];
    for (uint32_t c = 0; c < 4; ++c) border[c] = as_float(static_cast<uint32_t>(field(s, 128 + 32 * c, 32)));
    const float u = normalized ? coords[0] * width : coords[0];
    const float v = dimension == 1 ? 0.5f : normalized ? coords[1] * height : coords[1];
    auto fetch = [&](int32_t i, int32_t j, float* out) -> uint32_t {
      bool border_s = false, border_t = false;
      const int32_t x = wrap(wrap_s, i, width, &border_s), y = wrap(wrap_t, j, height, &border_t);
      if (border_s || border_t) {
        for (uint32_t c = 0; c < 4; ++c) out[c] = border[c];
        return 0;
      }
      const uint64_t va = texel_address(ordering, pointer, row_stride, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      if (va + 4 > pointer + plane_size) { *error = "texel outside the plane's size"; return kDataInvalid; }
      uint32_t bits = 0;
      if (!m.read32(va, &bits)) return kShadingMemoryFault;
      float channel[4];
      for (uint32_t c = 0; c < 4; ++c) channel[c] = ((bits >> (8 * c)) & 0xFF) / 255.0f;
      if (order == 4) std::swap(channel[0], channel[2]);   // memory B, G, R, A
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t source = (swizzle >> (3 * c)) & 7;
        out[c] = source < 4 ? channel[source] : source == 5 ? 1.0f : 0.0f;
      }
      return 0;
    };
    if (min_nearest) return fetch(static_cast<int32_t>(floorf(u)), static_cast<int32_t>(floorf(v)), rgba);
    const float fu = u - 0.5f, fv = v - 0.5f;
    const int32_t i0 = static_cast<int32_t>(floorf(fu)), j0 = static_cast<int32_t>(floorf(fv));
    const float a = fu - floorf(fu), b = fv - floorf(fv);
    float t00[4], t10[4], t01[4], t11[4];
    for (auto [i, j, out] : {std::tuple{i0, j0, t00}, std::tuple{i0 + 1, j0, t10}, std::tuple{i0, j0 + 1, t01}, std::tuple{i0 + 1, j0 + 1, t11}}) {
      const uint32_t f = fetch(i, j, out);
      if (f != 0) return f;
    }
    for (uint32_t c = 0; c < 4; ++c) rgba[c] = (1 - a) * (1 - b) * t00[c] + a * (1 - b) * t10[c] + (1 - a) * b * t01[c] + a * b * t11[c];
    return 0;
  }

  FakeMaliValhallJmGpu& gpu_;
  uint8_t arch_;
  hardware::mali_isa::Codec codec_;
  mutable std::mutex mutex_;
  Stats stats_;
  std::string error_;
  std::map<uint64_t, std::vector<Triangle>> bins_;   // Tiler Context -> triangles in submission order
};

}  // namespace drivertest
