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

// A model of the Sandy Bridge 3D pipeline for host tests (checklist G10c): it walks a render batch the way the command streamer would,
// keeps the state every command of docs/Hardware/Intel/Gen6SandyBridge.md section 11 sets, and at each 3DPRIMITIVE runs the draw
// through the fixed functions and the kernels, writing pixels into GPU memory:
//  - vertex fetch (11.6): VERTEX_BUFFER_STATE (pitch, inclusive end address: zeros past it), VERTEX_ELEMENT_STATE with the component
//    controls, any format whose name the format table gives as channels and a type, the index buffer, the base vertex;
//  - the vertex stage: the VS kernel in SIMD4x2 (two vertices a thread, ExecutionUnitIsa 11.12.8) on the EU model of
//    FakeIntelEuShaderMachine.hpp, its VUE taken from the URB writes; with the stage off the fetched elements are the VUE;
//  - the geometry stage of 11.8 (the driver's stream-output kernel): with 3DSTATE_GS enabled, one GS thread per list primitive on
//    the thread model of FakeIntelGen6Gs.hpp, with the SVBI payload of 3DSTATE_GS_SVB_INDEX (index 0 advanced by the post-increment
//    value after every thread), the streamed vertex buffer writes to the GS binding table's buffer surfaces, the output vertices taken
//    from the URB entries the thread completed (rows to VUE slots) and assembled as the topology of their DW2; only lists go in;
//  - clip (trivial accept and reject only: a primitive that needs real clipping fails the model), the perspective divide, the SF
//    viewport transform, the drawing rectangle origin;
//  - primitive assembly (lists, strips, fans, the RECTLIST of 11.10, points and lines), culling by front winding: the winding is that
//    of the vertices as they appear in window coordinates with row 0 at the top (the bit's meaning the reference driver uses; status
//    file), SF's attribute swizzle with its constant overrides, flat inputs and the provoking vertex;
//  - the rasteriser: pixel centres at +0.5, the top-left rule, the scissor rectangle (inclusive) and the drawing rectangle; lines one
//    pixel wide as a parallelogram along the major axis, points as squares of the point width;
//  - the pixel stage: the SIMD8 kernel per pair of 2x2 subspans (the payload of ExecutionUnitIsa 11.12.5: r0, r1 with the subspans and
//    the dispatched pixel mask, the barycentric registers of each enabled mode, source depth and W, push constants at the dispatch GRF
//    start, then the setup data), with a sampler that reads the bound SURFACE_STATE and SAMPLER_STATE (linear, X and Y tiling, the
//    gen4 2D mip layout of 9.8, nearest and linear filters, the wrap modes, the LOD from the subspan's derivatives; single-level 2D
//    arrays and cubes with their layers QPitch apart, the face a cube direction picks, and volumes in the gen4 3D layout, filtered
//    between slices);
//  - the output merger: the render target write's binding table entry, BLEND_STATE (factors, functions, clamps, write disables, the
//    alpha test), COLOR_CALC_STATE's constant, unorm and sRGB 8-bit targets in linear, X- or Y-tiled memory; unblended targets of
//    32-bit float or 8-bit unorm channels (R32_FLOAT, R8_UNORM: the device's copies of depth and stencil memory);
//  - depth: the test and the write (DEPTH_STENCIL_STATE, the CC viewport's depth range), early before the pixel kernel unless it kills
//    or computes depth; the HiZ depth clear of 11.7 sets the value of CLEAR_PARAMS. Depth is kept per depth buffer address in a
//    logical store (the HiZ and Y-tiled bytes are the hardware's business): a depth resolve writes it into the D32 buffer's Y-tiled
//    memory (a 4x buffer's samples at their interleaved positions), a HiZ resolve reads it back from there (what was written into
//    the memory without HiZ becomes the depth).
//  - stencil: the separate W-tiled buffer of 3DSTATE_STENCIL_BUFFER read and written in memory by the W layout of 9.7, the test before
//    the depth test with DEPTH_STENCIL_STATE's functions, operations and masks (the back-face set when double-sided) and
//    COLOR_CALC_STATE's references, at the same early or late point as depth; with `swizzle` its bytes are swizzled as Y tiling's.
//  - 4x multisampling (3DSTATE_MULTISAMPLE, 3DSTATE_SAMPLE_MASK, the rasterisation mode SF and WM must agree on, WM's dispatch mode):
//    with ON_PATTERN a triangle or rectangle covers the samples at the positions 3DSTATE_MULTISAMPLE gives (1/16 pixel from the
//    pixel's upper-left corner, the pixel location CENTER), with OFF_PIXEL a pixel is all or nothing by its centre and every sample
//    takes the centre's depth; the sample mask; depth and stencil per sample (the depth store keeps four values a pixel, the stencil
//    bytes are at the interleaved position of the sample in the W-tiled buffer); the kernel once per pixel (PERPIXEL) at the centre;
//    each covered sample of a 4x render target written at its interleaved position (11.11: sample S of pixel (X, Y) at
//    X' = ((X & ~1) << 1) | ((S & 1) << 1) | (X & 1), Y' = ((Y & ~1) << 1) | (S & 2) | (Y & 1)), blended with that sample's colour;
//    alpha to coverage as the interface's rule (the first round(alpha * 4) samples, status file: the hardware's pattern is not in the
//    document); PS_DEPTH_COUNT counts samples. Sampling a multisampled surface fails (the device reads one as a single-sampled
//    surface of twice the size).
// What the model does not have (per-sample dispatch, centroid and sample barycentrics on a multisampled draw, ON_PATTERN lines and
// points, the geometry stage, stream output, clipping against the planes, stipples, logic ops, dual-source blending, SIMD16 and SIMD32
// pixel kernels) fails the run with a message instead of drawing something.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeIntelEuShaderMachine.hpp"
#include "FakeIntelGen6Gs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6FormatTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

namespace fake_gen6_pipeline {

using fake_intel_eu_shader::Machine;
using fake_intel_eu_shader::Placed;
namespace eu = hardware::intel_eu;
namespace cmd = hardware::intel_gen6::cmd;
namespace sst = hardware::intel_gen6::state;
namespace fmt = hardware::intel_gen6::format;

// GPU memory as the model reads and writes it.
class Memory {
 public:
  virtual ~Memory() = default;
  virtual bool read(uint64_t address, void* out, uint32_t bytes) = 0;
  virtual bool write(uint64_t address, const void* in, uint32_t bytes) = 0;
};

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
inline float half_to_float(uint32_t h) {
  const uint32_t sign = (h >> 15) & 1u, exp = (h >> 10) & 0x1Fu, mant = h & 0x3FFu;
  float v;
  if (exp == 0) v = ldexpf(float(mant), -24);
  else if (exp == 31) v = mant ? NAN : INFINITY;
  else v = ldexpf(float(mant | 0x400u), int(exp) - 25);
  return sign ? -v : v;
}
inline float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
inline float linear_to_srgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f; }

struct Vec4 {
  float v[4] = {0, 0, 0, 0};
};

// A surface format read from its name in the format table: channels R, G, B, A or X with bit widths, then the type.
struct FormatDesc {
  enum class Type : uint8_t { Float, Unorm, Snorm, Uint, Sint, Uscaled, Sscaled };
  uint32_t bits = 0;       // per element
  uint32_t count = 0;      // channels
  char channel[4] = {};    // 'R', 'G', 'B', 'A', 'X'
  uint32_t width[4] = {};  // bits per channel
  Type type = Type::Float;
  bool srgb = false;
};
inline bool describe_format(uint16_t value, FormatDesc* out) {
  const fmt::FormatInfo* info = hardware::intel_gen6::format_info(value);
  if (info == nullptr || info->block_width != 1 || info->block_height != 1) return false;
  const char* n = info->name;
  FormatDesc d;
  while (*n && *n != '_') {
    const char c = *n++;
    if ((c != 'R' && c != 'G' && c != 'B' && c != 'A' && c != 'X') || d.count == 4) return false;
    uint32_t w = 0;
    while (*n >= '0' && *n <= '9') w = w * 10u + uint32_t(*n++ - '0');
    if (w == 0 || w > 32) return false;
    d.channel[d.count] = c;
    d.width[d.count++] = w;
    d.bits += w;
  }
  if (*n != '_' || d.bits != info->bits_per_block) return false;
  ++n;
  const std::string type(n);
  if (type == "FLOAT") d.type = FormatDesc::Type::Float;
  else if (type == "UNORM") d.type = FormatDesc::Type::Unorm;
  else if (type == "UNORM_SRGB") d.type = FormatDesc::Type::Unorm, d.srgb = true;
  else if (type == "SNORM") d.type = FormatDesc::Type::Snorm;
  else if (type == "UINT") d.type = FormatDesc::Type::Uint;
  else if (type == "SINT") d.type = FormatDesc::Type::Sint;
  else if (type == "USCALED") d.type = FormatDesc::Type::Uscaled;
  else if (type == "SSCALED") d.type = FormatDesc::Type::Sscaled;
  else return false;
  if (d.type == FormatDesc::Type::Float)
    for (uint32_t i = 0; i < d.count; ++i)
      if (d.width[i] != 16 && d.width[i] != 32) return false;   // (R11G11B10 and the like: not modelled)
  *out = d;
  return true;
}
inline bool integer_format(const FormatDesc& d) { return d.type == FormatDesc::Type::Uint || d.type == FormatDesc::Type::Sint; }

// The element at `bytes` decoded into R, G, B, A (missing channels 0, alpha 1; integers as their bits).
inline Vec4 decode_element(const FormatDesc& d, const uint8_t* bytes) {
  Vec4 out;
  const bool integer = integer_format(d);
  out.v[3] = integer ? as_float(1u) : 1.0f;
  uint32_t at = 0;
  for (uint32_t i = 0; i < d.count; ++i) {
    const uint32_t w = d.width[i];
    uint64_t raw = 0;
    for (uint32_t b = 0; b < w; ++b) raw |= uint64_t((bytes[(at + b) / 8] >> ((at + b) % 8)) & 1u) << b;
    at += w;
    const uint64_t top = w == 64 ? ~0ull : ((1ull << w) - 1ull);
    const int64_t sval = (raw >> (w - 1)) & 1u ? int64_t(raw) - int64_t(top) - 1 : int64_t(raw);
    float f = 0;
    uint32_t ibits = 0;
    switch (d.type) {
      case FormatDesc::Type::Float: f = w == 32 ? as_float(uint32_t(raw)) : half_to_float(uint32_t(raw)); break;
      case FormatDesc::Type::Unorm: f = float(double(raw) / double(top)); break;
      case FormatDesc::Type::Snorm: {
        const double m = double(top >> 1);
        f = float(double(sval) / m);
        f = f < -1.0f ? -1.0f : f;
        break;
      }
      case FormatDesc::Type::Uint: ibits = uint32_t(raw); break;
      case FormatDesc::Type::Sint: ibits = uint32_t(int32_t(sval)); break;
      case FormatDesc::Type::Uscaled: f = float(raw); break;
      case FormatDesc::Type::Sscaled: f = float(sval); break;
    }
    if (d.srgb && d.channel[i] != 'A') f = srgb_to_linear(f);
    int slot = -1;
    if (d.channel[i] == 'R') slot = 0;
    else if (d.channel[i] == 'G') slot = 1;
    else if (d.channel[i] == 'B') slot = 2;
    else if (d.channel[i] == 'A') slot = 3;
    if (slot >= 0) out.v[slot] = integer ? as_float(ibits) : f;
  }
  return out;
}

// Where byte `x_bytes` of row `y` of a surface is (9.7), with the bit-6 swizzle of 9.6 when `swizzle` (the memory controller's: X
// replaces bit 6 of the offset by bit 6 ^ bit 9 ^ bit 10, Y by bit 6 ^ bit 9; the base is page aligned).
inline uint64_t tiled_address(uint64_t base, uint32_t pitch, bool tiled, bool y_major, uint32_t x_bytes, uint32_t y, bool swizzle = false) {
  if (!tiled) return base + uint64_t(y) * pitch + x_bytes;
  uint64_t offset = 0;
  if (!y_major) {
    const uint64_t tile = uint64_t(y / 8u) * (pitch / 512u) + x_bytes / 512u;
    offset = tile * 4096u + (y % 8u) * 512u + x_bytes % 512u;
    if (swizzle) offset ^= (((offset >> 9) ^ (offset >> 10)) & 1u) << 6;
  } else {
    const uint64_t tile = uint64_t(y / 32u) * (pitch / 128u) + x_bytes / 128u;
    offset = tile * 4096u + ((x_bytes % 128u) / 16u) * 512u + (y % 32u) * 16u + x_bytes % 16u;
    if (swizzle) offset ^= ((offset >> 9) & 1u) << 6;
  }
  return base + offset;
}

struct Stats {
  uint32_t draws = 0, primitives = 0, culled = 0, vs_threads = 0, ps_threads = 0, pixels = 0, depth_failed = 0, stencil_failed = 0, hiz_clears = 0, depth_resolves = 0, hiz_resolves = 0;
  uint32_t samples = 0;
  uint32_t counter_stores = 0, depth_count_writes = 0, timestamp_writes = 0;
  uint32_t multisampled_draws = 0, sample_writes = 0;   // draws with 4 samples; colour writes into a 4x target, one per sample
  uint32_t gs_threads = 0, svb_index_commands = 0, svb_surface_reads = 0, svb_writes = 0;
};

// 11.11: where sample `s` of pixel (x, y) of a 4x interleaved surface is in its single-sampled view.
inline void ims_position(uint32_t x, uint32_t y, uint32_t s, uint32_t* px, uint32_t* py) {
  *px = ((x & ~1u) << 1) | ((s & 1u) << 1) | (x & 1u);
  *py = ((y & ~1u) << 1) | (s & 2u) | (y & 1u);
}

// The statistics registers of 11.10 (64 bits each: low dword at the address, high at address + 4) and what increments them: IA
// vertices and primitives with 3DSTATE_VF_STATISTICS on, VS invocations per vertex the enabled VS shades with its statistics bit, clipper
// invocations per primitive reaching the clipper and clipper primitives per primitive not rejected with CLIP's statistics bit, PS
// invocations per pixel dispatched to the kernel with WM's statistics bit, and the depth count per pixel that passes the depth test and
// is written (whatever the statistics bits say), GS invocations per GS thread and GS primitives per primitive it completes with GS's
// statistics bit, and with its SO statistics bit SO_PRIM_STORAGE_NEEDED per GS thread with the SVBI payload and SO_NUM_PRIMS_WRITTEN
// per such thread whose primitive fitted (index 0 plus the post-increment value within the maximum: the room test of 11.8 step 2; an
// assumption of the model, status file).
enum : uint32_t {
  kRegSoPrimStorageNeeded = 0x2280, kRegSoNumPrimsWritten = 0x2288, kRegIaVertices = 0x2310, kRegIaPrimitives = 0x2318,
  kRegVsInvocations = 0x2320, kRegGsInvocations = 0x2328, kRegGsPrimitives = 0x2330, kRegClInvocations = 0x2338,
  kRegClPrimitives = 0x2340, kRegPsInvocations = 0x2348, kRegPsDepth = 0x2350,
};

class Pipeline {
 public:
  explicit Pipeline(Memory& memory) : mem_(memory), m_(eu::Generation::Gen6), traits_(eu::default_device_traits(eu::Generation::Gen6)) {}

  // Runs one render batch to its MI_BATCH_BUFFER_END. False, with error(), when the batch does something the model does not have
  // or something the hardware would not do (a fault, a kernel the EU model refuses).
  bool execute(const uint32_t* dwords, uint32_t count) {
    error_.clear();
    kernels_.clear();
    uint32_t i = 0;
    while (i < count) {
      const uint32_t h = dwords[i];
      if (h == cmd::mi_batch_buffer_end::kHeader) return true;
      const uint32_t type = h >> 29;
      uint32_t length = 0;
      if (type == 3) {
        const uint32_t sub = (h >> 27) & 3u, op = (h >> 24) & 7u;
        length = (sub == 1 && op == 1 && ((h >> 16) & 0xFFu) == 0x04) ? 1u : (sub == 1 && op == 0 && ((h >> 16) & 0xFFu) == 0x0B) ? 1u : (h & 0xFFu) + 2u;
      } else if (type == 0) {
        const uint32_t op = (h >> 23) & 0x3Fu;
        length = op < 0x10 ? 1u : (h & 0x3Fu) + 2u;
      } else {
        return fail("a command of a type the render ring does not take");
      }
      if (length > count - i) return fail("a truncated command");
      if (!command(dwords + i, length)) return false;
      i += length;
    }
    return fail("the batch has no MI_BATCH_BUFFER_END");
  }

  const std::string& error() const { return error_; }
  Stats stats;
  bool swizzle = false;   // 9.6: the memory controller swizzles bit 6 of X- and Y-tiled surfaces (the engine's swizzling())
  std::map<uint32_t, uint64_t> counters;   // by register (kReg*)
  uint64_t timestamp_ticks = 0x1000;       // the 80 ns counter a write-timestamp post-sync operation stores (36 bits), +1000 per write

  // The logical depth value at (x, y), sample `s`, of the depth buffer at `address` (NaN where nothing wrote it).
  float depth_at(uint32_t address, uint32_t x, uint32_t y, uint32_t s = 0) const {
    auto it = depth_.find(address);
    if (it == depth_.end() || x >= it->second.width || y >= it->second.height || s >= it->second.samples) return NAN;
    return it->second.values[(size_t(y) * it->second.width + x) * it->second.samples + s];
  }
  // The stencil value at (x, y), sample `s`, of the W-tiled stencil buffer at `address` (-1 when none was bound there or the byte is not
  // in memory). A 4x buffer keeps the sample at its interleaved position.
  int stencil_at(uint32_t address, uint32_t x, uint32_t y, uint32_t s = 0) {
    auto it = stencil_pitches_.find(address);
    if (it == stencil_pitches_.end() || s >= it->second.samples) return -1;
    uint32_t px = x, py = y;
    if (it->second.samples == 4) ims_position(x, y, s, &px, &py);
    uint8_t v = 0;
    if (!mem_.read(w_tiled_address(address, it->second.pitch, px, py, swizzle), &v, 1)) return -1;
    return v;
  }
  // 9.7: a W tile is 64 x 64 one-byte pixels and counts 128 bytes of pitch; inside it the byte offset is u[5:3] v[5:2] u[2] v[1] u[1]
  // v[0] u[0] (most significant first) for the pixel's position (u, v) in the tile. With `swizzle` the memory controller's bit-6 swizzle
  // in the mode of Y tiling (bit 6 ^= bit 9: the reference driver's CPU stencil mapping; status file, "W tiling and the swizzle").
  static uint64_t w_tiled_address(uint64_t base, uint32_t pitch, uint32_t x, uint32_t y, bool swizzle = false) {
    const uint64_t tile = uint64_t(y / 64u) * (pitch / 128u) + x / 64u;
    const uint32_t u = x % 64u, v = y % 64u;
    const uint32_t in_tile = ((u >> 3) & 7u) << 9 | ((v >> 2) & 15u) << 5 | ((u >> 2) & 1u) << 4 | ((v >> 1) & 1u) << 3 |
                             ((u >> 1) & 1u) << 2 | (v & 1u) << 1 | (u & 1u);
    uint64_t offset = tile * 4096u + in_tile;
    if (swizzle) offset ^= ((offset >> 9) & 1u) << 6;
    return base + offset;
  }

 private:
  struct DepthStore {
    uint32_t width = 0, height = 0, samples = 1;
    std::vector<float> values;   // (y * width + x) * samples + sample
  };
  struct StencilBuffer {
    uint32_t pitch = 0, samples = 1;
  };
  struct Kernel {
    std::vector<Placed> code;
    std::vector<int32_t> index;   // instruction at byte offset / 8, or -1
  };
  struct VertexBufferState {
    bool valid = false, instance = false, null = false;
    uint32_t pitch = 0, start = 0, end = 0, step = 0;
  };
  struct Element {
    uint32_t buffer = 0, offset = 0, control[4] = {};
    uint16_t format = 0;
  };
  // A vertex after the vertex stage and the transforms.
  struct Vertex {
    std::vector<Vec4> vue;
    float x = 0, y = 0, z = 0, inv_w = 1, clip[4] = {};
  };
  struct Attribute {
    Vec4 value[3];   // per vertex of the primitive
  };

  bool fail(const std::string& why) {
    if (error_.empty()) error_ = why;
    return false;
  }

  template <typename F>
  static uint32_t take(const uint32_t* c, uint32_t length, F field) {
    return field.dword < length ? field.take(c[field.dword]) : 0u;
  }
  // An "offset"/"address" field as the byte value it holds (its bits in place).
  template <typename F>
  static uint32_t offset(const uint32_t* c, uint32_t length, F field) {
    return field.dword < length ? (c[field.dword] & field.mask()) : 0u;
  }
  static bool same(uint32_t header, uint32_t k) { return (header >> 16) == (k >> 16); }

  bool read32(uint64_t address, uint32_t* out) {
    if (!mem_.read(address, out, 4)) return fail("a state read outside GPU memory");
    return true;
  }
  bool read_dwords(uint64_t address, uint32_t* out, uint32_t n) {
    if (!mem_.read(address, out, n * 4u)) return fail("a state read outside GPU memory");
    return true;
  }

  // ---------------------------------------------------------------- the commands
  bool write64(uint64_t address, uint64_t value) {
    if (!mem_.write(address, &value, 8)) return fail("a post-sync write outside GPU memory");
    return true;
  }
  bool command(const uint32_t* c, uint32_t n) {
    const uint32_t h = c[0];
    if ((h >> 29) == 0) {
      // MI_STORE_REGISTER_MEM (11.10): 32 bits of a register; the statistics registers are 64-bit pairs.
      if (((h >> 23) & 0x3Fu) == 0x24) {
        if (n != 3) return fail("MI_STORE_REGISTER_MEM of the wrong length");
        if (!((h >> 22) & 1u)) return fail("MI_STORE_REGISTER_MEM without the GGTT bit (11.10)");
        const uint32_t reg = c[1] & ~3u, address = c[2] & ~3u;
        const bool high = (reg & 4u) != 0;
        auto it = counters.find(reg & ~7u);
        const uint64_t v = it == counters.end() ? 0 : it->second;
        const uint32_t word = high ? uint32_t(v >> 32) : uint32_t(v);
        const uint32_t known[] = {kRegSoPrimStorageNeeded, kRegSoNumPrimsWritten, kRegIaVertices, kRegIaPrimitives, kRegVsInvocations, kRegGsInvocations,
                                  kRegGsPrimitives, kRegClInvocations, kRegClPrimitives, kRegPsInvocations, kRegPsDepth};
        bool is_known = false;
        for (uint32_t k : known) is_known |= k == (reg & ~7u);
        if (!is_known) return fail("MI_STORE_REGISTER_MEM of a register the model does not have");
        if (!mem_.write(address, &word, 4)) return fail("MI_STORE_REGISTER_MEM outside GPU memory");
        ++stats.counter_stores;
      }
      return true;   // the other MI commands: nothing the pixels depend on
    }
    if (same(h, cmd::x3dstate_vf_statistics::kHeader)) {
      vf_statistics_ = take(c, n, cmd::x3dstate_vf_statistics::kStatisticsEnable) != 0;
      return true;
    }
    if ((h >> 16) == 0x7A00) {
      // PIPE_CONTROL: the post-sync operation (dword 1 bits 15:14) to the qword at dword 2 (bits 31:3; bit 2 the GGTT).
      if (n < 4) return fail("a short PIPE_CONTROL");
      const uint32_t op = (c[1] >> 14) & 3u;
      const uint64_t address = c[2] & ~7u;
      if (op != 0 && !((c[2] >> 2) & 1u)) return fail("a PIPE_CONTROL post-sync write without the GGTT bit");
      if (op == 2) {
        if (!((c[1] >> 13) & 1u)) return fail("a depth-count write without a depth stall (11.10)");
        ++stats.depth_count_writes;
        return write64(address, counters[kRegPsDepth]);
      }
      if (op == 3) {
        ++stats.timestamp_writes;
        const uint64_t t = timestamp_ticks & ((uint64_t(1) << 36) - 1u);
        timestamp_ticks += 1000;
        return write64(address, t);
      }
      if (op == 1) return n >= 5 ? write64(address, uint64_t(c[3]) | uint64_t(c[4]) << 32) : mem_.write(address, &c[3], 4) ? true : fail("a post-sync write outside GPU memory");
      return true;
    }
    if (same(h, cmd::pipeline_select::kHeader)) {
      media_ = (h & 3u) != 0;
      return true;
    }
    if (same(h, cmd::state_base_address::kHeader)) {
      namespace s = cmd::state_base_address;
      if (take(c, n, s::kSurfaceStateBaseAddressModifyEnable)) surface_base_ = offset(c, n, s::kSurfaceStateBaseAddress);
      if (take(c, n, s::kDynamicStateBaseAddressModifyEnable)) dynamic_base_ = offset(c, n, s::kDynamicStateBaseAddress);
      if (take(c, n, s::kInstructionBaseAddressModifyEnable)) instruction_base_ = offset(c, n, s::kInstructionBaseAddress);
      return true;
    }
    if (same(h, cmd::x3dstate_viewport_state_pointers::kHeader)) {
      namespace s = cmd::x3dstate_viewport_state_pointers;
      if (take(c, n, s::kSfViewportStateChange)) sf_viewport_ = offset(c, n, s::kPointerToSfViewport);
      if (take(c, n, s::kCcViewportStateChange)) cc_viewport_ = offset(c, n, s::kPointerToCcViewport);
      return true;
    }
    if (same(h, cmd::x3dstate_cc_state_pointers::kHeader)) {
      namespace s = cmd::x3dstate_cc_state_pointers;
      if (take(c, n, s::kBlendStateChange)) blend_ = offset(c, n, s::kPointerToBlendState);
      if (take(c, n, s::kDepthStencilStateChange)) depth_stencil_ = offset(c, n, s::kPointerToDepthStencilState);
      if (take(c, n, s::kColorCalcStatePointerValid)) color_calc_ = offset(c, n, s::kColorCalcStatePointer);
      return true;
    }
    if (same(h, cmd::x3dstate_binding_table_pointers::kHeader)) {
      namespace s = cmd::x3dstate_binding_table_pointers;
      if (take(c, n, s::kVsBindingTableChange)) vs_bt_ = offset(c, n, s::kPointerToVsBindingTable);
      if (take(c, n, s::kGsBindingTableChange)) gs_bt_ = offset(c, n, s::kPointerToGsBindingTable);
      if (take(c, n, s::kPsBindingTableChange)) ps_bt_ = offset(c, n, s::kPointerToPsBindingTable);
      return true;
    }
    if (same(h, cmd::x3dstate_sampler_state_pointers::kHeader)) {
      namespace s = cmd::x3dstate_sampler_state_pointers;
      if (take(c, n, s::kVsSamplerStateChange)) vs_samplers_ = offset(c, n, s::kPointerToVsSamplerState);
      if (take(c, n, s::kPsSamplerStateChange)) ps_samplers_ = offset(c, n, s::kPointerToPsSamplerState);
      return true;
    }
    if (same(h, cmd::x3dstate_constant_vs::kHeader) || same(h, cmd::x3dstate_constant_ps::kHeader)) {
      namespace b = sst::x3dstate_constant_body;
      const bool vs = same(h, cmd::x3dstate_constant_vs::kHeader);
      if ((h >> 13) & 7u) return fail("constant buffers 1 to 3 (not modelled)");
      Constants& k = vs ? vs_constants_ : ps_constants_;
      k.valid = (h >> 12) & 1u;
      k.address = dynamic_base_ + (n > 1 ? (c[1] & b::kPointerToConstantBuffer0.mask()) : 0u);
      k.registers = n > 1 ? b::kConstantBuffer0ReadLength.take(c[1]) + 1u : 0u;
      return true;
    }
    if (same(h, cmd::x3dstate_vs::kHeader)) {
      vs_.assign(c, c + n);
      return true;
    }
    if (same(h, cmd::x3dstate_gs::kHeader)) {
      gs_enabled_ = take(c, n, cmd::x3dstate_gs::kEnable) != 0;
      gs_.assign(c, c + n);
      return true;
    }
    if (same(h, cmd::x3dstate_gs_svb_index::kHeader)) {
      namespace s = cmd::x3dstate_gs_svb_index;
      const uint32_t index = take(c, n, s::kIndexNumber);
      svbi_[index] = take(c, n, s::kStreamedVertexBufferIndex);
      svbi_max_[index] = take(c, n, s::kMaximumIndex);
      ++stats.svb_index_commands;
      return true;
    }
    if (same(h, cmd::x3dstate_clip::kHeader)) {
      clip_.assign(c, c + n);
      return true;
    }
    if (same(h, cmd::x3dstate_sf::kHeader)) {
      sf_.assign(c, c + n);
      return true;
    }
    if (same(h, cmd::x3dstate_wm::kHeader)) {
      wm_.assign(c, c + n);
      return true;
    }
    if (same(h, cmd::x3dstate_scissor_state_pointers::kHeader)) {
      scissor_ = offset(c, n, cmd::x3dstate_scissor_state_pointers::kScissorRectPointer);
      return true;
    }
    if (same(h, cmd::x3dstate_depth_buffer::kHeader)) {
      namespace d = cmd::x3dstate_depth_buffer;
      depth_null_ = take(c, n, d::kSurfaceType) == d::kSurfaceType_SurftypeNull;
      depth_format_ = take(c, n, d::kSurfaceFormat);
      depth_address_ = offset(c, n, d::kSurfaceBaseAddress);
      depth_width_ = take(c, n, d::kWidth) + 1u;
      depth_height_ = take(c, n, d::kHeight) + 1u;
      depth_lod_ = take(c, n, d::kLod);
      separate_stencil_ = take(c, n, d::kSeparateStencilBufferEnable) != 0;
      depth_pitch_ = take(c, n, d::kSurfacePitch) + 1u;
      depth_tiled_y_ = take(c, n, d::kTiledSurface) != 0 && take(c, n, d::kTileWalk) == d::kTileWalk_TilewalkYmajor;
      return true;
    }
    if (same(h, cmd::x3dstate_stencil_buffer::kHeader)) {
      namespace sb = cmd::x3dstate_stencil_buffer;
      stencil_pitch_ = take(c, n, sb::kSurfacePitch) + 1u;
      stencil_address_ = offset(c, n, sb::kSurfaceBaseAddress);
      if (stencil_address_ != 0) {
        if ((stencil_address_ & 0xFFFu) != 0 || stencil_pitch_ % 128u != 0) return fail("a stencil buffer that is not W-tile aligned (9.7)");
        // (3DSTATE_MULTISAMPLE comes before the depth buffer commands, 11.4: the samples of the pass)
        stencil_pitches_[stencil_address_] = StencilBuffer{stencil_pitch_, ms_samples_};
      }
      return true;
    }
    if (same(h, cmd::x3dstate_clear_params::kHeader)) {
      clear_valid_ = take(c, n, cmd::x3dstate_clear_params::kDepthClearValueValid) != 0;
      clear_value_ = take(c, n, cmd::x3dstate_clear_params::kDepthClearValue);
      return true;
    }
    if (same(h, cmd::x3dstate_drawing_rectangle::kHeader)) {
      namespace r = cmd::x3dstate_drawing_rectangle;
      rect_x0_ = take(c, n, r::kClippedDrawingRectangleXMin);
      rect_y0_ = take(c, n, r::kClippedDrawingRectangleYMin);
      rect_x1_ = take(c, n, r::kClippedDrawingRectangleXMax);
      rect_y1_ = take(c, n, r::kClippedDrawingRectangleYMax);
      origin_x_ = int16_t(take(c, n, r::kDrawingRectangleOriginX));
      origin_y_ = int16_t(take(c, n, r::kDrawingRectangleOriginY));
      return true;
    }
    if (same(h, cmd::x3dstate_vertex_buffers::kHeader)) {
      namespace v = sst::vertex_buffer_state;
      for (uint32_t at = 1; at + 4 <= n; at += 4) {
        const uint32_t* e = c + at;
        const uint32_t index = v::kVertexBufferIndex.take(e[0]);
        if (index >= 33) return fail("a vertex buffer index past 32");
        VertexBufferState& b = buffers_[index];
        b.valid = true;
        b.pitch = v::kBufferPitch.take(e[0]);
        b.null = v::kNullVertexBuffer.take(e[0]) != 0;
        b.instance = v::kBufferAccessType.take(e[0]) != 0;
        b.start = e[1];
        b.end = e[2];
        b.step = e[3];
      }
      return true;
    }
    if (same(h, cmd::x3dstate_vertex_elements::kHeader)) {
      namespace v = sst::vertex_element_state;
      elements_.clear();
      for (uint32_t at = 1; at + 2 <= n; at += 2) {
        const uint32_t* e = c + at;
        if (!v::kValid.take(e[0])) continue;
        if (v::kEdgeFlagEnable.take(e[0])) return fail("edge flags (not modelled)");
        Element el;
        el.buffer = v::kVertexBufferIndex.take(e[0]);
        el.offset = v::kSourceElementOffset.take(e[0]);
        el.format = static_cast<uint16_t>(v::kSourceElementFormat.take(e[0]));
        el.control[0] = v::kComponent0Control.take(e[1]);
        el.control[1] = v::kComponent1Control.take(e[1]);
        el.control[2] = v::kComponent2Control.take(e[1]);
        el.control[3] = v::kComponent3Control.take(e[1]);
        elements_.push_back(el);
      }
      return true;
    }
    if (same(h, cmd::x3dstate_index_buffer::kHeader)) {
      namespace ib = cmd::x3dstate_index_buffer;
      if (take(c, n, ib::kCutIndexEnable)) return fail("the cut index (not modelled)");
      index_format_ = take(c, n, ib::kIndexFormat);
      index_start_ = offset(c, n, ib::kBufferStartingAddress);
      index_end_ = offset(c, n, ib::kBufferEndingAddress);
      return true;
    }
    if (same(h, cmd::x3dstate_multisample::kHeader)) {
      namespace m = cmd::x3dstate_multisample;
      const uint32_t count = take(c, n, m::kNumberOfMultisamples);
      if (count != m::kNumberOfMultisamples_Numsamples1 && count != m::kNumberOfMultisamples_Numsamples4) return fail("a sample count other than 1 or 4");
      if (take(c, n, m::kPixelLocation) != m::kPixelLocation_Center) return fail("the upper-left pixel location (not modelled)");
      ms_samples_ = count == m::kNumberOfMultisamples_Numsamples4 ? 4u : 1u;
      const cmd::Field xs[4] = {m::kSample0XOffset, m::kSample1XOffset, m::kSample2XOffset, m::kSample3XOffset};
      const cmd::Field ys[4] = {m::kSample0YOffset, m::kSample1YOffset, m::kSample2YOffset, m::kSample3YOffset};
      for (uint32_t k = 0; k < 4; ++k) {
        ms_x_[k] = float(take(c, n, xs[k])) / 16.0f;
        ms_y_[k] = float(take(c, n, ys[k])) / 16.0f;
      }
      return true;
    }
    if (same(h, cmd::x3dstate_sample_mask::kHeader)) {
      sample_mask_ = take(c, n, cmd::x3dstate_sample_mask::kSampleMask);
      return true;
    }
    if (same(h, cmd::x3dprimitive::kHeader)) return draw(c, n);
    return true;   // URB, statistics, PIPE_CONTROL, stipple patterns, ...: nothing a pixel depends on
  }

  // ---------------------------------------------------------------- kernels
  const Kernel* kernel(uint64_t address) {
    auto found = kernels_.find(address);
    if (found != kernels_.end()) return &found->second;
    Kernel k;
    uint32_t at = 0;
    int64_t reach = 0;
    while (at < 64 * 1024) {
      uint64_t first = 0;
      if (!mem_.read(address + at, &first, 8)) {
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
        if (!mem_.read(address + at + 8, &w.qw[1], 8)) {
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
    memset(m.mrf, 0, sizeof(m.mrf));
    m.mask_stack.clear();
    memset(m.flag, 0, sizeof(m.flag));
    memset(m.acc, 0, sizeof(m.acc));
    memset(m.address, 0, sizeof(m.address));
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
    uint32_t binding_table = 0, samplers = 0;
  };

  // The EU model's thread loop for Gen6 (Machine::run's flow control), with the sampler messages answered from memory.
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
            if (m.active(c)) m.wait[c] = ip + uint32_t(in.jip);
          for (uint32_t c = 0; c < Machine::kChannels; ++c) any = any || (((m.dispatch >> c) & 1u) && m.wait[c] == next);
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case eu::Mnemonic::Endif:
          for (uint32_t c = 0; c < Machine::kChannels; ++c) any = any || m.active(c);
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case eu::Mnemonic::Send: case eu::Mnemonic::Sendc:
          if (!m.send(in)) break;
          if (in.send.sfid == 2 && !sample(in, stage)) return false;
          break;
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
    uint32_t type = 7, format = 0, base = 0, width = 1, height = 1, pitch = 0, depth = 1, mip_count = 0, min_lod = 0;
    uint32_t x_offset = 0, y_offset = 0, valign = 2;
    uint32_t min_array = 0;   // the view's first layer (RENDER_SURFACE_STATE minimum array element)
    uint32_t faces = 0;       // the six cube face enables
    uint32_t samples = 1;     // NumberOfMultisamples: 1 or 4 (interleaved)
    bool tiled = false, y_major = false;
    FormatDesc f;
  };
  bool surface(uint32_t binding_table, uint32_t bti, Surface* out) {
    namespace r = sst::render_surface_state;
    uint32_t entry = 0;
    if (!read32(uint64_t(surface_base_) + binding_table + 4u * bti, &entry)) return false;
    uint32_t s[6] = {};
    if (!read_dwords(uint64_t(surface_base_) + (entry & ~31u), s, 6)) return false;
    Surface o;
    o.type = r::kSurfaceType.take(s[0]);
    o.format = r::kSurfaceFormat.take(s[0]);
    o.base = s[1];
    o.width = r::kWidth.take(s[2]) + 1u;
    o.height = r::kHeight.take(s[2]) + 1u;
    o.mip_count = r::kMipCountLod.take(s[2]);
    o.tiled = r::kTiledSurface.take(s[3]) != 0;
    o.y_major = r::kTileWalk.take(s[3]) != 0;
    o.pitch = r::kSurfacePitch.take(s[3]) + 1u;
    o.depth = r::kDepth.take(s[3]) + 1u;
    o.min_lod = r::kSurfaceMinLod.take(s[4]);
    o.min_array = r::kMinimumArrayElement.take(s[4]);
    o.faces = r::kCubeFaceEnablePositiveX.take(s[0]) | r::kCubeFaceEnableNegativeX.take(s[0]) << 1 | r::kCubeFaceEnablePositiveY.take(s[0]) << 2 |
              r::kCubeFaceEnableNegativeY.take(s[0]) << 3 | r::kCubeFaceEnablePositiveZ.take(s[0]) << 4 | r::kCubeFaceEnableNegativeZ.take(s[0]) << 5;
    o.x_offset = r::kXOffset.take(s[5]) * 4u;
    o.y_offset = r::kYOffset.take(s[5]) * 2u;
    o.valign = r::kSurfaceVerticalAlignment.take(s[5]) ? 4u : 2u;
    const uint32_t count = r::kNumberOfMultisamples.take(s[4]);
    if (count != r::kNumberOfMultisamples_Multisamplecount1 && count != r::kNumberOfMultisamples_Multisamplecount4)
      return fail("a surface sample count other than 1 or 4");
    o.samples = count == r::kNumberOfMultisamples_Multisamplecount4 ? 4u : 1u;
    if (o.samples == 4 && (o.type != 1 || !o.tiled || o.mip_count != 0 || o.min_lod != 0 || o.depth != 1))
      return fail("a multisampled surface that is not a tiled single-level 2D surface (9.8)");
    if (o.type != 7 && !describe_format(static_cast<uint16_t>(o.format), &o.f)) return fail("a surface format the model does not have");
    if (o.type != 7 && o.tiled && ((o.base & 0xFFFu) != 0 || o.pitch % (o.y_major ? 128u : 512u) != 0))
      return fail("a tiled surface that is not tile aligned");
    *out = o;
    return true;
  }
  static uint32_t minify(uint32_t v, uint32_t level) { return (v >> level) > 1u ? (v >> level) : 1u; }
  static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) / a * a; }
  // The origin of a level in the gen4 2D layout (9.8): level 1 below level 0, level 2 right of level 1, the rest below level 2.
  static void level_origin(const Surface& s, uint32_t level, uint32_t* x, uint32_t* y) {
    *x = 0;
    *y = 0;
    if (level == 0) return;
    *y = align_up(s.height, s.valign);
    if (level == 1) return;
    *x = align_up(minify(s.width, 1), 4u);
    for (uint32_t l = 2; l < level; ++l) *y += align_up(minify(s.height, l), s.valign);
  }
  // Where layer `layer` (a 2D array's layer or a cube's face, counted from layer 0 of the surface) or slice `layer` of a volume's level
  // starts, relative to the level's origin (9.8): arrays and cubes stack their layers QPitch = h0 + h1 + 11 j rows apart (hl the level's
  // height aligned to j); a volume's level l holds its slices in a grid 2^l wide, each align(Wl, 4) x align(Hl, j), the levels one
  // below the other.
  static void layer_origin(const Surface& s, uint32_t level, uint32_t layer, uint32_t* x, uint32_t* y) {
    if (s.type == 2) {
      uint32_t row = 0;
      for (uint32_t k = 0; k < level; ++k) {
        const uint32_t across = 1u << k;
        row += align_up(minify(s.height, k), s.valign) * ((minify(s.depth, k) + across - 1u) / across);
      }
      const uint32_t across = 1u << level;
      *x = align_up(minify(s.width, level), 4u) * (layer % across);
      *y = row + align_up(minify(s.height, level), s.valign) * (layer / across);
      return;
    }
    const uint32_t qpitch = align_up(s.height, s.valign) + align_up(minify(s.height, 1), s.valign) + 11u * s.valign;
    *x = 0;
    *y = layer * qpitch;
  }
  uint64_t texel_address(const Surface& s, uint32_t level, uint32_t x, uint32_t y, uint32_t layer = 0) const {
    uint32_t lx = 0, ly = 0, zx = 0, zy = 0;
    if (s.type == 2) layer_origin(s, level, layer, &lx, &ly);
    else {
      level_origin(s, level, &lx, &ly);
      if (layer) layer_origin(s, level, layer, &zx, &zy);
    }
    const uint32_t bpe = s.f.bits / 8u;
    return tiled_address(s.base, s.pitch, s.tiled, s.y_major, (s.x_offset + lx + zx + x) * bpe, s.y_offset + ly + zy + y, swizzle);
  }
  bool fetch_texel(const Surface& s, uint32_t level, uint32_t x, uint32_t y, Vec4* out, uint32_t layer = 0) {
    uint8_t bytes[16] = {};
    const uint32_t bpe = s.f.bits / 8u;
    if (bpe == 0 || bpe > 16 || !mem_.read(texel_address(s, level, x, y, layer), bytes, bpe)) return fail("a texel outside GPU memory");
    *out = decode_element(s.f, bytes);
    return true;
  }
  struct SamplerState {
    uint32_t min = 0, mag = 0, mip = 0, wrap[3] = {}, border = 0;
    float base = 0, min_lod = 0, max_lod = 0, bias = 0;
    bool non_normalized = false;
  };
  bool sampler_state(uint32_t table, uint32_t index, SamplerState* out) {
    namespace s = sst::sampler_state;
    uint32_t d[4] = {};
    if (!read_dwords(uint64_t(dynamic_base_) + table + 16u * index, d, 4)) return false;
    if (s::kSamplerDisable.take(d[0])) return fail("a disabled sampler");
    if (s::kShadowFunction.take(d[0]) != 0) return fail("shadow compares (not modelled)");
    SamplerState o;
    o.min = s::kMinModeFilter.take(d[0]);
    o.mag = s::kMagModeFilter.take(d[0]);
    o.mip = s::kMipModeFilter.take(d[0]);
    o.base = float(s::kBaseMipLevel.take(d[0])) / 2.0f;
    o.bias = float(int32_t(s::kTextureLodBias.take(d[0]) << 21) >> 21) / 64.0f;
    o.wrap[0] = s::kTcxAddressControlMode.take(d[1]);
    o.wrap[1] = s::kTcyAddressControlMode.take(d[1]);
    o.wrap[2] = s::kTczAddressControlMode.take(d[1]);
    o.max_lod = float(s::kMaxLod.take(d[1])) / 64.0f;
    o.min_lod = float(s::kMinLod.take(d[1])) / 64.0f;
    o.border = d[2] & s::kBorderColorPointer.mask();
    o.non_normalized = s::kNonNormalizedCoordinateEnable.take(d[3]) != 0;
    if (o.min > 2 || o.mag > 2) return fail("a filter the model does not have");
    *out = o;
    return true;
  }
  // A coordinate wrapped into [0, size); false: the border colour.
  static bool wrap(uint32_t mode, int32_t i, uint32_t size, uint32_t* out) {
    const int32_t n = int32_t(size);
    switch (mode) {
      case sst::texture_coordinate_mode::kWrap: *out = uint32_t(((i % n) + n) % n); return true;
      case sst::texture_coordinate_mode::kMirror: {
        const int32_t period = 2 * n, t = ((i % period) + period) % period;
        *out = uint32_t(t < n ? t : period - 1 - t);
        return true;
      }
      case sst::texture_coordinate_mode::kMirrorOnce: {
        const int32_t t = i < 0 ? -1 - i : i;
        *out = uint32_t(t < n ? t : n - 1);
        return true;
      }
      case sst::texture_coordinate_mode::kClampBorder:
        if (i < 0 || i >= n) return false;
        *out = uint32_t(i);
        return true;
      default: *out = uint32_t(i < 0 ? 0 : (i >= n ? n - 1 : i)); return true;   // clamp (and cube, not used for 2D)
    }
  }
  bool border(const SamplerState& ss, Vec4* out) {
    uint32_t b[5] = {};
    if (!read_dwords(uint64_t(dynamic_base_) + ss.border, b, 5)) return false;
    for (uint32_t c = 0; c < 4; ++c) out->v[c] = as_float(b[1 + c]);
    return true;
  }
  bool texel(const Surface& s, const SamplerState& ss, uint32_t level, int32_t x, int32_t y, Vec4* out, uint32_t layer = 0) {
    uint32_t wx = 0, wy = 0;
    const uint32_t w = minify(s.width, level), h = minify(s.height, level);
    if (!wrap(ss.wrap[0], x, w, &wx) || !wrap(ss.wrap[1], y, h, &wy)) return border(ss, out);
    return fetch_texel(s, level, wx, wy, out, layer);
  }
  bool filter_level(const Surface& s, const SamplerState& ss, uint32_t level, bool linear, float u, float v, Vec4* out, uint32_t layer = 0) {
    const float w = float(minify(s.width, level)), h = float(minify(s.height, level));
    const float x = ss.non_normalized ? u : u * w, y = ss.non_normalized ? v : v * h;
    if (!linear) return texel(s, ss, level, int32_t(floorf(x)), int32_t(floorf(y)), out, layer);
    const float fx = x - 0.5f, fy = y - 0.5f;
    const int32_t x0 = int32_t(floorf(fx)), y0 = int32_t(floorf(fy));
    const float ax = fx - floorf(fx), ay = fy - floorf(fy);
    Vec4 t[4];
    if (!texel(s, ss, level, x0, y0, &t[0], layer) || !texel(s, ss, level, x0 + 1, y0, &t[1], layer) ||
        !texel(s, ss, level, x0, y0 + 1, &t[2], layer) || !texel(s, ss, level, x0 + 1, y0 + 1, &t[3], layer))
      return false;
    for (uint32_t c = 0; c < 4; ++c)
      out->v[c] = (t[0].v[c] * (1 - ax) + t[1].v[c] * ax) * (1 - ay) + (t[2].v[c] * (1 - ax) + t[3].v[c] * ax) * ay;
    return true;
  }
  // The face a cube direction picks (the axis of the largest magnitude, x before y before z on a tie; +X, -X, +Y, -Y, +Z, -Z) and the
  // point on it, 0..1 across (the cube-map table: s = (sc / |ma| + 1) / 2, t = (tc / |ma| + 1) / 2). False for the zero direction.
  static bool cube_face(float x, float y, float z, uint32_t* face, float* u, float* v) {
    const float ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
    float ma, sc, tc;
    if (ax >= ay && ax >= az) *face = x >= 0 ? 0 : 1, ma = ax, sc = x >= 0 ? -z : z, tc = -y;
    else if (ay >= az) *face = y >= 0 ? 2 : 3, ma = ay, sc = x, tc = y >= 0 ? z : -z;
    else *face = z >= 0 ? 4 : 5, ma = az, sc = z >= 0 ? x : -x, tc = -y;
    if (!(ma > 0)) return false;
    *u = (sc / ma + 1) * 0.5f;
    *v = (tc / ma + 1) * 0.5f;
    return true;
  }
  // One lookup in a single-level array, cube or volume at its level 0: an array's layer is r rounded to the nearest and clamped to the
  // view's layers; a cube's face and point come from (u, v, r), each face filtered alone (its modes CLAMP: the device does not ask for
  // seamless filtering); a volume's slices are filtered like the other two axes, with r's own address mode.
  bool sample_layered(const Surface& s, const SamplerState& ss, float u, float v, float r, bool linear, Vec4* out) {
    if (s.mip_count != 0 || s.min_lod != 0) return fail("a mipmapped array, cube or volume (not modelled)");
    if (s.type == 3) {
      if (s.faces != 0x3Fu) return fail("a cube without all six faces enabled");
      if (ss.wrap[0] != sst::texture_coordinate_mode::kClamp || ss.wrap[1] != sst::texture_coordinate_mode::kClamp ||
          ss.wrap[2] != sst::texture_coordinate_mode::kClamp)
        return fail("cube address modes other than CLAMP (seamless filtering is not modelled)");
      uint32_t face = 0;
      float fu = 0.5f, fv = 0.5f;
      if (!cube_face(u, v, r, &face, &fu, &fv)) face = 0;
      return filter_level(s, ss, 0, linear, fu, fv, out, s.min_array + face);
    }
    if (s.type == 1) {
      float l = floorf(r + 0.5f);
      const float top = float(s.depth - 1u);
      l = l < 0 ? 0 : (l > top ? top : l);
      return filter_level(s, ss, 0, linear, u, v, out, s.min_array + uint32_t(l));
    }
    const float d = ss.non_normalized ? r : r * float(s.depth);
    if (!linear) {
      uint32_t z = 0;
      if (!wrap(ss.wrap[2], int32_t(floorf(d)), s.depth, &z)) return border(ss, out);
      return filter_level(s, ss, 0, false, u, v, out, z);
    }
    const float fz = d - 0.5f;
    const int32_t z0 = int32_t(floorf(fz));
    const float az = fz - floorf(fz);
    Vec4 a, b;
    uint32_t z = 0;
    if (wrap(ss.wrap[2], z0, s.depth, &z)) {
      if (!filter_level(s, ss, 0, true, u, v, &a, z)) return false;
    } else if (!border(ss, &a)) {
      return false;
    }
    if (wrap(ss.wrap[2], z0 + 1, s.depth, &z)) {
      if (!filter_level(s, ss, 0, true, u, v, &b, z)) return false;
    } else if (!border(ss, &b)) {
      return false;
    }
    for (uint32_t c = 0; c < 4; ++c) out->v[c] = a.v[c] * (1 - az) + b.v[c] * az;
    return true;
  }
  bool sample_one(const Surface& s, const SamplerState& ss, float u, float v, float lod, Vec4* out, float r = 0) {
    if (s.type > 3) return fail("a texture of a surface type the model does not have");
    if (integer_format(s.f)) return fail("filtering an integer texture");
    if (s.type == 3 || s.type == 2 || s.depth != 1) {
      lod += ss.bias;
      lod = lod < ss.min_lod ? ss.min_lod : (lod > ss.max_lod ? ss.max_lod : lod);
      return sample_layered(s, ss, u, v, r, ((lod <= 0.0f) ? ss.mag : ss.min) != 0, out);
    }
    lod += ss.bias;
    lod = lod < ss.min_lod ? ss.min_lod : (lod > ss.max_lod ? ss.max_lod : lod);
    const bool magnify = lod <= 0.0f;
    const bool linear = (magnify ? ss.mag : ss.min) != 0;
    const uint32_t top = s.mip_count;   // the levels the view has above its minimum
    const auto level_of = [&](float l) {
      float r = float(s.min_lod) + ss.base + l;
      const float hi = float(s.min_lod + top);
      r = r < float(s.min_lod) ? float(s.min_lod) : (r > hi ? hi : r);
      return r;
    };
    if (ss.mip == sst::sampler_state::kMipModeFilter_None) return filter_level(s, ss, uint32_t(level_of(0)), linear, u, v, out);
    if (ss.mip == sst::sampler_state::kMipModeFilter_Nearest) {
      const float l = level_of(lod);
      return filter_level(s, ss, uint32_t(floorf(l + 0.5f)), linear, u, v, out);
    }
    const float l = level_of(lod);
    const uint32_t l0 = uint32_t(floorf(l));
    const uint32_t l1 = l0 + 1u <= s.min_lod + top ? l0 + 1u : l0;
    const float a = l - floorf(l);
    Vec4 p, q;
    if (!filter_level(s, ss, l0, linear, u, v, &p) || !filter_level(s, ss, l1, linear, u, v, &q)) return false;
    for (uint32_t c = 0; c < 4; ++c) out->v[c] = p.v[c] * (1 - a) + q.v[c] * a;
    return true;
  }

  // A sampler message of the thread (ExecutionUnitIsa 11.11.2, Gen6 payload): answered over the EU model's own answer.
  bool sample(const eu::Instruction& in, const Stage& stage) {
    Machine& m = m_;
    const uint32_t desc = in.send.desc;
    const uint32_t bti = desc & 0xFFu, sampler = (desc >> 8) & 0xFu, type = (desc >> 12) & 0xFu, mode = (desc >> 16) & 3u;
    const uint32_t mlen = (desc >> 25) & 0xFu;
    const bool header = (desc >> 19) & 1u;
    if (mode != 1) return fail("a sampler message other than SIMD8");
    if (in.src[0].file != eu::RegFile::Mrf) return fail("a Gen6 sampler payload outside the MRF");
    if (header) {
      uint32_t dw2 = 0;
      memcpy(&dw2, &m.mrf[in.src[0].nr * 32u + 8u], 4);
      if (dw2 & 0xFFFFu) return fail("texel offsets or a channel mask in the sampler header (not modelled)");
    }
    const uint32_t first = in.src[0].nr + (header ? 1u : 0u), params = mlen - (header ? 1u : 0u);
    const auto param = [&](uint32_t k, uint32_t c) -> uint32_t {
      if (k >= params || first + k >= 16) return 0;
      uint32_t v;
      memcpy(&v, &m.mrf[(first + k) * 32u + c * 4u], 4);
      return v;
    };
    Surface s;
    SamplerState ss;
    if (!surface(stage.binding_table, bti, &s)) return false;
    if (s.samples != 1) return fail("a sampler message on a multisampled surface (not modelled: the multisample load message)");
    if (type != 7 && !sampler_state(stage.samplers, sampler, &ss)) return false;
    const uint32_t n = in.exec_size, base = m.first_channel(in);
    uint32_t enabled = 0;
    for (uint32_t c = base; c < base + n; ++c) {
      bool en = in.no_mask || m.active(c);
      if (in.pred_control) en = en && (m.flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv);
      if (en) enabled |= 1u << c;
    }
    float lod[8] = {};
    if (type == 0 || type == 1) {
      // The implicit LOD from the derivatives across each subspan (channels TL, TR, BL, BR); a subspan without all four: 0.
      for (uint32_t sub = 0; sub < 2; ++sub) {
        const uint32_t c0 = 4u * sub;
        if (((enabled >> (base + c0)) & 0xFu) != 0xFu) continue;
        const float w = float(s.width), h = float(s.height);
        const float u0 = as_float(param(0, c0)), u1 = as_float(param(0, c0 + 1)), u2 = as_float(param(0, c0 + 2));
        const float v0 = as_float(param(1, c0)), v1 = as_float(param(1, c0 + 1)), v2 = as_float(param(1, c0 + 2));
        const float dudx = (u1 - u0) * w, dvdx = (v1 - v0) * h, dudy = (u2 - u0) * w, dvdy = (v2 - v0) * h;
        const float rx = sqrtf(dudx * dudx + dvdx * dvdx), ry = sqrtf(dudy * dudy + dvdy * dvdy);
        const float rho = rx > ry ? rx : ry;
        const float l = rho > 0 ? log2f(rho) : -32.0f;
        for (uint32_t k = 0; k < 4; ++k) lod[c0 + k] = l;
      }
    }
    for (uint32_t c = 0; c < n; ++c) {
      if (!((enabled >> (base + c)) & 1u)) continue;
      Vec4 out;
      switch (type) {
        case 0: case 1: case 2: {
          float l = lod[c];
          if (type == 1) l += as_float(param(4, c));
          if (type == 2) l = as_float(param(4, c));
          if (!sample_one(s, ss, as_float(param(0, c)), as_float(param(1, c)), l, &out, as_float(param(2, c)))) return false;
          break;
        }
        case 7: {
          const uint32_t level = s.min_lod + param(3, c), x = param(0, c), y = param(1, c);
          if (level > s.min_lod + s.mip_count || x >= minify(s.width, level) || y >= minify(s.height, level)) break;   // zeros
          if (!fetch_texel(s, level, x, y, &out)) return false;
          break;
        }
        default: return fail("a sampler message type the model does not have");
      }
      ++stats.samples;
      for (uint32_t k = 0; k < 4; ++k) m.set_vdword(in.dst.nr + k, c, as_bits(out.v[k]));
    }
    return true;
  }

  // ---------------------------------------------------------------- vertex fetch and the vertex stage
  bool fetch(const Element& e, uint32_t vertex, uint32_t instance, Vec4* out) {
    FormatDesc f;
    if (!describe_format(e.format, &f)) return fail("a vertex format the model does not have");
    const bool integer = integer_format(f);
    Vec4 src;
    bool needs_source = false;
    for (uint32_t k = 0; k < 4; ++k) needs_source |= e.control[k] == sst::x3d_vertex_component_control::kStoreSrc;
    if (needs_source) {
      if (e.buffer >= 33 || !buffers_[e.buffer].valid) return fail("a vertex element of an unprogrammed buffer");
      const VertexBufferState& b = buffers_[e.buffer];
      const uint32_t index = b.instance ? (b.step ? instance / b.step : 0u) : vertex;
      const uint64_t at = uint64_t(b.start) + uint64_t(index) * b.pitch + e.offset;
      const uint32_t bytes = f.bits / 8u;
      uint8_t raw[16] = {};
      // Zeros past the buffer's (inclusive) end address, or for a null buffer.
      if (!b.null && at + bytes - 1u <= uint64_t(b.end)) {
        if (!mem_.read(at, raw, bytes)) return fail("a vertex fetch outside GPU memory");
        src = decode_element(f, raw);
      }
    }
    for (uint32_t k = 0; k < 4; ++k) {
      switch (e.control[k]) {
        case sst::x3d_vertex_component_control::kNostore: out->v[k] = 0; break;
        case sst::x3d_vertex_component_control::kStoreSrc: out->v[k] = src.v[k]; break;
        case sst::x3d_vertex_component_control::kStore0: out->v[k] = 0; break;
        case sst::x3d_vertex_component_control::kStore1Fp: out->v[k] = 1.0f; break;
        case sst::x3d_vertex_component_control::kStore1Int: out->v[k] = as_float(1u); break;
        case sst::x3d_vertex_component_control::kStoreVid: out->v[k] = as_float(vertex); break;
        case sst::x3d_vertex_component_control::kStoreIid: out->v[k] = as_float(instance); break;
        default: return fail("the primitive ID component control (not modelled)");
      }
    }
    (void)integer;
    return true;
  }

  bool vertex_stage(std::vector<std::vector<Vec4>>& inputs, std::vector<Vertex>& out) {
    namespace v = cmd::x3dstate_vs;
    const uint32_t n = uint32_t(vs_.size());
    const bool enabled = n > 0 && take(vs_.data(), n, v::kEnable);
    out.assign(inputs.size(), Vertex{});
    if (!enabled) {
      for (size_t i = 0; i < inputs.size(); ++i) out[i].vue = inputs[i];
      return true;
    }
    const Kernel* k = kernel(uint64_t(instruction_base_) + offset(vs_.data(), n, v::kKernelStartPointer));
    if (!k) return false;
    if (take(vs_.data(), n, v::kStatisticsEnable)) counters[kRegVsInvocations] += inputs.size();
    const uint32_t grf = take(vs_.data(), n, v::kDispatchGrfStartRegisterForUrbData);
    const uint32_t read_offset = take(vs_.data(), n, v::kVertexUrbEntryReadOffset), read_length = take(vs_.data(), n, v::kVertexUrbEntryReadLength);
    if (take(vs_.data(), n, v::kSingleVertexDispatch)) return fail("single-vertex VS dispatch (not modelled)");
    const uint32_t consts = vs_constants_.valid ? vs_constants_.registers : 0u;
    if (grf < 1 + consts || grf + 2 * read_length > 128) return fail("the VS URB data overlaps the payload or leaves the GRF");
    Stage stage{vs_bt_, vs_samplers_};
    for (size_t first = 0; first < inputs.size(); first += 2) {
      reset_machine();
      Machine& m = m_;
      const uint32_t count = inputs.size() - first >= 2 ? 2u : 1u;
      m.dispatch = count == 2 ? 0xFFu : 0x0Fu;
      m.set_dword(0, 5, offset(vs_.data(), n, v::kScratchSpaceBasePointer));
      for (uint32_t r = 0; r < consts; ++r) {
        uint32_t d[8];
        if (!read_dwords(vs_constants_.address + 32u * r, d, 8)) return false;
        for (uint32_t i = 0; i < 8; ++i) m.set_dword(1 + r, i, d[i]);
      }
      for (uint32_t s = 0; s < 2 * read_length; ++s)
        for (uint32_t vtx = 0; vtx < count; ++vtx) {
          const std::vector<Vec4>& vue = inputs[first + vtx];
          const uint32_t slot = 2 * read_offset + s;
          for (uint32_t c = 0; c < 4; ++c) m.set_dword(grf + s, 4 * vtx + c, slot < vue.size() ? as_bits(vue[slot].v[c]) : 0u);
        }
      ++stats.vs_threads;
      if (!run_thread(*k, stage, "VS")) return false;
      for (uint32_t vtx = 0; vtx < count; ++vtx) {
        std::vector<Vec4>& vue = out[first + vtx].vue;
        for (uint32_t i = 0; i < m.urb_count; ++i) {
          if (m.urb[i].handle != 0x100u + vtx) continue;
          const uint32_t slot = m.urb[i].slot;
          if (slot >= 64) return fail("a VS URB write past slot 63");
          if (vue.size() <= slot) vue.resize(slot + 1u);
          for (uint32_t c = 0; c < 4; ++c) vue[slot].v[c] = m.urb[i].v[c];
        }
        if (vue.size() < 2) return fail("a VS thread that wrote no position");
      }
    }
    return true;
  }

  // ---------------------------------------------------------------- clip, transforms
  // False with no error: the primitive is trivially rejected. False with an error: it needs clipping the model does not have.
  bool clip_test(const Vertex* const* v, uint32_t count, bool* rejected) {
    namespace c = cmd::x3dstate_clip;
    *rejected = false;
    const uint32_t n = uint32_t(clip_.size());
    if (n == 0 || !take(clip_.data(), n, c::kClipEnable)) return true;
    const uint32_t mode = take(clip_.data(), n, c::kClipMode);
    if (mode == c::kClipMode_ClipmodeRejectAll) {
      *rejected = true;
      return true;
    }
    if (mode == c::kClipMode_ClipmodeAcceptAll) return true;
    if (mode != c::kClipMode_ClipmodeNormal) return fail("a clip mode the model does not have");
    const bool z_test = take(clip_.data(), n, c::kViewportZClipTestEnable) != 0;
    const bool d3d = take(clip_.data(), n, c::kApiMode) == c::kApiMode_ApimodeD3d;
    // Outcodes against w > 0, the z planes (when tested); x and y go to the guard band and the rasteriser's rectangles.
    uint32_t all = 0xFFu, any = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const float* p = v[i]->clip;
      uint32_t code = 0;
      code |= (p[3] <= 0.0f) ? 1u : 0u;
      code |= (p[0] < -p[3]) ? 2u : 0u;
      code |= (p[0] > p[3]) ? 4u : 0u;
      code |= (p[1] < -p[3]) ? 8u : 0u;
      code |= (p[1] > p[3]) ? 16u : 0u;
      if (z_test) {
        code |= (p[2] < (d3d ? 0.0f : -p[3])) ? 32u : 0u;
        code |= (p[2] > p[3]) ? 64u : 0u;
      }
      all &= code;
      any |= code;
    }
    if (all != 0) {
      *rejected = true;
      return true;
    }
    if (any & (1u | 32u | 64u)) return fail("a primitive that needs clipping against w or z (not modelled)");
    return true;
  }

  bool transform(Vertex& v) {
    if (v.vue.size() < 2) return fail("a VUE without a position");
    for (uint32_t c = 0; c < 4; ++c) v.clip[c] = v.vue[1].v[c];
    const uint32_t cn = uint32_t(clip_.size());
    const bool divide = !(cn != 0 && take(clip_.data(), cn, cmd::x3dstate_clip::kPerspectiveDivideDisable));
    float x = v.clip[0], y = v.clip[1], z = v.clip[2], w = v.clip[3];
    v.inv_w = 1.0f;
    if (divide) {
      if (!(w > 0.0f)) {
        v.inv_w = 0;
        return true;   // (rejected or refused by clip_test)
      }
      v.inv_w = 1.0f / w;
      x *= v.inv_w;
      y *= v.inv_w;
      z *= v.inv_w;
    }
    const uint32_t sn = uint32_t(sf_.size());
    if (sn != 0 && take(sf_.data(), sn, cmd::x3dstate_sf::kViewportTransformEnable)) {
      uint32_t vp[6];
      if (!read_dwords(uint64_t(dynamic_base_) + sf_viewport_, vp, 6)) return false;
      x = as_float(vp[0]) * x + as_float(vp[3]);
      y = as_float(vp[1]) * y + as_float(vp[4]);
      z = as_float(vp[2]) * z + as_float(vp[5]);
    }
    v.x = x + float(origin_x_);
    v.y = y + float(origin_y_);
    v.z = z;
    return true;
  }

  // ---------------------------------------------------------------- setup
  // SF output i of a vertex (the attribute swizzle of 3DSTATE_SF).
  bool sf_attribute(const Vertex& v, uint32_t i, bool back, Vec4* out) {
    namespace s = cmd::x3dstate_sf;
    namespace a = sst::sf_output_attribute_detail;
    const uint32_t n = uint32_t(sf_.size());
    const uint32_t offset_slots = 2u * take(sf_.data(), n, s::kVertexUrbEntryReadOffset);
    const uint32_t length_slots = 2u * take(sf_.data(), n, s::kVertexUrbEntryReadLength);
    uint32_t source = i, detail = 0;
    const bool swizzle = take(sf_.data(), n, s::kAttributeSwizzleEnable) != 0;
    if (swizzle) {
      if (i >= 16) return fail("an SF output past the swizzle table");
      const uint32_t dw = s::kGroupStart + i / 2u;
      detail = dw < n ? (sf_[dw] >> ((i & 1u) * 16u)) & 0xFFFFu : 0u;
      source = a::kSourceAttribute.take(detail);
      const uint32_t select = a::kSwizzleSelect.take(detail);
      if (select == a::kSwizzleSelect_InputattrFacing) source += back ? 1u : 0u;
      else if (select != a::kSwizzleSelect_Inputattr) return fail("an SF swizzle select with W (not modelled)");
    }
    const uint32_t overrides = swizzle ? (detail >> 12) & 0xFu : 0u;
    Vec4 value;
    if (overrides != 0xFu) {
      if (source >= length_slots) return fail("SF reads an attribute past its URB read length");
      const uint32_t slot = offset_slots + source;
      if (slot < v.vue.size()) value = v.vue[slot];
    }
    if (overrides) {
      const uint32_t k = a::kConstantSource.take(detail);
      Vec4 constant;
      if (k == a::kConstantSource_Const0001Float) constant.v[3] = 1.0f;
      else if (k == a::kConstantSource_Const1111Float) constant = Vec4{{1, 1, 1, 1}};
      else if (k == a::kConstantSource_PrimId) constant = Vec4{{0, 0, 0, 0}};   // (the primitive ID of the draw's primitives: 0 here)
      for (uint32_t c = 0; c < 4; ++c)
        if ((overrides >> c) & 1u) value.v[c] = constant.v[c];
    }
    *out = value;
    return true;
  }

  // ---------------------------------------------------------------- the draw
  struct Constants {
    bool valid = false;
    uint64_t address = 0;
    uint32_t registers = 0;
  };

  bool draw(const uint32_t* c, uint32_t n) {
    namespace p = cmd::x3dprimitive;
    if (media_) return fail("3DPRIMITIVE in the media pipeline");
    if (sf_.empty() || wm_.empty()) return fail("a draw before 3DSTATE_SF and 3DSTATE_WM");
    {
      // 11.4: SF and WM carry the same rasterisation mode, OFF_PIXEL for one sample; the dispatch mode PERSAMPLE for one sample (the
      // required encoding), PERPIXEL for a 4x target shaded per pixel (per-sample dispatch is not modelled).
      namespace s = cmd::x3dstate_sf;
      namespace w = cmd::x3dstate_wm;
      const uint32_t mode = sf_field(s::kMultisampleRasterizationMode);
      if (mode != wm_field(w::kMultisampleRasterizationMode)) return fail("SF and WM disagree on the multisample rasterisation mode (11.4)");
      if (mode != s::kMultisampleRasterizationMode_MsrastmodeOffPixel && mode != s::kMultisampleRasterizationMode_MsrastmodeOnPattern)
        return fail("a multisample rasterisation mode other than OFF_PIXEL and ON_PATTERN (not modelled)");
      const uint32_t dispatch = wm_field(w::kMultisampleDispatchMode);
      if (ms_samples_ == 1) {
        if (mode != s::kMultisampleRasterizationMode_MsrastmodeOffPixel) return fail("ON_PATTERN with one sample (11.4: OFF_PIXEL)");
        if (dispatch != w::kMultisampleDispatchMode_MsdispmodePersample) return fail("PERPIXEL dispatch with one sample (11.4: PERSAMPLE)");
      } else {
        if (dispatch != w::kMultisampleDispatchMode_MsdispmodePerpixel) return fail("per-sample dispatch (not modelled)");
        if (wm_field(w::kBarycentricInterpolationMode) & 0x36u) return fail("centroid or sample barycentrics on a multisampled draw (not modelled)");
        if (wm_field(w::kPositionXyOffsetSelect) != w::kPositionXyOffsetSelect_PosoffsetNone) return fail("a position offset (not modelled)");
        ++stats.multisampled_draws;
      }
      if (!depth_null_ && ms_samples_ == 4 && depth_lod_ != 0) return fail("a multisampled depth buffer with a LOD (9.8: single level)");
    }
    const uint32_t topology = take(c, n, p::kPrimitiveTopologyType);
    const bool random = take(c, n, p::kVertexAccessType) == p::kVertexAccessType_Random;
    const uint32_t count = take(c, n, p::kVertexCountPerInstance), start = take(c, n, p::kStartVertexLocation);
    const uint32_t instances = take(c, n, p::kInstanceCount), first_instance = take(c, n, p::kStartInstanceLocation);
    const int32_t base_vertex = int32_t(take(c, n, p::kBaseVertexLocation));
    if (instances == 0) return fail("an instance count of 0");
    ++stats.draws;
    if (vf_statistics_) {
      namespace t = sst::x3d_prim_topo_type;
      uint64_t prims = 0;
      switch (topology) {
        case t::kPointlist: prims = count; break;
        case t::kLinelist: prims = count / 2; break;
        case t::kLinestrip: prims = count >= 2 ? count - 1 : 0; break;
        case t::kTrilist: case t::kRectlist: prims = count / 3; break;
        case t::kTristrip: case t::kTrifan: prims = count >= 3 ? count - 2 : 0; break;
        default: break;
      }
      counters[kRegIaVertices] += uint64_t(count) * instances;
      counters[kRegIaPrimitives] += prims * instances;
    }
    for (uint32_t inst = 0; inst < instances; ++inst) {
      std::vector<std::vector<Vec4>> fetched(count);
      for (uint32_t k = 0; k < count; ++k) {
        uint32_t vertex = start + k;
        if (random) {
          const uint32_t bytes = index_format_ == 0 ? 1u : (index_format_ == 1 ? 2u : 4u);
          const uint64_t at = uint64_t(index_start_) + uint64_t(start + k) * bytes;
          uint32_t index = 0;
          if (at + bytes - 1u <= uint64_t(index_end_) && !mem_.read(at, &index, bytes)) return fail("an index outside GPU memory");
          vertex = uint32_t(int64_t(index) + base_vertex);
        }
        fetched[k].resize(elements_.size());
        for (size_t e = 0; e < elements_.size(); ++e)
          if (!fetch(elements_[e], vertex, first_instance + inst, &fetched[k][e])) return false;
      }
      std::vector<Vertex> verts;
      if (!vertex_stage(fetched, verts)) return false;
      if (gs_enabled_) {
        if (!geometry_stage(topology, verts)) return false;
        continue;
      }
      for (Vertex& v : verts)
        if (!transform(v)) return false;
      if (!assemble(topology, verts)) return false;
    }
    return true;
  }

  // ---------------------------------------------------------------- the geometry stage (11.8)
  // The GS binding table's buffer surfaces and GPU memory, for the thread model's streamed vertex buffer writes.
  class SvbTargets final : public fake_gen6_gs::SvbTargets {
   public:
    explicit SvbTargets(Pipeline& p) : p_(p) {}
    bool surface(uint32_t binding, fake_gen6_gs::SvbSurface* out) override {
      namespace r = sst::render_surface_state;
      uint32_t entry = 0, d[4] = {};
      if (!p_.read32(uint64_t(p_.surface_base_) + p_.gs_bt_ + 4u * binding, &entry)) return false;
      if (!p_.read_dwords(uint64_t(p_.surface_base_) + (entry & ~31u), d, 4)) return false;
      if (r::kSurfaceType.take(d[0]) != r::kSurfaceType_SurftypeBuffer) return false;
      uint32_t components = 0;
      switch (r::kSurfaceFormat.take(d[0])) {
        case fmt::kR32Float: components = 1; break;
        case fmt::kR32g32Float: components = 2; break;
        case fmt::kR32g32b32Float: components = 3; break;
        case fmt::kR32g32b32a32Float: components = 4; break;
        default: return false;
      }
      out->base = d[1];
      out->entries = (r::kWidth.take(d[2]) | r::kHeight.take(d[2]) << 7 | r::kDepth.take(d[3]) << 20) + 1u;
      out->pitch = r::kSurfacePitch.take(d[3]) + 1u;
      out->components = components;
      ++p_.stats.svb_surface_reads;
      return true;
    }
    bool write(uint64_t address, const void* data, uint32_t bytes) override {
      ++p_.stats.svb_writes;
      return p_.mem_.write(address, data, bytes);
    }

   private:
    Pipeline& p_;
  };

  bool geometry_stage(uint32_t topology, std::vector<Vertex>& verts) {
    namespace g = cmd::x3dstate_gs;
    namespace t = sst::x3d_prim_topo_type;
    const uint32_t n = uint32_t(gs_.size());
    auto field = [&](cmd::Field f) { return take(gs_.data(), n, f); };
    uint32_t per = 0;
    switch (topology) {
      case t::kPointlist: per = 1; break;
      case t::kLinelist: per = 2; break;
      case t::kTrilist: per = 3; break;
      default: return fail("a strip, fan or rectangle into the geometry stage (not modelled)");
    }
    if (!field(g::kSingleProgramFlow) || !field(g::kVectorMaskEnable)) return fail("a GS without single program flow and vector mask enable (11.8)");
    if (field(g::kVertexUrbEntryReadOffset) != 0) return fail("a GS URB read offset (not modelled)");
    const uint32_t read_length = field(g::kVertexUrbEntryReadLength), grf = field(g::kDispatchGrfStartRegisterForUrbData);
    const bool svbi = field(g::kSvbiPayloadEnable) != 0;
    if (read_length == 0) return fail("a GS read length of 0");
    if (svbi && grf < 2) return fail("the SVBI payload in r1 under the GS URB data");
    const Kernel* k = kernel(uint64_t(instruction_base_) + offset(gs_.data(), n, g::kKernelStartPointer));
    if (!k) return false;
    SvbTargets targets(*this);
    for (uint32_t first = 0; first + per <= verts.size(); first += per) {
      fake_gen6_gs::GsPayload payload;
      payload.r0_dw2 = topology;
      payload.svbi_enabled = svbi;
      for (uint32_t i = 0; i < 4; ++i) payload.svbi[i] = svbi_[i];
      payload.max_index = svbi_max_[0];
      payload.grf_start = grf;
      payload.read_length = read_length;
      for (uint32_t v = 0; v < per; ++v) {
        std::vector<uint32_t> d;
        for (const Vec4& slot : verts[first + v].vue)
          for (uint32_t c = 0; c < 4; ++c) d.push_back(as_bits(slot.v[c]));
        payload.vertices.push_back(d);
      }
      ++stats.gs_threads;
      if (!gs_.empty() && field(g::kStatisticsEnable)) counters[kRegGsInvocations] += 1;
      if (!gs_thread_.run(k->code, payload, targets)) return fail("GS: " + gs_thread_.error);
      if (svbi && field(g::kSoStatisticsEnable)) {
        counters[kRegSoPrimStorageNeeded] += 1;
        const uint32_t step = field(g::kSvbiPostIncrementEnable) ? field(g::kSvbiPostIncrementValue) : 0u;
        if (uint64_t(svbi_[0]) + step <= svbi_max_[0]) counters[kRegSoNumPrimsWritten] += 1;
      }
      if (svbi && field(g::kSvbiPostIncrementEnable)) svbi_[0] += field(g::kSvbiPostIncrementValue);
      // The completed entries: rows to slots, primitives from their start and end bits, assembled as the topology of DW2.
      std::vector<Vertex> out;
      uint32_t out_topology = 0;
      bool open = false;
      for (const fake_gen6_gs::OutputVertex& o : gs_thread_.outputs) {
        Vertex v;
        v.vue.resize(o.rows.size() / 4u);
        for (size_t i = 0; i < v.vue.size(); ++i)
          for (uint32_t c = 0; c < 4; ++c) v.vue[i].v[c] = as_float(o.rows[i * 4u + c]);
        if (v.vue.size() < 2) return fail("a GS output vertex without a position");
        const bool start = (o.dw2 >> 1) & 1u, end = o.dw2 & 1u;
        if (start) {
          if (open) return fail("a GS primitive started inside another");
          open = true;
          out.clear();
          out_topology = (o.dw2 >> 2) & 0x1Fu;
        }
        if (!open) return fail("a GS output vertex outside a primitive");
        out.push_back(v);
        if (end) {
          open = false;
          if (!gs_.empty() && field(g::kStatisticsEnable)) counters[kRegGsPrimitives] += 1;
          for (Vertex& x : out)
            if (!transform(x)) return false;
          if (!assemble(out_topology, out)) return false;
        }
      }
      if (open) return fail("a GS thread ended with its primitive open");
    }
    return true;
  }

  uint32_t sf_field(cmd::Field f) const { return take(sf_.data(), uint32_t(sf_.size()), f); }
  uint32_t wm_field(cmd::Field f) const { return take(wm_.data(), uint32_t(wm_.size()), f); }

  bool assemble(uint32_t topology, std::vector<Vertex>& v) {
    namespace t = sst::x3d_prim_topo_type;
    namespace s = cmd::x3dstate_sf;
    const uint32_t n = uint32_t(v.size());
    const uint32_t tri_pv = sf_field(s::kTriangleStripListProvokingVertexSelect), fan_pv = sf_field(s::kTriangleFanProvokingVertexSelect);
    const uint32_t line_pv = sf_field(s::kLineStripListProvokingVertexSelect);
    switch (topology) {
      case t::kPointlist:
        for (uint32_t i = 0; i < n; ++i)
          if (!primitive(1, &v[i], nullptr, nullptr, 0, false)) return false;
        return true;
      case t::kLinelist:
        for (uint32_t i = 0; i + 1 < n; i += 2)
          if (!primitive(2, &v[i], &v[i + 1], nullptr, line_pv, false)) return false;
        return true;
      case t::kLinestrip:
        for (uint32_t i = 0; i + 1 < n; ++i)
          if (!primitive(2, &v[i], &v[i + 1], nullptr, line_pv, false)) return false;
        return true;
      case t::kTrilist:
        for (uint32_t i = 0; i + 2 < n; i += 3)
          if (!primitive(3, &v[i], &v[i + 1], &v[i + 2], tri_pv, false)) return false;
        return true;
      case t::kTristrip:
        for (uint32_t i = 0; i + 2 < n; ++i) {
          // Odd triangles swap their first two vertices so that every triangle keeps the strip's winding.
          const bool odd = i & 1u;
          if (!primitive(3, &v[odd ? i + 1 : i], &v[odd ? i : i + 1], &v[i + 2], tri_pv, false)) return false;
        }
        return true;
      case t::kTrifan:
        for (uint32_t i = 1; i + 1 < n; ++i)
          if (!primitive(3, &v[0], &v[i], &v[i + 1], fan_pv, false)) return false;
        return true;
      case t::kRectlist:
        for (uint32_t i = 0; i + 2 < n; i += 3)
          if (!primitive(3, &v[i], &v[i + 1], &v[i + 2], tri_pv, true)) return false;
        return true;
      default: return fail("a topology the model does not have");
    }
  }

  struct Box {
    int32_t x0, y0, x1, y1;   // inclusive
  };
  bool raster_box(Box* b) {
    b->x0 = int32_t(rect_x0_);
    b->y0 = int32_t(rect_y0_);
    b->x1 = int32_t(rect_x1_);
    b->y1 = int32_t(rect_y1_);
    if (sf_field(cmd::x3dstate_sf::kScissorRectangleEnable)) {
      uint32_t r[2];
      if (!read_dwords(uint64_t(dynamic_base_) + scissor_, r, 2)) return false;
      namespace sr = sst::scissor_rect;
      const int32_t sx0 = int32_t(sr::kScissorRectangleXMin.take(r[0])), sy0 = int32_t(sr::kScissorRectangleYMin.take(r[0]));
      const int32_t sx1 = int32_t(sr::kScissorRectangleXMax.take(r[1])), sy1 = int32_t(sr::kScissorRectangleYMax.take(r[1]));
      b->x0 = sx0 > b->x0 ? sx0 : b->x0;
      b->y0 = sy0 > b->y0 ? sy0 : b->y0;
      b->x1 = sx1 < b->x1 ? sx1 : b->x1;
      b->y1 = sy1 < b->y1 ? sy1 : b->y1;
    }
    return true;
  }

  // One primitive of 1, 2 or 3 vertices: setup, rasterisation, pixels.
  bool primitive(uint32_t count, Vertex* a, Vertex* b, Vertex* c, uint32_t provoking, bool rect) {
    namespace s = cmd::x3dstate_sf;
    namespace w = cmd::x3dstate_wm;
    ++stats.primitives;
    Vertex* v[3] = {a, b, c};
    bool rejected = false;
    if (!rect && !clip_test(v, count, &rejected)) return false;
    const bool clip_statistics = !clip_.empty() && take(clip_.data(), uint32_t(clip_.size()), cmd::x3dstate_clip::kStatisticsEnable);
    if (clip_statistics) {
      ++counters[kRegClInvocations];
      if (!rejected) ++counters[kRegClPrimitives];
    }
    if (rejected) return true;
    // Culling and the facing of triangles: the winding as the vertices appear in window coordinates (y down).
    bool back = false;
    float area = 0;
    if (count == 3) {
      area = (v[1]->x - v[0]->x) * (v[2]->y - v[0]->y) - (v[2]->x - v[0]->x) * (v[1]->y - v[0]->y);
      if (area == 0.0f) return true;
      const bool clockwise = area > 0.0f;   // y down: a positive cross product turns clockwise on the target
      const bool front_ccw = sf_field(s::kFrontWinding) == s::kFrontWinding_FrontwindingCcw;
      back = clockwise == front_ccw;
      if (!rect) {
        if (sf_field(s::kFrontfaceFillMode) != s::kFrontfaceFillMode_Solid || sf_field(s::kBackfaceFillMode) != s::kBackfaceFillMode_Solid)
          return fail("wireframe or point fill modes (not modelled)");
        const uint32_t cull = sf_field(s::kCullMode);
        if (cull == s::kCullMode_Both || (cull == s::kCullMode_Front && !back) || (cull == s::kCullMode_Back && back)) {
          ++stats.culled;
          return true;
        }
      } else {
        back = false;
      }
      if (sf_field(s::kGlobalDepthOffsetEnableSolid)) return fail("depth offset (not modelled)");
    }
    // The setup data of each SF output: per vertex values, the flat ones from the provoking vertex.
    const uint32_t outputs = sf_field(s::kNumberOfSfOutputAttributes);
    if (outputs != wm_field(w::kNumberOfSfOutputAttributes)) return fail("SF and WM disagree on the number of attributes");
    const uint32_t flats = sf_field(s::kConstantInterpolationEnable);
    std::vector<Attribute> attrs(outputs);
    for (uint32_t i = 0; i < outputs; ++i)
      for (uint32_t k = 0; k < count; ++k)
        if (!sf_attribute(*v[k], i, back, &attrs[i].value[k])) return false;
    const uint32_t pv = provoking < count ? provoking : 0u;
    Box box;
    if (!raster_box(&box)) return false;
    Raster r;
    r.count = count;
    r.back = back;
    r.flats = flats;
    r.provoking = pv;
    r.attrs = &attrs;
    for (uint32_t k = 0; k < count; ++k) r.v[k] = v[k];
    if (count == 3) return rasterize_triangle(r, box, rect);
    if (count == 2) return rasterize_line(r, box);
    return rasterize_point(r, box);
  }

  struct Raster {
    uint32_t count = 3, flats = 0, provoking = 0;
    bool back = false;
    const Vertex* v[3] = {};
    const std::vector<Attribute>* attrs = nullptr;
  };
  // Per pixel: the linear (screen) weights of the primitive's vertices at the centre, the samples it covers (bit s: sample s; 1 with
  // one sample) and the depth of the primitive at each.
  struct Covered {
    int32_t x = 0, y = 0;
    float l[3] = {};
    uint32_t coverage = 1;
    float z[4] = {};
  };
  uint32_t all_samples() const { return (1u << ms_samples_) - 1u; }
  bool on_pattern() const { return ms_samples_ == 4 && sf_field(cmd::x3dstate_sf::kMultisampleRasterizationMode) == cmd::x3dstate_sf::kMultisampleRasterizationMode_MsrastmodeOnPattern; }
  // A pixel all or nothing by its centre: every sample covered, at the centre's depth.
  void cover_whole(const Raster& r, Covered* cv) const {
    cv->coverage = all_samples();
    float z = 0;
    for (uint32_t k = 0; k < r.count; ++k) z += cv->l[k] * r.v[k]->z;
    for (float& v : cv->z) v = z;
  }

  bool rasterize_triangle(const Raster& r, const Box& box, bool rect) {
    const Vertex& a = *r.v[0];
    const Vertex& b = *r.v[1];
    const Vertex& c = *r.v[2];
    const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    std::vector<Covered> pixels;
    float minx = a.x, maxx = a.x, miny = a.y, maxy = a.y;
    for (const Vertex* p : r.v) {
      minx = p->x < minx ? p->x : minx;
      maxx = p->x > maxx ? p->x : maxx;
      miny = p->y < miny ? p->y : miny;
      maxy = p->y > maxy ? p->y : maxy;
    }
    if (rect) {
      // RECTLIST (11.10): the vertices (x1, y1), (x0, y1), (x0, y0); the rectangle they span, the attributes extended over it.
      maxx = a.x;
      minx = b.x;
      maxy = a.y;
      miny = c.y;
      if (minx > maxx || miny > maxy) return fail("a RECTLIST rectangle in the wrong vertex order");
    }
    int32_t x0 = int32_t(floorf(minx)) - 1, x1 = int32_t(ceilf(maxx)) + 1, y0 = int32_t(floorf(miny)) - 1, y1 = int32_t(ceilf(maxy)) + 1;
    x0 = x0 > box.x0 ? x0 : box.x0;
    y0 = y0 > box.y0 ? y0 : box.y0;
    x1 = x1 < box.x1 ? x1 : box.x1;
    y1 = y1 < box.y1 ? y1 : box.y1;
    // Edge functions positive inside, whatever the winding; the top-left rule for centres (and samples) on an edge.
    const Vertex* e[3] = {r.v[0], r.v[1], r.v[2]};
    const float sign = area > 0 ? 1.0f : -1.0f;
    const auto edges = [&](float px, float py, float (&l)[3]) {
      bool inside = true;
      for (uint32_t k = 0; k < 3; ++k) {
        const Vertex& p = *e[(k + 1) % 3];
        const Vertex& q = *e[(k + 2) % 3];
        // The edge opposite vertex k, oriented so that the inside is positive.
        const float dx = (q.x - p.x) * sign, dy = (q.y - p.y) * sign;
        const float f = dx * (py - p.y) - dy * (px - p.x);
        l[k] = f;
        const bool top_left = (dy == 0.0f && dx > 0.0f) || dy < 0.0f;
        if (!rect) inside = inside && (f > 0.0f || (f == 0.0f && top_left));
      }
      if (rect) inside = px >= minx && px < maxx && py >= miny && py < maxy;
      const float total = l[0] + l[1] + l[2];
      for (float& w : l) w /= total;
      return inside;
    };
    const bool pattern = on_pattern();
    for (int32_t y = y0; y <= y1; ++y)
      for (int32_t x = x0; x <= x1; ++x) {
        Covered cv;
        cv.x = x;
        cv.y = y;
        const bool centre = edges(float(x) + 0.5f, float(y) + 0.5f, cv.l);
        if (!pattern) {
          if (!centre) continue;
          cover_whole(r, &cv);
        } else {
          // ON_PATTERN: the samples at 3DSTATE_MULTISAMPLE's positions, each with the primitive's depth there.
          cv.coverage = 0;
          for (uint32_t s = 0; s < 4; ++s) {
            float l[3];
            if (!edges(float(x) + ms_x_[s], float(y) + ms_y_[s], l)) continue;
            cv.coverage |= 1u << s;
            cv.z[s] = l[0] * a.z + l[1] * b.z + l[2] * c.z;
          }
          if (cv.coverage == 0) continue;
        }
        pixels.push_back(cv);
      }
    return shade(r, pixels);
  }

  bool rasterize_line(const Raster& r, const Box& box) {
    const Vertex& a = *r.v[0];
    const Vertex& b = *r.v[1];
    const float dx = b.x - a.x, dy = b.y - a.y;
    if (dx == 0 && dy == 0) return true;
    if (sf_field(cmd::x3dstate_sf::kLastPixelEnable)) return fail("the last pixel of lines (not modelled)");
    if (sf_field(cmd::x3dstate_sf::kAntialiasingEnable)) return fail("antialiased lines (not modelled)");
    if (on_pattern()) return fail("multisampled lines (ON_PATTERN, not modelled)");
    const bool xmajor = fabsf(dx) >= fabsf(dy);
    std::vector<Covered> pixels;
    // A one-pixel-wide parallelogram along the major axis: the centres in [start, end) of the major axis whose minor distance from
    // the line is below half a pixel.
    for (int32_t y = box.y0; y <= box.y1; ++y)
      for (int32_t x = box.x0; x <= box.x1; ++x) {
        const float px = float(x) + 0.5f, py = float(y) + 0.5f;
        const float t = xmajor ? (px - a.x) / dx : (py - a.y) / dy;
        if (!(t >= 0.0f && t < 1.0f)) continue;
        const float minor = xmajor ? (a.y + t * dy) - py : (a.x + t * dx) - px;
        if (!(minor > -0.5f && minor <= 0.5f)) continue;
        Covered cv;
        cv.x = x;
        cv.y = y;
        cv.l[0] = 1.0f - t;
        cv.l[1] = t;
        cover_whole(r, &cv);
        pixels.push_back(cv);
      }
    return shade(r, pixels);
  }

  bool rasterize_point(const Raster& r, const Box& box) {
    namespace s = cmd::x3dstate_sf;
    const Vertex& a = *r.v[0];
    float width = float(sf_field(s::kPointWidth)) / 8.0f;
    if (sf_field(s::kPointWidthSource) == s::kPointWidthSource_Vertex) width = a.vue.empty() ? 1.0f : a.vue[0].v[3];
    if (!(width > 0)) return true;
    if (on_pattern()) return fail("multisampled points (ON_PATTERN, not modelled)");
    std::vector<Covered> pixels;
    const float x0 = a.x - width / 2, x1 = a.x + width / 2, y0 = a.y - width / 2, y1 = a.y + width / 2;
    for (int32_t y = box.y0; y <= box.y1; ++y)
      for (int32_t x = box.x0; x <= box.x1; ++x) {
        const float px = float(x) + 0.5f, py = float(y) + 0.5f;
        if (!(px >= x0 && px < x1 && py >= y0 && py < y1)) continue;
        Covered cv;
        cv.x = x;
        cv.y = y;
        cv.l[0] = 1.0f;
        cover_whole(r, &cv);
        pixels.push_back(cv);
      }
    return shade(r, pixels);
  }

  // ---------------------------------------------------------------- depth
  DepthStore* depth_store() {
    if (depth_null_) return nullptr;
    if (depth_lod_ != 0) {
      fail("a depth buffer LOD other than 0 (not modelled)");
      return nullptr;
    }
    DepthStore& d = depth_[depth_address_];
    if (d.width != depth_width_ || d.height != depth_height_ || d.samples != ms_samples_) {
      d.width = depth_width_;
      d.height = depth_height_;
      d.samples = ms_samples_;
      d.values.assign(size_t(d.width) * d.height * d.samples, NAN);
    }
    return &d;
  }
  float quantize_depth(float z) const {
    namespace d = cmd::x3dstate_depth_buffer;
    if (depth_format_ == d::kSurfaceFormat_D16Unorm) return floorf(clamp01(z) * 65535.0f + 0.5f) / 65535.0f;
    if (depth_format_ == d::kSurfaceFormat_D24UnormX8Uint || depth_format_ == d::kSurfaceFormat_D24UnormS8Uint)
      return float(double(floorf(clamp01(z) * 16777215.0f + 0.5f)) / 16777215.0);
    return z;
  }
  static bool compare(uint32_t f, float src, float dst) {
    switch (f) {
      case 0: return true;   // always
      case 1: return false;  // never
      case 2: return src < dst;
      case 3: return src == dst;
      case 4: return src <= dst;
      case 5: return src > dst;
      case 6: return src != dst;
      case 7: return src >= dst;
    }
    return false;
  }
  struct StencilFace {
    uint32_t function = 0, fail = 0, depth_fail = 0, pass = 0, test_mask = 0xFF, write_mask = 0xFF, reference = 0;
  };
  struct DepthState {
    bool test = false, write = false;
    uint32_t function = 0;
    float min = 0, max = 1;
    bool stencil_test = false, stencil_write = false;
    StencilFace front, back;   // back: the front's unless double-sided
  };
  bool depth_state(DepthState* out) {
    namespace ds = sst::depth_stencil_state;
    uint32_t d[3];
    if (!read_dwords(uint64_t(dynamic_base_) + depth_stencil_, d, 3)) return false;
    out->stencil_test = ds::kStencilTestEnable.take(d[0]) != 0;
    out->stencil_write = ds::kStencilBufferWriteEnable.take(d[0]) != 0;
    if (out->stencil_test || out->stencil_write) {
      if (!separate_stencil_ || stencil_address_ == 0) return fail("stencil without a separate stencil buffer (11.7)");
      uint32_t calc = 0;
      if (!read_dwords(uint64_t(dynamic_base_) + color_calc_, &calc, 1)) return false;
      StencilFace& f = out->front;
      f.function = ds::kStencilTestFunction.take(d[0]);
      f.fail = ds::kStencilFailOp.take(d[0]);
      f.depth_fail = ds::kStencilPassDepthFailOp.take(d[0]);
      f.pass = ds::kStencilPassDepthPassOp.take(d[0]);
      f.test_mask = ds::kStencilTestMask.take(d[1]);
      f.write_mask = ds::kStencilWriteMask.take(d[1]);
      f.reference = sst::color_calc_state::kStencilReferenceValue.take(calc);
      out->back = f;
      if (ds::kDoubleSidedStencilEnable.take(d[0])) {
        StencilFace& b = out->back;
        b.function = ds::kBackfaceStencilTestFunction.take(d[0]);
        b.fail = ds::kBackfaceStencilFailOp.take(d[0]);
        b.depth_fail = ds::kBackfaceStencilPassDepthFailOp.take(d[0]);
        b.pass = ds::kBackfaceStencilPassDepthPassOp.take(d[0]);
        b.test_mask = ds::kBackfaceStencilTestMask.take(d[1]);
        b.write_mask = ds::kBackfaceStencilWriteMask.take(d[1]);
        b.reference = sst::color_calc_state::kBackfaceStencilReferenceValue.take(calc);
      }
    }
    out->test = ds::kDepthTestEnable.take(d[2]) != 0;
    out->write = ds::kDepthBufferWriteEnable.take(d[2]) != 0;
    out->function = ds::kDepthTestFunction.take(d[2]);
    uint32_t cc[2];
    if (!read_dwords(uint64_t(dynamic_base_) + cc_viewport_, cc, 2)) return false;
    out->min = as_float(cc[0]);
    out->max = as_float(cc[1]);
    return true;
  }
  // 3D_Stencil_Operation on an 8-bit value.
  static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t reference) {
    switch (op) {
      case 0: return s;                          // KEEP
      case 1: return 0;                          // ZERO
      case 2: return reference & 0xFFu;          // REPLACE
      case 3: return s < 255u ? s + 1u : 255u;   // INCRSAT
      case 4: return s > 0u ? s - 1u : 0u;       // DECRSAT
      case 5: return (s + 1u) & 0xFFu;           // INCR (wraps)
      case 6: return (s - 1u) & 0xFFu;           // DECR (wraps)
      case 7: return ~s & 0xFFu;                 // INVERT
    }
    return s;
  }
  // The stencil and depth tests of sample `sample` of one pixel (stencil first, 11.7), and with `write` their writes: the stencil
  // operation of the outcome (stencil fail, depth fail, both pass) under the write mask, and the depth of a sample that passed. True
  // when it passes both.
  bool depth_pass(DepthStore* store, const DepthState& ds, int32_t x, int32_t y, uint32_t sample, float z, bool write, bool back = false) {
    if (x < 0 || y < 0 || uint32_t(x) >= depth_width_ || uint32_t(y) >= depth_height_) return true;
    uint8_t s = 0;
    uint64_t s_address = 0;
    const StencilFace& f = back ? ds.back : ds.front;
    if (ds.stencil_test || ds.stencil_write) {
      uint32_t sx = uint32_t(x), sy = uint32_t(y);
      if (ms_samples_ == 4) ims_position(uint32_t(x), uint32_t(y), sample, &sx, &sy);
      s_address = w_tiled_address(stencil_address_, stencil_pitch_, sx, sy, swizzle);
      if (!mem_.read(s_address, &s, 1)) return fail("a stencil access outside GPU memory");
    }
    auto stencil_write = [&](uint32_t op) {
      if (!write || !ds.stencil_write) return;
      const uint32_t v = stencil_op(op, s, f.reference);
      const uint8_t out = uint8_t((s & ~f.write_mask) | (v & f.write_mask));
      if (!mem_.write(s_address, &out, 1)) fail("a stencil access outside GPU memory");
    };
    if (ds.stencil_test && !compare(f.function, float(f.reference & f.test_mask), float(s & f.test_mask))) {
      stats.stencil_failed += write;
      stencil_write(f.fail);
      return false;
    }
    if (store != nullptr && uint32_t(x) < store->width && uint32_t(y) < store->height) {
      z = z < ds.min ? ds.min : (z > ds.max ? ds.max : z);
      z = quantize_depth(z);
      float& dst = store->values[(size_t(y) * store->width + uint32_t(x)) * store->samples + (sample < store->samples ? sample : 0u)];
      if (ds.test && !compare(ds.function, z, dst)) {
        stats.depth_failed += write;
        stencil_write(f.depth_fail);
        return false;
      }
      if (write && ds.write) dst = z;
    }
    stencil_write(f.pass);
    return true;
  }

  // ---------------------------------------------------------------- the pixel stage
  float interpolated_z(const Raster& r, const Covered& p) const {
    float z = 0;
    for (uint32_t k = 0; k < r.count; ++k) z += p.l[k] * r.v[k]->z;
    return z;
  }
  static uint32_t popcount(uint32_t v) { return uint32_t(__builtin_popcount(v)); }

  bool shade(const Raster& r, std::vector<Covered>& pixels) {
    namespace w = cmd::x3dstate_wm;
    if (pixels.empty()) return true;
    DepthState ds;
    if (!depth_state(&ds)) return false;
    DepthStore* store = depth_store();
    // 3DSTATE_SAMPLE_MASK: the samples a draw may reach.
    for (Covered& p : pixels) p.coverage &= sample_mask_ & all_samples();
    // HiZ operations (11.7): the depth clear writes the clear value; the resolves leave the logical depth as it is.
    if (wm_field(w::kDepthBufferClear) || wm_field(w::kDepthBufferResolveEnable) || wm_field(w::kHierarchicalDepthBufferResolveEnable)) {
      if (store == nullptr) return fail("a HiZ operation without a depth buffer");
      if (wm_field(w::kDepthBufferClear)) {
        if (!clear_valid_) return fail("a depth clear without CLEAR_PARAMS");
        namespace d = cmd::x3dstate_depth_buffer;
        const float value = depth_format_ == d::kSurfaceFormat_D32Float ? as_float(clear_value_)
                            : depth_format_ == d::kSurfaceFormat_D16Unorm ? float(clear_value_ & 0xFFFFu) / 65535.0f
                                                                          : float(double(clear_value_ & 0xFFFFFFu) / 16777215.0);
        for (const Covered& p : pixels) {
          if (uint32_t(p.x) >= store->width || uint32_t(p.y) >= store->height) continue;
          for (uint32_t s = 0; s < store->samples; ++s)
            if ((p.coverage >> s) & 1u) store->values[(size_t(p.y) * store->width + uint32_t(p.x)) * store->samples + s] = value;
        }
        ++stats.hiz_clears;
      }
      if (wm_field(w::kDepthBufferResolveEnable)) {
        // The depth resolve writes the true depth into the buffer's memory (11.7): only after it does a texture read of the buffer see
        // what was drawn. The model's buffer memory is otherwise left as it was (HiZ keeps the values the hardware has not written).
        namespace d = cmd::x3dstate_depth_buffer;
        if (depth_format_ != d::kSurfaceFormat_D32Float || !depth_tiled_y_) return fail("a depth resolve of a buffer the model does not lay out");
        // (A 4x buffer: each sample at its interleaved position of the 2W x 2H memory, 9.8 and 11.11.)
        for (const Covered& p : pixels) {
          if (uint32_t(p.x) >= store->width || uint32_t(p.y) >= store->height) continue;
          for (uint32_t s = 0; s < store->samples; ++s) {
            uint32_t mx = uint32_t(p.x), my = uint32_t(p.y);
            if (store->samples == 4) ims_position(uint32_t(p.x), uint32_t(p.y), s, &mx, &my);
            const uint32_t bits = as_bits(store->values[(size_t(p.y) * store->width + uint32_t(p.x)) * store->samples + s]);
            if (!mem_.write(tiled_address(depth_address_, depth_pitch_, true, true, mx * 4u, my, swizzle), &bits, 4))
              return fail("a depth resolve outside GPU memory");
          }
        }
        ++stats.depth_resolves;
      }
      if (wm_field(w::kHierarchicalDepthBufferResolveEnable)) {
        // The HiZ resolve rebuilds HiZ from the depth buffer's memory (11.7): what software wrote there without HiZ (a copy through a
        // render-target view of the memory) becomes the depth the tests see. Before it, the model's logical depth is what HiZ and the
        // stale memory together held.
        namespace d = cmd::x3dstate_depth_buffer;
        if (depth_format_ != d::kSurfaceFormat_D32Float || !depth_tiled_y_) return fail("a HiZ resolve of a buffer the model does not lay out");
        for (const Covered& p : pixels) {
          if (uint32_t(p.x) >= store->width || uint32_t(p.y) >= store->height) continue;
          for (uint32_t s = 0; s < store->samples; ++s) {
            uint32_t mx = uint32_t(p.x), my = uint32_t(p.y);
            if (store->samples == 4) ims_position(uint32_t(p.x), uint32_t(p.y), s, &mx, &my);
            uint32_t bits = 0;
            if (!mem_.read(tiled_address(depth_address_, depth_pitch_, true, true, mx * 4u, my, swizzle), &bits, 4))
              return fail("a HiZ resolve outside GPU memory");
            store->values[(size_t(p.y) * store->width + uint32_t(p.x)) * store->samples + s] = as_float(bits);
          }
        }
        ++stats.hiz_resolves;
      }
      return true;
    }
    const bool dispatch = wm_field(w::kThreadDispatchEnable) != 0;
    const bool kills = wm_field(w::kPixelShaderKillsPixel) != 0, computed = wm_field(w::kPixelShaderComputedDepth) != 0;
    if (wm_field(w::kLineStippleEnable) || wm_field(w::kPolygonStippleEnable)) return fail("stipples (not modelled)");
    if (wm_field(w::kDualSourceBlendEnable) || wm_field(w::kOmaskPresentToRendertarget)) return fail("dual-source blending or oMask (not modelled)");
    const bool early = !kills && !computed;
    // Early depth: the samples that fail never reach the kernel, and a pixel none of whose samples passes is not shaded.
    std::map<uint64_t, Covered> lit;   // by (y, x): raster order
    uint64_t passed = 0;
    for (Covered p : pixels) {
      if (p.coverage == 0) continue;
      if (early) {
        for (uint32_t s = 0; s < ms_samples_; ++s)
          if (((p.coverage >> s) & 1u) && !depth_pass(store, ds, p.x, p.y, s, p.z[s], true, r.back)) p.coverage &= ~(1u << s);
        if (p.coverage == 0) continue;
      }
      if (p.x < 0 || p.y < 0) continue;
      passed += popcount(p.coverage);
      lit[(uint64_t(uint32_t(p.y)) << 32) | uint32_t(p.x)] = p;
    }
    // (Early depth: what passed is counted now, one per sample (PS_DEPTH_COUNT, 5); the kernel cannot discard it.)
    if (early) counters[kRegPsDepth] += passed;
    if (!dispatch) {
      if (!early)
        for (const auto& [key, p] : lit)
          for (uint32_t s = 0; s < ms_samples_; ++s)
            if ((p.coverage >> s) & 1u) counters[kRegPsDepth] += depth_pass(store, ds, p.x, p.y, s, p.z[s], true, r.back);
      return true;
    }
    if (wm_field(w::kStatisticsEnable)) counters[kRegPsInvocations] += lit.size();
    // Subspans in raster order, two to a SIMD8 thread.
    std::map<uint64_t, uint32_t> subspans;   // (y/2, x/2) -> pixel mask (TL, TR, BL, BR)
    for (const auto& [key, p] : lit) {
      const uint64_t k = (uint64_t(uint32_t(p.y) / 2u) << 32) | (uint32_t(p.x) / 2u);
      subspans[k] |= 1u << (((uint32_t(p.y) & 1u) << 1) | (uint32_t(p.x) & 1u));
    }
    std::vector<std::pair<uint64_t, uint32_t>> list(subspans.begin(), subspans.end());
    for (size_t i = 0; i < list.size(); i += 2) {
      const uint32_t in_thread = list.size() - i >= 2 ? 2u : 1u;
      if (!pixel_thread(r, ds, store, lit, &list[i], in_thread, early)) return false;
    }
    return true;
  }

  bool pixel_thread(const Raster& r, const DepthState& ds, DepthStore* store, const std::map<uint64_t, Covered>& lit,
                    const std::pair<uint64_t, uint32_t>* subs, uint32_t count, bool early) {
    namespace w = cmd::x3dstate_wm;
    Machine& m = m_;
    if (!wm_field(w::kX8PixelDispatchEnable)) return fail("a pixel stage without its SIMD8 kernel (SIMD16 and SIMD32 not modelled)");
    const Kernel* k = kernel(uint64_t(instruction_base_) + (wm_.size() > 1 ? (wm_[1] & w::kKernelStartPointer0.mask()) : 0u));
    if (!k) return false;
    reset_machine();
    m.rt_has_depth = wm_field(w::kPixelShaderComputedDepth) != 0;
    // The pixels of the thread: channel 4s + i is pixel i (TL, TR, BL, BR) of subspan s.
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
    // Helper pixels of a lit subspan: the primitive's weights extended to them (they run for the derivatives only).
    Covered helpers[8];
    for (uint32_t ch = 0; ch < 4 * count; ++ch) {
      if (cov[ch]) continue;
      helpers[ch].x = px[ch];
      helpers[ch].y = py[ch];
      if (!weights_at(r, float(px[ch]) + 0.5f, float(py[ch]) + 0.5f, helpers[ch].l)) return false;
      cov[ch] = &helpers[ch];
    }
    m.dispatch = dispatch;
    m.set_dword(0, 0, r.back ? 1u << 15 : 0u);
    m.set_dword(0, 3, dynamic_base_ + ps_samplers_);
    m.set_dword(0, 4, surface_base_ + ps_bt_);
    m.set_dword(0, 5, wm_.size() > 3 ? (wm_[3] & w::kScratchSpaceBasePointer.mask()) : 0u);
    m.set_dword(1, 7, mask);
    // Barycentrics of each enabled mode (perspective modes divide by W at the vertices), then source depth and W.
    const uint32_t modes = wm_field(w::kBarycentricInterpolationMode);
    uint32_t reg = 2;
    float bary_p[8][2] = {}, bary_l[8][2] = {}, depth[8] = {}, wv[8] = {};
    for (uint32_t ch = 0; ch < 8; ++ch) {
      if (!cov[ch]) continue;
      const float* l = cov[ch]->l;
      float q[3] = {};
      float sum = 0;
      for (uint32_t v = 0; v < r.count; ++v) {
        q[v] = l[v] * r.v[v]->inv_w;
        sum += q[v];
      }
      bary_l[ch][0] = l[1];
      bary_l[ch][1] = l[2];
      bary_p[ch][0] = sum != 0 ? q[1] / sum : 0;
      bary_p[ch][1] = sum != 0 ? q[2] / sum : 0;
      depth[ch] = interpolated_z(r, *cov[ch]);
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
    if (wm_field(w::kPixelShaderUsesSourceDepth)) {
      for (uint32_t ch = 0; ch < 8; ++ch) m.set_vfl(reg, ch, depth[ch]);
      ++reg;
    }
    if (wm_field(w::kPixelShaderUsesSourceW)) {
      for (uint32_t ch = 0; ch < 8; ++ch) m.set_vfl(reg, ch, wv[ch]);
      ++reg;
    }
    const uint32_t grf = wm_field(w::kDispatchGrfStartRegisterForConstantSetupData0);
    if (grf < reg) return fail("the WM dispatch GRF start lies inside the fixed payload");
    const uint32_t consts = ps_constants_.valid ? ps_constants_.registers : 0u;
    for (uint32_t i = 0; i < consts; ++i) {
      uint32_t d[8];
      if (!read_dwords(ps_constants_.address + 32u * i, d, 8)) return false;
      for (uint32_t j = 0; j < 8; ++j) m.set_dword(grf + i, j, d[j]);
    }
    // Setup data (two registers per input; component c at register 2i + c/2, dword 4(c%2): delta 1, delta 2, unused, constant).
    const uint32_t setup = grf + consts;
    const std::vector<Attribute>& attrs = *r.attrs;
    if (setup + 2u * attrs.size() > 128) return fail("the setup data leaves the GRF");
    for (uint32_t i = 0; i < attrs.size(); ++i) {
      const bool flat = (r.flats >> i) & 1u;
      for (uint32_t c = 0; c < 4; ++c) {
        const float a0 = attrs[i].value[0].v[c];
        float d1 = r.count > 1 ? attrs[i].value[1].v[c] - a0 : 0.0f, d2 = r.count > 2 ? attrs[i].value[2].v[c] - a0 : 0.0f, k0 = a0;
        if (flat) {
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
    const Stage stage{ps_bt_, ps_samplers_};
    if (!run_thread(*k, stage, "PS")) return false;
    // The writes of the covered pixels (helper pixels never write; with a header the kernel's own mask has been applied). Per pixel,
    // at its first write: the samples its colour reaches (alpha to coverage and the alpha test from target 0's write, then the late
    // tests); then every write of the pixel into those samples.
    uint32_t reach[8] = {};
    bool decided[8] = {};
    for (uint32_t i = 0; i < m.rt_count; ++i) {
      const fake_intel_eu_shader::RtWrite& wr = m.rt[i];
      if (wr.channel >= 8 || !((mask >> wr.channel) & 1u)) continue;
      const uint32_t ch = wr.channel;
      const int32_t x = px[ch], y = py[ch];
      if (!decided[ch]) {
        decided[ch] = true;
        if (!final_coverage(r, ds, store, *cov[ch], ch, x, y, early, &reach[ch])) return false;
      }
      if (reach[ch] == 0) continue;
      if (!output_merge(wr, x, y, reach[ch])) return false;
    }
    return true;
  }

  // The samples of a shaded pixel that its colour reaches. Target 0's write of the pixel (the first of render target index 0, else the
  // pixel's first) gives the alpha that alpha to coverage and the alpha test use (BLEND_STATE entry 0; the device never turns the alpha
  // test on). Alpha to coverage keeps the first round(alpha * samples) samples (status file: the hardware's pattern is not in the
  // document). A late test then runs per remaining sample: one that fails takes the stencil operation of its outcome, one that passes
  // writes its depth and is counted.
  bool final_coverage(const Raster& r, const DepthState& ds, DepthStore* store, const Covered& p, uint32_t ch, int32_t x, int32_t y, bool early,
                      uint32_t* out) {
    namespace be = sst::blend_state_entry;
    namespace cc = sst::color_calc_state;
    Machine& m = m_;
    const fake_intel_eu_shader::RtWrite* first = nullptr;
    for (uint32_t i = 0; i < m.rt_count; ++i)
      if (m.rt[i].channel == ch && (first == nullptr || (m.rt[i].index == 0 && first->index != 0))) first = &m.rt[i];
    uint32_t entry[2];
    if (!read_dwords(uint64_t(dynamic_base_) + blend_, entry, 2)) return false;
    uint32_t keep = p.coverage;
    const float alpha = first ? first->rgba[3] : 1.0f;
    if (be::kAlphatocoverageEnable.take(entry[1])) {
      if (be::kAlphatocoverageDitherEnable.take(entry[1])) return fail("dithered alpha to coverage (not modelled)");
      if (early) return fail("alpha to coverage without \"pixel shader kills pixel\" (11.4)");
      const uint32_t n = !(alpha > 0.0f) ? 0u : alpha >= 1.0f ? ms_samples_ : uint32_t(alpha * float(ms_samples_) + 0.5f);
      keep &= (1u << (n < ms_samples_ ? n : ms_samples_)) - 1u;
    }
    if (be::kAlphaTestEnable.take(entry[1])) {
      if (early) return fail("the alpha test without \"pixel shader kills pixel\" (11.4)");
      uint32_t calc[2];
      if (!read_dwords(uint64_t(dynamic_base_) + color_calc_, calc, 2)) return false;
      const float ref = cc::kAlphaTestFormat.take(calc[0]) ? as_float(calc[1]) : float(calc[1] & 0xFFu) / 255.0f;
      if (!compare(be::kAlphaTestFunction.take(entry[1]), alpha, ref)) keep = 0;
    }
    if (!early) {
      for (uint32_t s = 0; s < ms_samples_; ++s) {
        if (!((keep >> s) & 1u)) continue;
        const float z = m.rt_has_depth && first ? first->depth : p.z[s];
        if (!depth_pass(store, ds, x, y, s, z, false, r.back)) {
          (void)depth_pass(store, ds, x, y, s, z, true, r.back);
          keep &= ~(1u << s);
          continue;
        }
        (void)depth_pass(store, ds, x, y, s, z, true, r.back);
        ++counters[kRegPsDepth];
      }
    }
    *out = keep;
    return true;
  }

  // The weights of the primitive's vertices at a point (helper pixels outside the primitive).
  bool weights_at(const Raster& r, float x, float y, float* l) const {
    l[0] = 1;
    l[1] = l[2] = 0;
    if (r.count == 3) {
      const Vertex& a = *r.v[0];
      const Vertex& b = *r.v[1];
      const Vertex& c = *r.v[2];
      const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
      l[1] = ((x - a.x) * (c.y - a.y) - (c.x - a.x) * (y - a.y)) / area;
      l[2] = ((b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y)) / area;
      l[0] = 1 - l[1] - l[2];
    } else if (r.count == 2) {
      const Vertex& a = *r.v[0];
      const Vertex& b = *r.v[1];
      const float dx = b.x - a.x, dy = b.y - a.y;
      const float t = fabsf(dx) >= fabsf(dy) ? (x - a.x) / dx : (y - a.y) / dy;
      l[0] = 1 - t;
      l[1] = t;
    }
    return true;
  }

  // ---------------------------------------------------------------- the output merger
  static float factor(uint32_t f, uint32_t c, const float* s, const float* d, const float* k) {
    namespace b = sst::x3d_color_buffer_blend_factor;
    switch (f) {
      case b::kOne: return 1;
      case b::kSrcColor: return s[c];
      case b::kSrcAlpha: return s[3];
      case b::kDstAlpha: return d[3];
      case b::kDstColor: return d[c];
      case b::kSrcAlphaSaturate: return c == 3 ? 1.0f : (s[3] < 1 - d[3] ? s[3] : 1 - d[3]);
      case b::kConstColor: return k[c];
      case b::kConstAlpha: return k[3];
      case b::kZero: return 0;
      case b::kInvSrcColor: return 1 - s[c];
      case b::kInvSrcAlpha: return 1 - s[3];
      case b::kInvDstAlpha: return 1 - d[3];
      case b::kInvDstColor: return 1 - d[c];
      case b::kInvConstColor: return 1 - k[c];
      case b::kInvConstAlpha: return 1 - k[3];
    }
    return NAN;
  }
  static float combine(uint32_t fn, float s, float fs, float d, float fd) {
    switch (fn) {
      case 0: return s * fs + d * fd;
      case 1: return s * fs - d * fd;
      case 2: return d * fd - s * fs;
      case 3: return s < d ? s : d;
      case 4: return s > d ? s : d;
    }
    return NAN;
  }

  // One render target write of a pixel into the samples `samples` of the target (bit 0 alone with one sample).
  bool output_merge(const fake_intel_eu_shader::RtWrite& wr, int32_t x, int32_t y, uint32_t samples) {
    namespace be = sst::blend_state_entry;
    uint32_t entry[2];
    if (!read_dwords(uint64_t(dynamic_base_) + blend_ + 8u * wr.index, entry, 2)) return false;
    if (be::kLogicOpEnable.take(entry[1])) return fail("logic ops (not modelled)");
    if (be::kColorDitherEnable.take(entry[1])) return fail("dithering (not modelled)");
    if (be::kAlphatooneEnable.take(entry[1])) return fail("alpha to one (not modelled)");
    Surface t;
    if (!surface(ps_bt_, wr.bti, &t)) return false;
    if (t.type == 7) return true;   // the null surface: the colour goes nowhere
    if (t.type != 1) return fail("a render target other than 2D (not modelled)");
    if (t.samples != ms_samples_) return fail("a render target whose sample count is not 3DSTATE_MULTISAMPLE's");
    if (uint32_t(x) >= minify(t.width, t.mip_count) || uint32_t(y) >= minify(t.height, t.mip_count)) return true;   // (the level's size)
    const FormatDesc& f = t.f;
    const bool unorm8 = f.type == FormatDesc::Type::Unorm && f.bits == 32 && f.count == 4 && f.width[0] == 8;
    if (!unorm8) {
      if (t.samples != 1) return fail("a multisampled render target other than 8-bit unorm (not modelled)");
      ++stats.pixels;
      return plain_write(wr, entry, t, texel_address(t, t.mip_count, uint32_t(x), uint32_t(y)));
    }
    ++stats.pixels;
    if (t.samples == 1) return merge_at(wr, entry, t, texel_address(t, t.mip_count, uint32_t(x), uint32_t(y)));
    for (uint32_t s = 0; s < 4; ++s) {
      if (!((samples >> s) & 1u)) continue;
      uint32_t sx = 0, sy = 0;
      ims_position(uint32_t(x), uint32_t(y), s, &sx, &sy);
      // (the surface's level 0 in its single-sampled view: the interleaved position of the sample)
      if (!merge_at(wr, entry, t, texel_address(t, 0, sx, sy))) return false;
      ++stats.sample_writes;
    }
    return true;
  }

  // The write of an unblended element of 32-bit float or 8-bit unorm channels (R32_FLOAT, R8_UNORM, ...): each channel the format has
  // and the write disables leave, converted as the render target write does (unorm: clamped, rounded to the nearest).
  bool plain_write(const fake_intel_eu_shader::RtWrite& wr, const uint32_t (&entry)[2], const Surface& t, uint64_t address) {
    namespace be = sst::blend_state_entry;
    const FormatDesc& f = t.f;
    if (be::kColorBufferBlendEnable.take(entry[0])) return fail("blending into a render target other than 8-bit unorm (not modelled)");
    const uint32_t bytes = f.bits / 8u;
    uint8_t out[16] = {};
    if (f.bits % 8u != 0 || bytes > sizeof(out)) return fail("a render target format the model does not write");
    if (!mem_.read(address, out, bytes)) return fail("a render target write outside GPU memory");
    const uint32_t disable = (entry[1] >> 24) & 0xFu;   // bit 24 blue, 25 green, 26 red, 27 alpha
    const bool disabled[4] = {((disable >> 2) & 1u) != 0, ((disable >> 1) & 1u) != 0, (disable & 1u) != 0, ((disable >> 3) & 1u) != 0};
    uint32_t at = 0;
    for (uint32_t i = 0; i < f.count; ++i) {
      const uint32_t w = f.width[i];
      const int slot = f.channel[i] == 'R' ? 0 : f.channel[i] == 'G' ? 1 : f.channel[i] == 'B' ? 2 : f.channel[i] == 'A' ? 3 : -1;
      const bool float32 = f.type == FormatDesc::Type::Float && w == 32, unorm8 = f.type == FormatDesc::Type::Unorm && w == 8 && !f.srgb;
      if (!float32 && !unorm8) return fail("a render target format the model does not write");
      if (slot >= 0 && !disabled[slot]) {
        if (float32) {
          const uint32_t bits = as_bits(wr.rgba[slot]);
          memcpy(out + at / 8u, &bits, 4);
        } else {
          out[at / 8u] = static_cast<uint8_t>(floorf(clamp01(wr.rgba[slot]) * 255.0f + 0.5f));
        }
      }
      at += w;
    }
    if (!mem_.write(address, out, bytes)) return fail("a render target write outside GPU memory");
    return true;
  }

  // Blending into the element at `address` and the write (the level the surface names: render targets' MipCountLod is the LOD).
  bool merge_at(const fake_intel_eu_shader::RtWrite& wr, const uint32_t (&entry)[2], const Surface& t, uint64_t address) {
    namespace be = sst::blend_state_entry;
    uint32_t calc[6];
    if (!read_dwords(uint64_t(dynamic_base_) + color_calc_, calc, 6)) return false;
    const FormatDesc& f = t.f;
    float s[4] = {wr.rgba[0], wr.rgba[1], wr.rgba[2], wr.rgba[3]};
    uint8_t old[4];
    if (!mem_.read(address, old, 4)) return fail("a render target write outside GPU memory");
    const Vec4 dv = decode_element(f, old);
    const float* d = dv.v;
    const float k[4] = {as_float(calc[2]), as_float(calc[3]), as_float(calc[4]), as_float(calc[5])};
    const uint32_t range = be::kColorClampRange.take(entry[1]);
    const auto clamp = [&](float v) {
      if (range == 1) return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
      return clamp01(v);   // unorm, or the format's range (unorm here)
    };
    if (be::kPreBlendColorClampEnable.take(entry[1]))
      for (float& v : s) v = clamp(v);
    float out[4] = {s[0], s[1], s[2], s[3]};
    if (be::kColorBufferBlendEnable.take(entry[0])) {
      const bool independent = be::kIndependentAlphaBlendEnable.take(entry[0]) != 0;
      const uint32_t sf = be::kSourceBlendFactor.take(entry[0]), df = be::kDestinationBlendFactor.take(entry[0]);
      const uint32_t fn = be::kColorBlendFunction.take(entry[0]);
      const uint32_t saf = independent ? be::kSourceAlphaBlendFactor.take(entry[0]) : sf;
      const uint32_t daf = independent ? be::kDestinationAlphaBlendFactor.take(entry[0]) : df;
      const uint32_t afn = independent ? be::kAlphaBlendFunction.take(entry[0]) : fn;
      for (uint32_t c = 0; c < 4; ++c) {
        const bool alpha = c == 3;
        out[c] = combine(alpha ? afn : fn, s[c], factor(alpha ? saf : sf, c, s, d, k), d[c], factor(alpha ? daf : df, c, s, d, k));
        if (out[c] != out[c]) return fail("a blend factor or function the model does not have");
      }
      if (be::kPostBlendColorClampEnable.take(entry[1]))
        for (float& v : out) v = clamp(v);
    }
    // Back to the target's bytes, write disables applied (bit 24 blue, 25 green, 26 red, 27 alpha).
    const uint32_t disable = (entry[1] >> 24) & 0xFu;
    const bool disabled[4] = {((disable >> 2) & 1u) != 0, ((disable >> 1) & 1u) != 0, (disable & 1u) != 0, ((disable >> 3) & 1u) != 0};
    uint8_t bytes[4] = {old[0], old[1], old[2], old[3]};
    for (uint32_t i = 0; i < 4; ++i) {
      int slot = f.channel[i] == 'R' ? 0 : f.channel[i] == 'G' ? 1 : f.channel[i] == 'B' ? 2 : f.channel[i] == 'A' ? 3 : -1;
      if (slot < 0 || disabled[slot]) continue;
      float v = clamp01(out[slot]);
      if (f.srgb && slot != 3) v = linear_to_srgb(v);
      bytes[i] = static_cast<uint8_t>(floorf(v * 255.0f + 0.5f));
    }
    if (!mem_.write(address, bytes, 4)) return fail("a render target write outside GPU memory");
    return true;
  }

  Memory& mem_;
  Machine m_;
  eu::DeviceTraits traits_;
  std::string error_;
  std::map<uint64_t, Kernel> kernels_;
  std::map<uint32_t, DepthStore> depth_;
  std::map<uint32_t, StencilBuffer> stencil_pitches_;   // by stencil buffer address: its 3DSTATE_STENCIL_BUFFER pitch and samples
  uint32_t ms_samples_ = 1, sample_mask_ = 1;            // 3DSTATE_MULTISAMPLE, 3DSTATE_SAMPLE_MASK
  float ms_x_[4] = {0.5f, 0.5f, 0.5f, 0.5f}, ms_y_[4] = {0.5f, 0.5f, 0.5f, 0.5f};   // sample positions from the pixel's corner
  bool media_ = false, gs_enabled_ = false, vf_statistics_ = false;
  std::vector<uint32_t> gs_;
  uint32_t gs_bt_ = 0, svbi_[4] = {}, svbi_max_[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
  fake_gen6_gs::GsThread gs_thread_;
  uint32_t surface_base_ = 0, dynamic_base_ = 0, instruction_base_ = 0;
  uint32_t sf_viewport_ = 0, cc_viewport_ = 0, blend_ = 0, depth_stencil_ = 0, color_calc_ = 0;
  uint32_t vs_bt_ = 0, ps_bt_ = 0, vs_samplers_ = 0, ps_samplers_ = 0, scissor_ = 0;
  Constants vs_constants_, ps_constants_;
  std::vector<uint32_t> vs_, clip_, sf_, wm_;
  bool depth_null_ = true, clear_valid_ = false, separate_stencil_ = false;
  uint32_t stencil_address_ = 0, stencil_pitch_ = 0, depth_pitch_ = 0;
  bool depth_tiled_y_ = false;
  uint32_t depth_format_ = 1, depth_address_ = 0, depth_width_ = 1, depth_height_ = 1, depth_lod_ = 0, clear_value_ = 0;
  uint32_t rect_x0_ = 0, rect_y0_ = 0, rect_x1_ = 0, rect_y1_ = 0;
  int32_t origin_x_ = 0, origin_y_ = 0;
  VertexBufferState buffers_[33];
  std::vector<Element> elements_;
  uint32_t index_format_ = 0, index_start_ = 0, index_end_ = 0;
};

}  // namespace fake_gen6_pipeline
