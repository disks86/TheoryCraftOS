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

// The rendering and compute streams of docs/Hardware/Nvidia/NV50Tesla.md 7.5 and 11. A model of PGRAPH written from the document decodes
// the pushbuffer as PFIFO would (10.4 headers), binds classes through method 0, refuses every method the generated table (from the
// Methods companion) does not list for the class and chip (ILLEGAL_MTHD), keeps the last value of every method, and runs what can be run
// on a flat memory: constant-buffer writes (CB_DEF / CB_ADDR / CB_DATA), SIFC uploads through an R8 linear destination, M2MF copies
// (linear sides directly, tiled sides through 9.6's block-linear offset), short and long query reports, inline index data and compute
// launches. Each case checks the values the document gives, then the refusals and the all-or-nothing rule on a full pushbuffer.
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50MethodTable.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tiling.hpp"

using namespace hardware::nv_nv50;
using S = Nv50GfxStatus;
namespace d3 = mthd_d3;
namespace d2 = mthd_d2;
namespace mf = mthd_m2mf;
namespace cp = mthd_compute;

namespace {

constexpr uint64_t kMemBase = 0x100000000ull;   // above 4 GiB, so every HIGH word matters
constexpr uint64_t kMemBytes = 8u << 20;
constexpr uint32_t kHandleM2mf = 0xbeef5039, kHandle2d = 0xbeef502d, kHandle3d = 0xbeef3d00, kHandleCompute = 0xbeefc0c0;
constexpr uint32_t kNotifier = 0xd0000001, kVm = 0xd0000002;

struct Call {
  uint32_t subchannel, method, data;
};

struct Pgraph {
  Nv50Chip chip;
  Nv50GfxClasses classes;
  std::map<uint32_t, uint16_t> handles;
  uint16_t bound[8] = {};
  std::map<uint32_t, uint32_t> st[8];
  std::vector<Call> calls;
  int illegal = 0, unbound = 0, bad_access = 0, bad_header = 0;
  std::vector<uint8_t> mem = std::vector<uint8_t>(kMemBytes, 0);
  uint64_t cb_base[2][128] = {};
  uint32_t cb_slot[2] = {}, cb_id[2] = {};
  uint32_t sifc_pixel = 0;
  int begins = 0, ends = 0, launches = 0, copies = 0, reports = 0;
  std::vector<uint32_t> elements, launch_z;

  explicit Pgraph(uint16_t chipset) : chip(nv50test::chip(chipset)), classes(nv50_gfx_classes(chip)) {
    handles[kHandleM2mf] = classes.m2mf;
    handles[kHandle2d] = classes.two_d;
    handles[kHandle3d] = classes.three_d;
    handles[kHandleCompute] = classes.compute;
  }

  bool in_mem(uint64_t a, uint64_t n) const { return a >= kMemBase && a - kMemBase <= kMemBytes && n <= kMemBytes - (a - kMemBase); }
  void write8(uint64_t a, uint8_t v) {
    if (!in_mem(a, 1)) return void(++bad_access);
    mem[a - kMemBase] = v;
  }
  uint8_t read8(uint64_t a) {
    if (!in_mem(a, 1)) return ++bad_access, 0;
    return mem[a - kMemBase];
  }
  void write32(uint64_t a, uint32_t v) {
    for (int i = 0; i < 4; ++i) write8(a + i, static_cast<uint8_t>(v >> (8 * i)));
  }
  uint32_t read32(uint64_t a) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{read8(a + i)} << (8 * i);
    return v;
  }
  uint8_t* at(uint64_t a) { return &mem[a - kMemBase]; }
  uint64_t addr(uint32_t subc, uint32_t high, uint32_t low) { return (uint64_t{st[subc][high]} << 32) | st[subc][low]; }
  uint32_t get(uint32_t subc, uint32_t method) {
    auto it = st[subc].find(method);
    return it == st[subc].end() ? 0xdeadbeef : it->second;
  }
  bool has(uint32_t subc, uint32_t method) { return st[subc].count(method) != 0; }
  int count(uint32_t subc, uint32_t method) {
    int n = 0;
    for (const Call& c : calls) n += c.subchannel == subc && c.method == method;
    return n;
  }

  void run(ArrayView<const uint32_t> words) {
    for (uint64_t i = 0; i < words.size();) {
      const uint32_t h = words[i++];
      const uint32_t subc = (h >> 13) & 7, method = h & 0x1ffc, count = (h >> 18) & 0x7ff;
      bool incr = true;
      uint32_t n = count;
      if ((h >> 29) == 2) incr = false;
      else if ((h & 0xe0030000u) == 0x00030000u && count == 0) {
        incr = false;
        if (i >= words.size()) return void(++bad_header);
        n = words[i++];
      } else if ((h >> 29) != 0) {
        return void(++bad_header);
      }
      if (n == 0 || i + n > words.size()) return void(++bad_header);
      for (uint32_t k = 0; k < n; ++k) method_call(subc, incr ? method + 4 * k : method, words[i + k]);
      i += n;
    }
  }

  void method_call(uint32_t subc, uint32_t method, uint32_t data) {
    calls.push_back({subc, method, data});
    if (method == 0) {
      auto it = handles.find(data);
      bound[subc] = it == handles.end() ? 0 : it->second;
      if (bound[subc] == 0) ++unbound;
      st[subc][0] = data;
      return;
    }
    if (bound[subc] == 0) return void(++unbound);
    const Optional<Nv50MethodClass> cls = nv50_method_class(chip, bound[subc]);
    if (!cls.has_value() || !nv50_method_lookup(*cls, classes.tag, method).has_value()) {
      printf("illegal method 0x%04x on class %04x (subchannel %u)\n", method, bound[subc], subc);
      return void(++illegal);
    }
    st[subc][method] = data;
    switch (*cls) {
      case Nv50MethodClass::ThreeD: three_d(subc, method, data); break;
      case Nv50MethodClass::Compute: compute(subc, method, data); break;
      case Nv50MethodClass::TwoD: two_d(subc, method, data); break;
      case Nv50MethodClass::M2mf: m2mf(subc, method); break;
      default: break;
    }
  }

  void cb(int k, uint32_t subc, uint32_t method, uint32_t data, uint32_t def_high, uint32_t def_low, uint32_t def_set, uint32_t cb_addr,
          uint32_t cb_data) {
    if (method == def_set) cb_base[k][(data >> 16) & 0x7f] = addr(subc, def_high, def_low);
    if (method == cb_addr) {
      cb_slot[k] = data & 0x7f;
      cb_id[k] = (data >> 8) & 0x3fff;
    }
    if (method >= cb_data && method < cb_data + 0x40) {
      write32(cb_base[k][cb_slot[k]] + uint64_t{cb_id[k]} * 4, data);
      ++cb_id[k];
    }
  }
  void three_d(uint32_t subc, uint32_t method, uint32_t data) {
    cb(0, subc, method, data, d3::CB_DEF_ADDRESS_HIGH, d3::CB_DEF_ADDRESS_LOW, d3::CB_DEF_SET, d3::CB_ADDR, d3::CB_DATA);
    if (method == d3::QUERY_GET) {
      ++reports;
      const uint64_t a = addr(subc, d3::QUERY_ADDRESS_HIGH, d3::QUERY_ADDRESS_LOW);
      write32(a, get(subc, d3::QUERY_SEQUENCE));
      if ((data & (1u << 28)) == 0) {
        write32(a + 4, 0x1234);   // the value
        write32(a + 8, 0x89abcdef);   // the timestamp
        write32(a + 12, 0x01234567);
      }
    }
    if (method == d3::VERTEX_BEGIN_GL) ++begins;
    if (method == d3::VERTEX_END_GL) ++ends;
    if (method == d3::VB_ELEMENT_U32) elements.push_back(data);
    if (method == d3::VB_ELEMENT_U16) {
      elements.push_back(data & 0xffff);
      elements.push_back(data >> 16);
    }
    if (method == d3::VB_ELEMENT_U8)
      for (int k = 0; k < 4; ++k) elements.push_back((data >> (8 * k)) & 0xff);
  }
  void compute(uint32_t subc, uint32_t method, uint32_t data) {
    cb(1, subc, method, data, cp::CB_DEF_ADDRESS_HIGH, cp::CB_DEF_ADDRESS_LOW, cp::CB_DEF_SET, cp::CB_ADDR, cp::CB_DATA);
    if (method == cp::LAUNCH) {
      ++launches;
      launch_z.push_back(get(subc, cp::USER_PARAM));
    }
  }
  void two_d(uint32_t subc, uint32_t method, uint32_t data) {
    if (method == d2::SIFC_DST_Y_INT) sifc_pixel = 0;
    if (method == d2::SIFC_DATA) {
      // The model accepts the R8 linear destination of 11.7 only.
      if (get(subc, d2::DST_LINEAR) != 1 || get(subc, d2::DST_FORMAT) != fmt::SURFACE_FORMAT_R8_UNORM ||
          get(subc, d2::SIFC_FORMAT) != fmt::SURFACE_FORMAT_R8_UNORM || get(subc, d2::SIFC_HEIGHT) != 1)
        return void(++bad_access);
      const uint64_t dst = addr(subc, d2::DST_ADDRESS_HIGH, d2::DST_ADDRESS_LOW) + get(subc, d2::SIFC_DST_X_INT);
      for (int b = 0; b < 4; ++b) {
        if (sifc_pixel < get(subc, d2::SIFC_WIDTH)) {
          if (get(subc, d2::SIFC_DST_X_INT) + sifc_pixel >= get(subc, d2::DST_WIDTH)) ++bad_access;
          write8(dst + sifc_pixel, static_cast<uint8_t>(data >> (8 * b)));
        }
        ++sifc_pixel;
      }
    }
  }
  // The address of byte (x, line) of one M2MF side.
  bool side(uint32_t subc, bool in, uint32_t x, uint32_t line, uint64_t* out) {
    const uint64_t base = (uint64_t{get(subc, in ? mf::OFFSET_IN_HIGH : mf::OFFSET_OUT_HIGH)} << 32) | get(subc, in ? mf::OFFSET_IN : mf::OFFSET_OUT);
    if (get(subc, in ? mf::LINEAR_IN : mf::LINEAR_OUT) == 1) {
      *out = base + uint64_t{get(subc, in ? mf::PITCH_IN : mf::PITCH_OUT)} * line + x;
      return true;
    }
    Nv50Level level;
    level.pitch = get(subc, in ? mf::TILING_PITCH_IN : mf::TILING_PITCH_OUT);
    level.rows = get(subc, in ? mf::TILING_HEIGHT_IN : mf::TILING_HEIGHT_OUT);
    level.depth = get(subc, in ? mf::TILING_DEPTH_IN : mf::TILING_DEPTH_OUT);
    level.tile_mode = get(subc, in ? mf::TILING_MODE_IN : mf::TILING_MODE_OUT);
    const uint32_t pos = get(subc, in ? mf::TILING_POSITION_IN : mf::TILING_POSITION_OUT);
    const uint32_t z = get(subc, in ? mf::TILING_POSITION_IN_Z : mf::TILING_POSITION_OUT_Z);
    uint64_t offset = 0;
    if (!nv50_block_linear_offset(level, (pos & 0xffff) + x, (pos >> 16) + line, z, &offset)) return false;
    *out = base + offset;
    return true;
  }
  void m2mf(uint32_t subc, uint32_t method) {
    if (method != mf::BUF_NOTIFY) return;
    ++copies;
    if (get(subc, mf::FORMAT) != 0x101) return void(++bad_access);
    const uint32_t length = get(subc, mf::LINE_LENGTH_IN), lines = get(subc, mf::LINE_COUNT);
    for (uint32_t l = 0; l < lines; ++l)
      for (uint32_t x = 0; x < length; ++x) {
        uint64_t src = 0, dst = 0;
        if (!side(subc, true, x, l, &src) || !side(subc, false, x, l, &dst)) return void(++bad_access);
        write8(dst, read8(src));
      }
  }
};

struct Push {
  std::vector<uint32_t> words;
  Nv50PushBuffer push;
  explicit Push(uint32_t size = 1 << 20) : words(size, 0), push(ArrayView<uint32_t>(words.data(), words.size())) {}
};

Nv50InitialState initial_state(const Pgraph& g, bool compute) {
  Nv50InitialState s;
  s.classes = g.classes;
  s.objects = {kHandleM2mf, kHandle2d, kHandle3d, compute ? kHandleCompute : 0u, kNotifier, kVm};
  s.memory.code = kMemBase + 0x100000;
  s.memory.tls = kMemBase + 0x400000;
  s.memory.tls_bytes = 0x20000;
  s.memory.local_size_log = 5;
  s.memory.stack = kMemBase + 0x440000;
  s.memory.uniforms = kMemBase + 0x200000;
  s.memory.textures = kMemBase + 0x300000;
  s.memory.fence = kMemBase + 0x500000;
  return s;
}

// A channel with the initial state already sent: the model has every class bound.
Pgraph bound_channel(uint16_t chipset, bool compute = true) {
  Pgraph g(chipset);
  Push p(1 << 16);
  CHECK(nv50_emit_initial_state(p.push, initial_state(g, compute)) == S::Ok);
  g.run(p.push.words());
  g.calls.clear();
  return g;
}

// ---- Classes and scratch sizes ----

void classes_and_scratch() {
  for (uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip chip = nv50test::chip(chipset);
    const Nv50GfxClasses c = nv50_gfx_classes(chip);
    CHECK(c.three_d == chip.row->class_3d);
    CHECK(c.two_d == 0x502d && c.m2mf == 0x5039);
    const bool gt21x = chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8;
    CHECK(c.compute == (gt21x ? 0x85c0 : 0x50c0));   // MCP89 keeps 50c0 (11.9)
    CHECK(c.tag == nv50_chip_tag(chip));
  }
  CHECK(nv50_gfx_classes(nv50test::chip(0x50)).three_d == 0x5097);
  CHECK(nv50_gfx_classes(nv50test::chip(0xaf)).three_d == 0x8697);

  // 11.6 by hand: 2 TPs, 2 MPs each, 10 temporaries.
  Nv50ScratchSizes s;
  CHECK(nv50_scratch_sizes(0x03000003, 10, &s));
  CHECK(s.tps == 2 && s.tps_pow2 == 2 && s.mps_per_tp == 2);
  CHECK(s.tls_per_thread == 256);              // next pow2 of 160
  CHECK(s.local_size_log == 5);                // log2(256 / 8)
  CHECK(s.tls_bytes == 256ull * 2 * 2 * 32 * 32);
  CHECK(s.stack_bytes == 2ull * 2 * 32 * 64 * 8);
  // 3 TPs round up to 4; the ROP bits 23:16 do not count.
  CHECK(nv50_scratch_sizes(0x0fff0007, 16, &s));
  CHECK(s.tps == 3 && s.tps_pow2 == 4 && s.mps_per_tp == 4 && s.tls_per_thread == 256 && s.local_size_log == 5);
  CHECK(s.tls_bytes == 256ull * 4 * 4 * 1024 && s.stack_bytes == 4ull * 4 * 32 * 64 * 8);
  CHECK(nv50_scratch_sizes(0x01000001, 1, &s) && s.tls_per_thread == 16 && s.local_size_log == 1);
  CHECK(nv50_scratch_sizes(0x01000001, 128, &s) && s.tls_per_thread == 2048 && s.local_size_log == 8);
  CHECK(!nv50_scratch_sizes(0x03000003, 0, &s));
  CHECK(!nv50_scratch_sizes(0x03000003, 129, &s));
  CHECK(!nv50_scratch_sizes(0x03000000, 4, &s));   // no TP
  CHECK(!nv50_scratch_sizes(0x00000003, 4, &s));   // no MP
  CHECK(!nv50_scratch_sizes(0x03000003, 4, nullptr));
}

// ---- 7.5 and 11.9 set-up ----

void initial_state_values() {
  for (uint16_t chipset : nv50test::kChipsets) {
    for (int tags = 0; tags < 2; ++tags) {
      Pgraph g(chipset);
      Push p(1 << 16);
      Nv50InitialState s = initial_state(g, true);
      s.compression_tags = tags == 1;
      CHECK(nv50_emit_initial_state(p.push, s) == S::Ok);
      g.run(p.push.words());
      CHECK(g.illegal == 0 && g.unbound == 0 && g.bad_header == 0 && g.bad_access == 0);
      // Steps 1-3: objects, notifier and VM ctxdmas.
      CHECK(g.bound[5] == 0x5039 && g.bound[4] == 0x502d && g.bound[3] == g.classes.three_d && g.bound[6] == g.classes.compute);
      CHECK(g.get(5, mf::DMA_NOTIFY) == kNotifier && g.get(5, mf::DMA_BUFFER_IN) == kVm && g.get(5, mf::DMA_BUFFER_OUT) == kVm);
      CHECK(g.get(4, d2::DMA_NOTIFY) == kNotifier && g.get(4, d2::DMA_DST) == kVm && g.get(4, d2::DMA_SRC) == kVm);
      CHECK(g.get(4, d2::OPERATION) == 3 && g.get(4, d2::CLIP_ENABLE) == 0 && g.get(4, d2::COLOR_KEY_ENABLE) == 0);
      CHECK(g.get(4, d2::SET_PIXELS_FROM_MEMORY_SAFE_OVERLAP) == 1 && g.get(4, d2::COND_MODE) == 1);
      CHECK(g.get(3, d3::COND_MODE) == 1 && g.get(3, d3::DMA_NOTIFY) == kNotifier);
      for (uint32_t m = d3::DMA_ZETA; m <= d3::DMA_CLIPID; m += 4) CHECK(g.get(3, m) == kVm);
      for (uint32_t i = 0; i < 8; ++i) CHECK(g.get(3, d3::DMA_COLOR + 4 * i) == kVm);
      CHECK(g.get(3, d3::REG_MODE) == 2 && g.get(3, d3::UNK1400_LANES) == 0xf && g.get(3, d3::WATCHDOG_TIMER) == 0x18);
      // Step 4.
      CHECK(g.get(3, d3::ZETA_COMP_ENABLE) == static_cast<uint32_t>(tags));
      for (uint32_t i = 0; i < 8; ++i) CHECK(g.get(3, d3::RT_COMP_ENABLE + 4 * i) == static_cast<uint32_t>(tags));
      CHECK(g.get(3, d3::RT_CONTROL) == 1 && g.get(3, d3::CSAA_ENABLE) == 0 && g.get(3, d3::MULTISAMPLE_ENABLE) == 0);
      CHECK(g.get(3, d3::MULTISAMPLE_MODE) == 0 && g.get(3, d3::MULTISAMPLE_CTRL) == 0);
      CHECK(g.get(3, d3::PRIM_RESTART_WITH_DRAW_ARRAYS) == 1 && g.get(3, d3::BLEND_SEPARATE_ALPHA) == 1);
      const bool gt200 = chipset >= 0xa0, g84 = chipset != 0x50;
      CHECK(g.has(3, d3::TEX_MISC) == gt200);         // 8397 and later
      CHECK(g.has(3, d3::VERTEX_ID_BASE) == g84);     // 8297 and later
      // Step 5.
      CHECK(g.get(3, d3::SCREEN_Y_CONTROL) == 0 && g.get(3, d3::WINDOW_OFFSET_X) == 0 && g.get(3, d3::WINDOW_OFFSET_Y) == 0);
      CHECK(g.get(3, d3::ZCULL_REGION) == 0x3f);
      // Step 6.
      CHECK(g.addr(3, d3::VP_ADDRESS_HIGH, d3::VP_ADDRESS_LOW) == s.memory.code);
      CHECK(g.addr(3, d3::GP_ADDRESS_HIGH, d3::GP_ADDRESS_LOW) == s.memory.code + (1 << 19));
      CHECK(g.addr(3, d3::FP_ADDRESS_HIGH, d3::FP_ADDRESS_LOW) == s.memory.code + (2 << 19));
      // Step 7.
      CHECK(g.addr(3, d3::LOCAL_ADDRESS_HIGH, d3::LOCAL_ADDRESS_LOW) == s.memory.tls && g.get(3, d3::LOCAL_SIZE_LOG) == 5);
      CHECK(g.addr(3, d3::STACK_ADDRESS_HIGH, d3::STACK_ADDRESS_LOW) == s.memory.stack && g.get(3, d3::STACK_SIZE_LOG) == 4);
      // Step 8: slots 123-127 at 64 KiB steps, slot 127 linked as c[15] of VP, GP and FP, the zero runout vector.
      for (uint32_t i = 0; i < 5; ++i) CHECK(g.cb_base[0][123 + i] == s.memory.uniforms + (uint64_t{i} << 16));
      std::vector<uint32_t> links;
      for (const Call& c : g.calls)
        if (c.subchannel == 3 && c.method == d3::SET_PROGRAM_CB) links.push_back(c.data);
      CHECK(links.size() == 3 && links[0] == 0x7ff01 && links[1] == 0x7ff21 && links[2] == 0x7ff31);
      const uint64_t runout = s.memory.uniforms + (4 << 16) + kNv50AuxRunoutOffset;
      CHECK(g.addr(3, d3::VERTEX_RUNOUT_ADDRESS_HIGH, d3::VERTEX_RUNOUT_ADDRESS_LOW) == runout);
      // The model's memory was 0 already: write a pattern there and check the stream's CB_DATA clears it again.
      // Step 9.
      for (uint32_t i = 0; i < 3; ++i) CHECK(g.get(3, d3::TEX_LIMITS + 4 * i) == 0x54);
      CHECK(g.addr(3, d3::TIC_ADDRESS_HIGH, d3::TIC_ADDRESS_LOW) == s.memory.textures && g.get(3, d3::TIC_LIMIT) == 2047);
      CHECK(g.addr(3, d3::TSC_ADDRESS_HIGH, d3::TSC_ADDRESS_LOW) == s.memory.textures + 0x10000 && g.get(3, d3::TSC_LIMIT) == 2047);
      CHECK(g.get(3, d3::LINKED_TSC) == 0);
      // Step 10.
      CHECK(g.get(3, d3::CLIP_RECTS_EN) == 0 && g.get(3, d3::CLIP_RECTS_MODE) == 0 && g.get(3, d3::CLIPID_ENABLE) == 0);
      for (uint32_t i = 0; i < 8; ++i) CHECK(g.get(3, d3::CLIP_RECT_HORIZ + 8 * i) == 0 && g.get(3, d3::CLIP_RECT_VERT + 8 * i) == 0);
      // Step 11.
      CHECK(g.get(3, d3::VIEWPORT_TRANSFORM_EN) == 1);
      for (uint32_t i = 0; i < 16; ++i) {
        CHECK(g.get(3, d3::DEPTH_RANGE_NEAR + 0x10 * i) == 0 && g.get(3, d3::DEPTH_RANGE_FAR + 0x10 * i) == 0x3f800000);
        CHECK(g.get(3, d3::VIEWPORT_HORIZ + 0x10 * i) == (8192u << 16) && g.get(3, d3::VIEWPORT_VERT + 0x10 * i) == (8192u << 16));
      }
      // Step 12.
      CHECK(g.get(3, d3::VIEW_VOLUME_CLIP_CTRL) == 0x1080 && g.get(3, d3::CLEAR_FLAGS) == 0x10);
      CHECK(g.get(3, d3::SCISSOR_ENABLE) == 1 && g.get(3, d3::SCISSOR_HORIZ) == (8192u << 16) && g.get(3, d3::SCISSOR_VERT) == (8192u << 16));
      // Step 13.
      CHECK(g.get(3, d3::RASTERIZE_ENABLE) == 1 && g.get(3, d3::POINT_RASTER_RULES) == 0 && g.get(3, d3::FRAG_COLOR_CLAMP_EN) == 0x11111111);
      CHECK(g.get(3, d3::EDGEFLAG) == 1 && g.get(3, d3::VB_ELEMENT_BASE) == 0 && g.get(3, d3::UNK0FDC) == 1 && g.get(3, d3::UNK19C0) == 1);
      // Step 14.
      CHECK(g.addr(3, d3::QUERY_ADDRESS_HIGH, d3::QUERY_ADDRESS_LOW) == s.memory.fence);
      // 11.9 steps 1-7.
      CHECK(g.get(6, cp::UNK02A0) == 1 && g.get(6, cp::DMA_STACK) == kVm && g.get(6, cp::STACK_SIZE_LOG) == 4);
      CHECK(g.addr(6, cp::STACK_ADDRESS_HIGH, cp::STACK_ADDRESS_LOW) == s.memory.stack);
      CHECK(g.get(6, cp::UNK0290) == 1 && g.get(6, cp::LANES32_ENABLE) == 1 && g.get(6, cp::REG_MODE) == 2 && g.get(6, cp::UNK0384) == 0x100);
      CHECK(g.get(6, cp::DMA_GLOBAL) == kVm);
      for (uint32_t i = 0; i < 16; ++i) {
        CHECK(g.get(6, cp::GLOBAL_ADDRESS_HIGH + 0x20 * i) == 0 && g.get(6, cp::GLOBAL_ADDRESS_LOW + 0x20 * i) == 0);
        CHECK(g.get(6, cp::GLOBAL_LIMIT + 0x20 * i) == (i == 15 ? 0xffffffffu : 0u) && g.get(6, cp::GLOBAL_MODE + 0x20 * i) == 1);
      }
      CHECK(g.get(6, cp::LOCAL_WARPS_LOG_ALLOC) == 7 && g.get(6, cp::LOCAL_WARPS_NO_CLAMP) == 1);
      CHECK(g.get(6, cp::STACK_WARPS_LOG_ALLOC) == 7 && g.get(6, cp::STACK_WARPS_NO_CLAMP) == 1 && g.get(6, cp::USER_PARAM_COUNT) == 0);
      CHECK(g.get(6, cp::DMA_TEXTURE) == kVm && g.get(6, cp::TEX_LIMITS) == 0x54 && g.get(6, cp::LINKED_TSC) == 0);
      CHECK(g.get(6, cp::DMA_TIC) == kVm && g.addr(6, cp::TIC_ADDRESS_HIGH, cp::TIC_ADDRESS_LOW) == s.memory.textures && g.get(6, cp::TIC_LIMIT) == 2047);
      CHECK(g.get(6, cp::DMA_TSC) == kVm && g.addr(6, cp::TSC_ADDRESS_HIGH, cp::TSC_ADDRESS_LOW) == s.memory.textures + 0x10000);
      CHECK(g.get(6, cp::DMA_CODE_CB) == kVm && g.get(6, cp::DMA_LOCAL) == kVm);
      CHECK(g.addr(6, cp::LOCAL_ADDRESS_HIGH, cp::LOCAL_ADDRESS_LOW) == s.memory.tls + 0x10000 && g.get(6, cp::LOCAL_SIZE_LOG) == 5);
      CHECK(g.cb_base[1][126] == s.memory.uniforms + (3 << 16) && g.get(6, cp::CB_DEF_SET) == (126u << 16));
      CHECK(g.addr(6, cp::QUERY_ADDRESS_HIGH, cp::QUERY_ADDRESS_LOW) == s.memory.fence + 16);
    }
  }
  // The runout vector is written zero by the stream itself.
  {
    Pgraph g(0x84);
    const Nv50InitialState s = initial_state(g, false);
    const uint64_t runout = s.memory.uniforms + (4 << 16) + kNv50AuxRunoutOffset;
    for (int i = 0; i < 16; ++i) g.write8(runout + i, 0xa5);
    Push p;
    CHECK(nv50_emit_initial_state(p.push, s) == S::Ok);
    g.run(p.push.words());
    for (int i = 0; i < 16; ++i) CHECK(g.read8(runout + i) == 0);
    CHECK(g.read8(runout - 1) == 0 && g.bound[6] == 0 && g.illegal == 0);   // no compute object: subchannel 6 untouched
  }
  // Refusals: nothing written.
  {
    Pgraph g(0x94);
    const Nv50InitialState good = initial_state(g, true);
    Nv50InitialState bad[12];
    for (Nv50InitialState& b : bad) b = good;
    bad[0].objects.m2mf = 0;
    bad[1].objects.vm = 0;
    bad[2].classes.three_d = 0;
    bad[3].memory.code += 0x80;   // not 256-aligned
    bad[4].memory.uniforms = (1ull << 40) - 0x10000;   // runs past 40 bits
    bad[5].memory.textures += 4;
    bad[6].memory.fence += 8;     // not 16-aligned
    bad[7].memory.tls_bytes = 0;
    bad[8].memory.tls_bytes = 0x10000;   // compute needs more than the 3D part
    bad[9].memory.local_size_log = 16;
    bad[10].memory.stack = 1ull << 40;
    bad[11].memory.code = (1ull << 40) - 0x1000;
    for (const Nv50InitialState& b : bad) {
      Push p;
      CHECK(nv50_emit_initial_state(p.push, b) == S::BadArgument);
      CHECK(p.push.size() == 0);
    }
    Nv50InitialState no_compute = good;
    no_compute.objects.compute = 0;
    no_compute.memory.tls_bytes = 0x10000;   // enough without the compute class
    Push p;
    CHECK(nv50_emit_initial_state(p.push, no_compute) == S::Ok);
  }
  // All or nothing: every pushbuffer shorter than the stream keeps nothing, the exact size works.
  {
    Pgraph g(0xa3);
    const Nv50InitialState s = initial_state(g, true);
    Push full;
    CHECK(nv50_emit_initial_state(full.push, s) == S::Ok);
    const uint32_t need = full.push.size();
    for (uint32_t size = 0; size < need; size += size < 40 ? 1 : 37) {
      std::vector<uint32_t> words(size + 1, 0x5a5a5a5a);
      Nv50PushBuffer push(ArrayView<uint32_t>(words.data(), size));
      CHECK(nv50_emit_initial_state(push, s) == S::Overflow);
      CHECK(push.size() == 0 && !push.overflowed());
      CHECK(words[size] == 0x5a5a5a5a);   // nothing past the view
    }
    std::vector<uint32_t> exact(need);
    Nv50PushBuffer push(ArrayView<uint32_t>(exact.data(), need));
    CHECK(nv50_emit_initial_state(push, s) == S::Ok && push.size() == need);
    // Something already in the pushbuffer stays when the next call does not fit.
    std::vector<uint32_t> small(need);
    Nv50PushBuffer prefilled(ArrayView<uint32_t>(small.data(), need));
    CHECK(nv50_emit_fence(prefilled, kMemBase, 1) == S::Ok);
    const uint32_t before = prefilled.size();
    CHECK(nv50_emit_initial_state(prefilled, s) == S::Overflow && prefilled.size() == before);
  }
}

// ---- 11.1 ----

void framebuffer() {
  Pgraph g = bound_channel(0x92);
  Nv50Framebuffer fb;
  fb.color_count = 2;
  for (uint32_t i = 0; i < 2; ++i) {
    fb.color[i].address = kMemBase + 0x10000 * (i + 1);
    fb.color[i].format = fmt::SURFACE_FORMAT_BGRA8_UNORM;
    fb.color[i].tile_mode = 0x20;
    fb.color[i].layer_stride = 0x40000;
    fb.color[i].width = 640;
    fb.color[i].height = 480;
  }
  fb.has_depth = true;
  fb.depth.address = kMemBase + 0x80000;
  fb.depth.format = fmt::ZETA_FORMAT_S8_Z24_UNORM;
  fb.depth.tile_mode = 0x10;
  fb.depth.layer_stride = 0x20000;
  fb.depth.width = 640;
  fb.depth.height = 480;
  fb.layers = 1;
  fb.width = 640;
  fb.height = 480;
  Push p;
  uint32_t error = 1;
  CHECK(nv50_emit_framebuffer(p.push, fb, &error) == S::Ok && error == 0);
  g.run(p.push.words());
  CHECK(g.illegal == 0);
  CHECK(g.get(3, d3::RT_CONTROL) == (2u | (076543210u << 4)));
  CHECK((g.get(3, d3::RT_CONTROL) & 0xf) == 2 && ((g.get(3, d3::RT_CONTROL) >> 7) & 7) == 1 && ((g.get(3, d3::RT_CONTROL) >> 25) & 7) == 7);
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t o = 0x20 * i;
    CHECK(g.addr(3, d3::RT_ADDRESS_HIGH + o, d3::RT_ADDRESS_LOW + o) == fb.color[i].address);
    CHECK(g.get(3, d3::RT_FORMAT + o) == 0xcf && g.get(3, d3::RT_TILE_MODE + o) == 0x20 && g.get(3, d3::RT_LAYER_STRIDE + o) == 0x10000);
    CHECK(g.get(3, d3::RT_HORIZ + 8 * i) == 640 && g.get(3, d3::RT_VERT + 8 * i) == 480);
  }
  CHECK(!g.has(3, d3::RT_ADDRESS_HIGH + 0x40));   // only the targets in use
  CHECK(g.get(3, d3::RT_ARRAY_MODE) == 1);
  CHECK(g.addr(3, d3::ZETA_ADDRESS_HIGH, d3::ZETA_ADDRESS_LOW) == fb.depth.address && g.get(3, d3::ZETA_FORMAT) == 0x14);
  CHECK(g.get(3, d3::ZETA_TILE_MODE) == 0x10 && g.get(3, d3::ZETA_LAYER_STRIDE) == 0x8000 && g.get(3, d3::ZETA_ENABLE) == 1);
  CHECK(g.get(3, d3::ZETA_HORIZ) == 640 && g.get(3, d3::ZETA_VERT) == 480 && g.get(3, d3::ZETA_ARRAY_MODE) == (1u | (1u << 16)));
  CHECK(g.get(3, d3::MULTISAMPLE_MODE) == 0);
  CHECK(g.get(3, d3::SCREEN_SCISSOR_HORIZ) == (640u << 16) && g.get(3, d3::SCREEN_SCISSOR_VERT) == (480u << 16));

  // Layered depth without bit 16, 3D depth with it, 3D slices for the colour targets.
  {
    Nv50Framebuffer layered = fb;
    layered.layers = 6;
    layered.layers_are_slices = true;
    layered.depth.layers = 6;
    Pgraph h = bound_channel(0x92);
    Push q;
    CHECK(nv50_emit_framebuffer(q.push, layered, &error) == S::Ok);
    h.run(q.push.words());
    CHECK(h.get(3, d3::RT_ARRAY_MODE) == (6u | (1u << 16)) && h.get(3, d3::ZETA_ARRAY_MODE) == 6);
    layered.depth.three_d = true;
    Push r;
    CHECK(nv50_emit_framebuffer(r.push, layered, &error) == S::Ok);
    h.run(r.push.words());
    CHECK(h.get(3, d3::ZETA_ARRAY_MODE) == (6u | (1u << 16)));
  }
  // A linear target: bit 31 and the pitch; no depth: ZETA_ENABLE 0.
  {
    Nv50Framebuffer lin;
    lin.color_count = 1;
    lin.color[0].address = kMemBase;
    lin.color[0].format = fmt::SURFACE_FORMAT_BGRA8_UNORM;
    lin.color[0].linear = true;
    lin.color[0].pitch = 2560;
    lin.color[0].width = 640;
    lin.color[0].height = 480;
    lin.width = 640;
    lin.height = 480;
    Pgraph h = bound_channel(0x50);
    Push q;
    CHECK(nv50_emit_framebuffer(q.push, lin, &error) == S::Ok);
    h.run(q.push.words());
    CHECK(h.illegal == 0 && h.get(3, d3::RT_HORIZ) == (0x80000000u | 2560) && h.get(3, d3::RT_TILE_MODE) == 0 && h.get(3, d3::ZETA_ENABLE) == 0);
    // The DATA_ERROR rules.
    Nv50Framebuffer with_z = lin;
    with_z.has_depth = true;
    with_z.depth = fb.depth;
    Push e;
    CHECK(nv50_emit_framebuffer(e.push, with_z, &error) == S::DataError && error == 0x12 && e.push.size() == 0);
    Nv50Framebuffer msaa = lin;
    msaa.ms_mode = d3::MULTISAMPLE_MODE_MS8;
    CHECK(nv50_emit_framebuffer(e.push, msaa, &error) == S::DataError && error == 0x17);
    Nv50Framebuffer mixed = fb;
    mixed.has_depth = false;
    mixed.color[1] = lin.color[0];
    CHECK(nv50_emit_framebuffer(e.push, mixed, &error) == S::DataError && error == 0x11);
    Nv50Framebuffer wide = fb;
    wide.color[0].format = fmt::SURFACE_FORMAT_RGBA32_FLOAT;
    wide.ms_mode = d3::MULTISAMPLE_MODE_MS8;
    CHECK(nv50_emit_framebuffer(e.push, wide, &error) == S::DataError && error == 0x1f);
    wide.ms_mode = 0x2;   // MS4: allowed
    CHECK(nv50_emit_framebuffer(e.push, wide, &error) == S::Ok && error == 0);
    e.push.clear();
    wide.ms_mode = d3::MULTISAMPLE_MODE_MS8_CS8;
    CHECK(nv50_emit_framebuffer(e.push, wide, &error) == S::DataError && error == 0x1f && e.push.size() == 0);
  }
  // Bad arguments.
  {
    Push e;
    Nv50Framebuffer b[9];
    for (Nv50Framebuffer& x : b) x = fb;
    b[0].color_count = 9;
    b[1].layers = 0;
    b[2].ms_mode = 7;
    b[3].color[0].address = 1ull << 40;
    b[4].color[1].tile_mode = 0x60;   // height code 6
    b[5].color[0].layer_stride = 2;
    b[6].depth.tile_mode = 0x7;      // not a tile mode
    b[7].width = 0x10000;
    b[8].depth.layers = 0;
    for (Nv50Framebuffer& x : b) CHECK(nv50_emit_framebuffer(e.push, x, &error) == S::BadArgument);
    CHECK(nv50_emit_framebuffer(e.push, fb, nullptr) == S::BadArgument);
    CHECK(e.push.size() == 0);
  }
}

// ---- 11.5 and viewports ----

void fixed_function() {
  Pgraph g = bound_channel(0xa5);
  Push p;
  Nv50Viewport v;
  v.index = 3;
  v.x = 10;
  v.y = 20;
  v.width = 300;
  v.height = 200;
  v.scale[0] = 0x43160000;
  v.translate[2] = 0x3f000000;
  CHECK(nv50_emit_viewport(p.push, v) == S::Ok);
  CHECK(nv50_emit_scissor(p.push, 2, true, 5, 100, 6, 200) == S::Ok);
  Nv50Clear c;
  c.buffers = kNv50ClearColor | kNv50ClearDepth;
  c.target = 5;
  c.layer = 3;
  c.color[1] = 0x3f800000;
  c.depth = 0x3f000000;
  CHECK(nv50_emit_clear(p.push, c) == S::Ok);
  Nv50Blend b;
  b.enable_mask = 0x81;
  b.src_rgb = fmt::BLEND_FACTOR_SRC_ALPHA;
  b.dst_rgb = fmt::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  b.equation_alpha = 0x800b;
  b.color[3] = 0x3f800000;
  CHECK(nv50_emit_blend(p.push, b) == S::Ok);
  CHECK(nv50_emit_depth(p.push, true, false, d3::DEPTH_TEST_FUNC_LEQUAL) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0);
  const uint32_t vo = 0x20 * 3, ho = 0x10 * 3;
  CHECK(g.get(3, d3::VIEWPORT_SCALE_X + vo) == 0x43160000 && g.get(3, d3::VIEWPORT_TRANSLATE_Z + vo) == 0x3f000000);
  CHECK(g.get(3, d3::VIEWPORT_HORIZ + ho) == (10u | (300u << 16)) && g.get(3, d3::VIEWPORT_VERT + ho) == (20u | (200u << 16)));
  CHECK(g.get(3, d3::DEPTH_RANGE_NEAR + ho) == 0 && g.get(3, d3::DEPTH_RANGE_FAR + ho) == 0x3f800000);
  CHECK(g.get(3, d3::SCISSOR_ENABLE + 0x20) == 1 && g.get(3, d3::SCISSOR_HORIZ + 0x20) == (5u | (100u << 16)));
  CHECK(g.get(3, d3::SCISSOR_VERT + 0x20) == (6u | (200u << 16)));
  CHECK(g.get(3, d3::CLEAR_COLOR + 4) == 0x3f800000 && g.get(3, d3::CLEAR_DEPTH) == 0x3f000000 && !g.has(3, d3::CLEAR_STENCIL));
  CHECK(g.get(3, d3::CLEAR_BUFFERS) == (0x3du | (5u << 6) | (3u << 10)));
  CHECK(g.get(3, d3::BLEND_INDEPENDENT) == 0 && g.get(3, d3::BLEND_COLOR + 12) == 0x3f800000);
  CHECK(g.get(3, d3::BLEND_EQUATION_RGB) == 0x8006 && g.get(3, d3::BLEND_FUNC_SRC_RGB) == 0x4302 && g.get(3, d3::BLEND_FUNC_DST_RGB) == 0x4303);
  CHECK(g.get(3, d3::BLEND_EQUATION_ALPHA) == 0x800b && g.get(3, d3::BLEND_FUNC_SRC_ALPHA) == 0x4001 && g.get(3, d3::BLEND_FUNC_DST_ALPHA) == 0x4000);
  CHECK(!g.has(3, d3::UNK1354));   // the gap between the two halves of the blend state is never written
  for (uint32_t i = 0; i < 8; ++i) CHECK(g.get(3, d3::BLEND_ENABLE + 4 * i) == ((i == 0 || i == 7) ? 1u : 0u));
  CHECK(g.get(3, d3::DEPTH_TEST_ENABLE) == 1 && g.get(3, d3::DEPTH_WRITE_ENABLE) == 0 && g.get(3, d3::DEPTH_TEST_FUNC) == 0x203);
  // Stencil only.
  Push q;
  Nv50Clear st;
  st.buffers = kNv50ClearStencil;
  st.stencil = 0x80;
  CHECK(nv50_emit_clear(q.push, st) == S::Ok);
  g.run(q.push.words());
  CHECK(g.get(3, d3::CLEAR_STENCIL) == 0x80 && g.get(3, d3::CLEAR_BUFFERS) == 2);
  // Refusals.
  Push e;
  Nv50Viewport bv = v;
  bv.index = 16;
  CHECK(nv50_emit_viewport(e.push, bv) == S::BadArgument);
  bv = v;
  bv.width = 0x10000;
  CHECK(nv50_emit_viewport(e.push, bv) == S::BadArgument);
  CHECK(nv50_emit_scissor(e.push, 16, true, 0, 1, 0, 1) == S::BadArgument);
  CHECK(nv50_emit_scissor(e.push, 0, true, 5, 4, 0, 1) == S::BadArgument);
  CHECK(nv50_emit_scissor(e.push, 0, true, 0, 0x10000, 0, 1) == S::BadArgument);
  Nv50Clear bc = c;
  bc.buffers = 0;
  CHECK(nv50_emit_clear(e.push, bc) == S::BadArgument);
  bc = c;
  bc.buffers |= 0x40;
  CHECK(nv50_emit_clear(e.push, bc) == S::BadArgument);
  bc = c;
  bc.target = 8;
  CHECK(nv50_emit_clear(e.push, bc) == S::BadArgument);
  bc = c;
  bc.layer = 0x800;
  CHECK(nv50_emit_clear(e.push, bc) == S::BadArgument);
  bc = st;
  bc.stencil = 0x100;
  CHECK(nv50_emit_clear(e.push, bc) == S::BadArgument);
  Nv50Blend bb = b;
  bb.enable_mask = 0x100;
  CHECK(nv50_emit_blend(e.push, bb) == S::BadArgument);
  bb = b;
  bb.equation_rgb = 0x8009;
  CHECK(nv50_emit_blend(e.push, bb) == S::BadArgument);
  bb = b;
  bb.dst_alpha = 0x4309;
  CHECK(nv50_emit_blend(e.push, bb) == S::BadArgument);
  CHECK(nv50_emit_depth(e.push, true, true, 0x208) == S::BadArgument);
  CHECK(nv50_emit_depth(e.push, true, true, 0x1ff) == S::BadArgument);
  CHECK(e.push.size() == 0);
  CHECK(nv50_emit_depth(e.push, false, false, 0x200) == S::Ok);   // NEVER
}

// ---- 11.2 ----

void programs() {
  Pgraph g = bound_channel(0xa3);
  Push p;
  Nv50VertexProgram vp;
  vp.offset = 0x40;
  vp.attr_enable[0] = 0xff;
  vp.attr_enable[1] = 0xf;
  vp.temps = 12;
  vp.results = 24;
  vp.map_size = 7;
  for (uint8_t i = 0; i < 7; ++i) vp.result_map[i] = static_cast<uint8_t>(0x10 + i);
  CHECK(nv50_emit_vertex_program(p.push, vp) == S::Ok);
  Nv50GeometryProgram gp;
  CHECK(nv50_emit_geometry_program(p.push, gp) == S::Ok);
  Nv50FragmentProgram fp;
  fp.offset = 0x1000;
  fp.temps = 8;
  fp.results = 5;
  fp.exports_z = true;
  fp.uses_kill = true;
  fp.interp_count = 6;
  fp.interp_offset = 1;
  fp.interp_nonflat = 4;
  fp.position_mask = 0x8;
  fp.multisample = 1;
  CHECK(nv50_emit_fragment_program(p.push, g.classes, fp) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0);
  CHECK(g.get(3, d3::VP_ATTR_EN) == 0xff && g.get(3, d3::VP_ATTR_EN + 4) == 0xf);
  CHECK(g.get(3, d3::VP_REG_ALLOC_RESULT) == 24 && g.get(3, d3::VP_RESULT_MAP_SIZE) == 7 && g.get(3, d3::VP_REG_ALLOC_TEMP) == 12);
  CHECK(g.get(3, d3::VP_RESULT_MAP) == 0x13121110 && g.get(3, d3::VP_RESULT_MAP + 4) == 0x00161514);
  CHECK(!g.has(3, d3::VP_RESULT_MAP + 8));
  CHECK(g.get(3, d3::VP_START_ID) == 0x40);
  CHECK(g.get(3, d3::GP_ENABLE) == 0 && !g.has(3, d3::GP_START_ID));
  CHECK(g.get(3, d3::FP_REG_ALLOC_TEMP) == 8 && g.get(3, d3::FP_RESULT_COUNT) == 5);
  CHECK(g.get(3, d3::FP_CONTROL) == ((1u << 8) | (1u << 20)));
  CHECK(g.get(3, d3::FP_INTERPOLANT_CTRL) == (6u | (1u << 8) | (4u << 16) | (8u << 24)));
  CHECK(g.get(3, d3::FP_MULTISAMPLE) == 1 && g.get(3, d3::FP_START_ID) == 0x1000);
  // The start id is written last, after the program's other state.
  int last_vp = -1, last_temp = -1;
  for (int i = 0; i < static_cast<int>(g.calls.size()); ++i) {
    if (g.calls[i].method == d3::VP_START_ID) last_vp = i;
    if (g.calls[i].method == d3::VP_REG_ALLOC_TEMP) last_temp = i;
  }
  CHECK(last_temp >= 0 && last_vp > last_temp);
  // A geometry program.
  Push q;
  Nv50GeometryProgram on;
  on.enable = true;
  on.offset = 0x80;
  on.temps = 4;
  on.results = 9;
  on.output_primitive = 3;
  on.vertex_count = 6;
  for (uint8_t i = 0; i < 9; ++i) on.result_map[i] = i;
  CHECK(nv50_emit_geometry_program(q.push, on) == S::Ok);
  g.run(q.push.words());
  CHECK(g.illegal == 0 && g.get(3, d3::GP_ENABLE) == 1 && g.get(3, d3::GP_REG_ALLOC_TEMP) == 4 && g.get(3, d3::GP_REG_ALLOC_RESULT) == 9);
  CHECK(g.get(3, d3::GP_RESULT_MAP_SIZE) == 9 && g.get(3, d3::GP_OUTPUT_PRIMITIVE_TYPE) == 3 && g.get(3, d3::GP_VERTEX_OUTPUT_COUNT) == 6);
  CHECK(g.get(3, d3::GP_RESULT_MAP) == 0x03020100 && g.get(3, d3::GP_RESULT_MAP + 8) == 0x08 && g.get(3, d3::GP_START_ID) == 0x80);
  // FP_MULTISAMPLE is 8597+: refused before GT215, not written there when 0.
  Pgraph old = bound_channel(0xa0);
  Push e;
  CHECK(nv50_emit_fragment_program(e.push, old.classes, fp) == S::Unsupported && e.push.size() == 0);
  fp.multisample = 0;
  CHECK(nv50_emit_fragment_program(e.push, old.classes, fp) == S::Ok);
  old.run(e.push.words());
  CHECK(old.illegal == 0 && !old.has(3, d3::FP_MULTISAMPLE));
  // Refusals.
  Push r;
  Nv50VertexProgram bv = vp;
  bv.offset = 0x20;
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::BadArgument);
  bv = vp;
  bv.offset = 1 << 19;
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::BadArgument);
  bv = vp;
  bv.temps = 0;
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::BadArgument);
  bv = vp;
  bv.map_size = 69;
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::BadArgument);
  bv.map_size = 68;   // all 17 map words
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::Ok);
  bv.results = 129;
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::BadArgument);
  bv.results = 128;
  CHECK(nv50_emit_vertex_program(r.push, bv) == S::Ok);
  r.push.clear();
  Nv50GeometryProgram bg = on;
  bg.output_primitive = 4;
  CHECK(nv50_emit_geometry_program(r.push, bg) == S::BadArgument);
  bg = on;
  bg.results = 129;
  CHECK(nv50_emit_geometry_program(r.push, bg) == S::BadArgument);
  bg = on;
  bg.vertex_count = 0;
  CHECK(nv50_emit_geometry_program(r.push, bg) == S::BadArgument);
  Nv50FragmentProgram bf = fp;
  bf.interp_nonflat = 7;
  CHECK(nv50_emit_fragment_program(r.push, g.classes, bf) == S::BadArgument);
  bf = fp;
  bf.position_mask = 0x10;
  CHECK(nv50_emit_fragment_program(r.push, g.classes, bf) == S::BadArgument);
  bf = fp;
  bf.multisample = 4;
  CHECK(nv50_emit_fragment_program(r.push, g.classes, bf) == S::BadArgument);
  CHECK(r.push.size() == 0);
}

// ---- SIFC uploads and constant buffers (11.2, 11.7, 7.5 step 8) ----

void uploads() {
  Pgraph g = bound_channel(0x86);
  // 0x8000 + 0x123 bytes to an address 0x37 past a 256-byte boundary: two chunks, the second starting inside a 256-byte block.
  std::vector<uint8_t> data(0x8123);
  for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7 + 3);
  const uint64_t target = kMemBase + 0x123437;
  g.write8(target - 1, 0xee);
  g.write8(target + data.size(), 0xee);
  Push p;
  CHECK(nv50_emit_sifc_upload(p.push, target, ArrayView<const uint8_t>(data.data(), data.size())) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0 && g.bad_access == 0 && g.bad_header == 0);
  CHECK(memcmp(g.at(target), data.data(), data.size()) == 0);
  CHECK(g.read8(target - 1) == 0xee && g.read8(target + data.size()) == 0xee);
  CHECK(g.count(4, d2::DST_ADDRESS_LOW) == 2 && g.count(4, d2::SIFC_DST_X_INT) == 2);
  // The 2D destination address is 256-byte aligned each time (Mesa's rule) and the rest is SIFC_DST_X.
  for (const Call& c : g.calls) {
    if (c.method == d2::DST_ADDRESS_LOW) CHECK((c.data & 0xff) == 0);
    if (c.method == d2::SIFC_DST_X_INT) CHECK(c.data < 0x100);
    if (c.method == d2::SIFC_WIDTH) CHECK(c.data <= 0x8000);
  }
  CHECK(g.get(4, d2::DST_PITCH) == 262144 && g.get(4, d2::DST_WIDTH) == 65536 && g.get(4, d2::DST_HEIGHT) == 1);
  CHECK(g.get(4, d2::SIFC_BITMAP_ENABLE) == 0 && g.get(4, d2::SIFC_DX_DU_INT) == 1 && g.get(4, d2::SIFC_DY_DV_INT) == 1);
  CHECK(g.get(4, d2::SIFC_WIDTH) == 0x123 && g.get(4, d2::SIFC_DST_X_INT) == ((target + 0x8000) & 0xff));
  // One byte.
  Push one;
  const uint8_t b = 0x42;
  CHECK(nv50_emit_sifc_upload(one.push, kMemBase + 0x300001, ArrayView<const uint8_t>(&b, 1)) == S::Ok);
  g.run(one.push.words());
  CHECK(g.read8(kMemBase + 0x300001) == 0x42 && g.read8(kMemBase + 0x300002) == 0);

  // A program into the FP segment, then CODE_CB_FLUSH.
  const uint64_t code = kMemBase + 0x100000;
  std::vector<uint8_t> program(64);
  for (size_t i = 0; i < program.size(); ++i) program[i] = static_cast<uint8_t>(0xc0 + i);
  Push q;
  CHECK(nv50_emit_program_upload(q.push, code, Nv50Stage::Fragment, 0x40, ArrayView<const uint8_t>(program.data(), program.size())) == S::Ok);
  g.calls.clear();
  g.run(q.push.words());
  CHECK(g.illegal == 0 && memcmp(g.at(code + (2 << 19) + 0x40), program.data(), program.size()) == 0);
  CHECK(g.calls.back().subchannel == 3 && g.calls.back().method == d3::CODE_CB_FLUSH && g.calls.back().data == 0);
  Push e;
  CHECK(nv50_emit_program_upload(e.push, code, Nv50Stage::Vertex, 0x41, ArrayView<const uint8_t>(program.data(), 64)) == S::BadArgument);
  CHECK(nv50_emit_program_upload(e.push, code, Nv50Stage::Vertex, 0, ArrayView<const uint8_t>(program.data(), 62)) == S::BadArgument);
  CHECK(nv50_emit_program_upload(e.push, code, Nv50Stage::Vertex, (1 << 19) - 0x40, ArrayView<const uint8_t>(program.data(), 64)) == S::Ok);
  e.push.clear();
  std::vector<uint8_t> big(0x80);
  CHECK(nv50_emit_program_upload(e.push, code, Nv50Stage::Vertex, (1 << 19) - 0x40, ArrayView<const uint8_t>(big.data(), big.size())) ==
        S::BadArgument);
  CHECK(nv50_emit_program_upload(e.push, code, Nv50Stage::Vertex, 0, ArrayView<const uint8_t>()) == S::BadArgument);
  CHECK(nv50_emit_sifc_upload(e.push, (1ull << 40) - 1, ArrayView<const uint8_t>(program.data(), 2)) == S::BadArgument);
  CHECK(e.push.size() == 0);
  // The upload and the flush are kept or dropped together.
  {
    Push full;
    CHECK(nv50_emit_program_upload(full.push, code, Nv50Stage::Vertex, 0, ArrayView<const uint8_t>(program.data(), 64)) == S::Ok);
    std::vector<uint32_t> words(full.push.size() - 1);
    Nv50PushBuffer push(ArrayView<uint32_t>(words.data(), words.size()));
    CHECK(nv50_emit_program_upload(push, code, Nv50Stage::Vertex, 0, ArrayView<const uint8_t>(program.data(), 64)) == S::Overflow);
    CHECK(push.size() == 0);
  }

  // Constant buffers: a definition and 3000 words (more than one header) at word offset 100, on 3D and on compute.
  for (int compute = 0; compute < 2; ++compute) {
    std::vector<uint32_t> words(3000);
    for (size_t i = 0; i < words.size(); ++i) words[i] = 0x10000000u + static_cast<uint32_t>(i) + (compute ? 0x01000000u : 0u);
    const uint64_t cb = kMemBase + 0x600000 + compute * 0x10000;
    Push c;
    CHECK(nv50_emit_cb_define(c.push, compute == 1, 7, cb, 0x10000) == S::Ok);
    CHECK(nv50_emit_cb_data(c.push, compute == 1, 7, 400, ArrayView<const uint32_t>(words.data(), words.size())) == S::Ok);
    g.run(c.push.words());
    CHECK(g.illegal == 0 && g.bad_access == 0);
    const uint32_t sc = compute ? 6 : 3;
    CHECK(g.get(sc, compute ? cp::CB_DEF_SET : d3::CB_DEF_SET) == (7u << 16));   // 64 KiB is size 0
    for (size_t i = 0; i < words.size(); ++i) CHECK(g.read32(cb + 400 + 4 * i) == words[i]);
    CHECK(g.read32(cb + 396) == 0 && g.read32(cb + 400 + 4 * words.size()) == 0);
  }
  Push d;
  CHECK(nv50_emit_cb_define(d.push, false, 9, kMemBase + 0x700000, 0x100) == S::Ok);
  g.run(d.push.words());
  CHECK(g.get(3, d3::CB_DEF_SET) == ((9u << 16) | 0x100));
  const uint32_t w = 1;
  CHECK(nv50_emit_cb_define(e.push, false, 128, kMemBase, 0x100) == S::BadArgument);
  CHECK(nv50_emit_cb_define(e.push, false, 1, kMemBase + 0x80, 0x100) == S::BadArgument);
  CHECK(nv50_emit_cb_define(e.push, false, 1, kMemBase, 0x10100) == S::BadArgument);
  CHECK(nv50_emit_cb_define(e.push, false, 1, kMemBase, 0x180 - 0x7f) == S::BadArgument);
  CHECK(nv50_emit_cb_data(e.push, false, 1, 0xfffc, ArrayView<const uint32_t>(&w, 1)) == S::Ok);
  e.push.clear();
  CHECK(nv50_emit_cb_data(e.push, false, 1, 0x10000, ArrayView<const uint32_t>(&w, 1)) == S::BadArgument);
  CHECK(nv50_emit_cb_data(e.push, false, 1, 2, ArrayView<const uint32_t>(&w, 1)) == S::BadArgument);
  CHECK(nv50_emit_cb_data(e.push, false, 128, 0, ArrayView<const uint32_t>(&w, 1)) == S::BadArgument);
  CHECK(nv50_emit_cb_data(e.push, false, 1, 0, ArrayView<const uint32_t>()) == S::BadArgument);
  CHECK(e.push.size() == 0);
  // SET_PROGRAM_CB fields.
  Push l;
  CHECK(nv50_emit_program_cb(l.push, Nv50Stage::Geometry, 3, 100, true) == S::Ok);
  g.run(l.push.words());
  CHECK(g.get(3, d3::SET_PROGRAM_CB) == (1u | (2u << 4) | (3u << 8) | (100u << 12)));
  CHECK(nv50_emit_program_cb(e.push, Nv50Stage::Vertex, 16, 1, true) == S::BadArgument);
  CHECK(nv50_emit_program_cb(e.push, Nv50Stage::Vertex, 1, 128, true) == S::BadArgument);
}

// ---- 11.3 ----

void textures() {
  const Nv50GfxClasses g84 = nv50_gfx_classes(nv50test::chip(0x84)), g80 = nv50_gfx_classes(nv50test::chip(0x50));
  Nv50TextureView v;
  v.address = 0x12345678ab;
  v.components = fmt::TIC_0_COMPONENTS_SIZES_A8B8G8R8;
  v.tile_mode = 0x120;   // height code 2, depth code 1
  v.width = 256;
  v.height = 128;
  v.depth = 1;
  v.last_level = 8;
  v.view_first_level = 2;
  v.view_last_level = 5;
  uint32_t t[8];
  CHECK(nv50_tic_entry(g84, v, t) == S::Ok);
  CHECK(t[0] == (0x8u | (2u << 6) | (2u << 9) | (2u << 12) | (2u << 15) | (2u << 18) | (3u << 21) | (4u << 24) | (5u << 27)));
  CHECK(t[1] == 0x345678ab);
  CHECK(t[2] == (0x12u | (1u << 14) | (2u << 22) | (1u << 25) | (1u << 12) | (1u << 30) | (1u << 31)));
  CHECK(t[3] == 0x00300000 && t[4] == (0x80000000u | 256) && t[5] == (128u | (1u << 16) | (8u << 28)));
  CHECK(t[6] == 0x03000000 && t[7] == ((5u << 4) | 2));
  // G80: the view's last level in word 5 and word 7 = 0.
  CHECK(nv50_tic_entry(g80, v, t) == S::Ok && t[5] == (128u | (1u << 16) | (5u << 28)) && t[7] == 0);
  // Unnormalised: no last level, no NORMALIZED_COORDS; sRGB sets bit 10.
  Nv50TextureView u = v;
  u.normalized = false;
  u.srgb = true;
  CHECK(nv50_tic_entry(g84, u, t) == S::Ok && (t[5] >> 28) == 0 && (t[2] >> 31) == 0 && (t[2] & (1u << 10)) != 0);
  // The 8-sample filter-resolve view: width << 2, height << 1, header controls.
  Nv50TextureView r = v;
  r.ms_x = 2;
  r.ms_y = 1;
  r.filter_resolve = true;
  CHECK(nv50_tic_entry(g84, r, t) == S::Ok && t[3] == 0x20000000 && t[4] == (0x80000000u | 1024) && (t[5] & 0xffff) == 256);
  CHECK(t[6] == 0x88000000);
  // Pitch and buffer views.
  Nv50TextureView p;
  p.kind = Nv50TextureKind::Pitch;
  p.address = 0x1000;
  p.components = fmt::TIC_0_COMPONENTS_SIZES_R8;
  p.pitch = 512;
  p.width = 500;
  p.height = 20;
  CHECK(nv50_tic_entry(g84, p, t) == S::Ok);
  CHECK(t[2] == ((7u << 14) | (1u << 18) | (1u << 30) | (1u << 31)) && t[3] == 512 && t[4] == 500 && t[5] == ((1u << 16) | 20));
  CHECK(t[6] == 0 && t[7] == 0);
  Nv50TextureView buf;
  buf.kind = Nv50TextureKind::Buffer;
  buf.address = 0x2000 + 48;
  buf.components = fmt::TIC_0_COMPONENTS_SIZES_R32_G32_B32_A32;
  buf.width = 1000;
  CHECK(nv50_tic_entry(g84, buf, t) == S::Ok);
  CHECK(t[1] == 0x2030 && t[2] == ((6u << 14) | (1u << 18) | (1u << 30)) && t[3] == 0 && t[4] == 1000 && t[5] == 0 && t[6] == 0 && t[7] == 0);
  // Refusals.
  Nv50TextureView b[12];
  for (Nv50TextureView& x : b) x = v;
  b[0].address = 1ull << 40;
  b[1].components = 0;
  b[2].components = 0x40;
  b[3].swizzle[2] = 1;
  b[4].data_type[0] = 8;
  b[5].tile_mode = 0x600;
  b[6].view_last_level = 9;
  b[7].view_first_level = 6;
  b[8].texture_type = 6;   // ONE_D_BUFFER is the Buffer kind
  b[9].width = 0;
  b[10].depth = 0x1000;
  b[11].ms_x = 4;
  for (Nv50TextureView& x : b) CHECK(nv50_tic_entry(g84, x, t) == S::BadArgument);
  Nv50TextureView bp = p;
  bp.pitch = 0x100001;
  CHECK(nv50_tic_entry(g84, bp, t) == S::BadArgument);
  bp.pitch = 500;   // not 32-byte aligned
  CHECK(nv50_tic_entry(g84, bp, t) == S::BadArgument);
  CHECK(nv50_tic_entry(g84, v, nullptr) == S::BadArgument);

  // TSC.
  Nv50SamplerState s;
  s.wrap_u = fmt::TSC_WRAP_WRAP;
  s.wrap_v = fmt::TSC_WRAP_MIRROR;
  s.wrap_p = fmt::TSC_WRAP_BORDER;
  s.depth_compare = true;
  s.compare_func = 3;
  s.max_anisotropy = 4;
  s.mag_filter = 1;
  s.min_filter = 2;
  s.mip_filter = 3;
  s.lod_bias = -256;
  s.min_lod = 0x100;
  s.max_lod = 0xc00;
  s.border[0] = 0x3f800000;
  s.border[3] = 0x3f000000;
  s.srgb_border[0] = 0x11;
  s.srgb_border[1] = 0x22;
  s.srgb_border[2] = 0x33;
  CHECK(nv50_tsc_entry(s, t) == S::Ok);
  CHECK(t[0] == (0u | (1u << 3) | (3u << 6) | (1u << 9) | (3u << 10) | (4u << 20)));
  CHECK(t[1] == (1u | (2u << 4) | (3u << 6) | (0x1f00u << 12)));
  CHECK(t[2] == (0x100u | (0xc00u << 12) | (0x11u << 24)) && t[3] == ((0x22u << 12) | (0x33u << 20)));
  CHECK(t[4] == 0x3f800000 && t[5] == 0 && t[6] == 0 && t[7] == 0x3f000000);
  Nv50SamplerState bs[7];
  for (Nv50SamplerState& x : bs) x = s;
  bs[0].wrap_u = 8;
  bs[1].mag_filter = 0;
  bs[2].mip_filter = 4;
  bs[3].lod_bias = 4096;
  bs[4].lod_bias = -4097;
  bs[5].min_lod = 0xc01;
  bs[6].max_lod = 0x1000;
  for (Nv50SamplerState& x : bs) CHECK(nv50_tsc_entry(x, t) == S::BadArgument);

  // Binding and flushing.
  Pgraph g = bound_channel(0x84);
  Push q;
  CHECK(nv50_emit_bind_texture(q.push, false, 2, 31, 2047, true) == S::Ok);
  CHECK(nv50_emit_bind_sampler(q.push, false, 1, 15, 0x1ff, true) == S::Ok);
  CHECK(nv50_emit_bind_texture(q.push, true, 0, 3, 9, true) == S::Ok);
  CHECK(nv50_emit_bind_sampler(q.push, true, 0, 2, 5, false) == S::Ok);
  CHECK(nv50_emit_texture_flush(q.push, false, -1, 7, true) == S::Ok);
  CHECK(nv50_emit_texture_flush(q.push, true, 3, -1, false) == S::Ok);
  g.run(q.push.words());
  CHECK(g.illegal == 0);
  CHECK(g.get(3, d3::BIND_TIC + 16) == ((2047u << 9) | (31u << 1) | 1));
  CHECK(g.get(3, d3::BIND_TSC + 8) == ((0x1ffu << 12) | (15u << 4) | 1));
  CHECK(g.get(6, cp::BIND_TIC) == ((9u << 9) | (3u << 1) | 1) && g.get(6, cp::BIND_TSC) == ((5u << 12) | (2u << 4)));
  CHECK(g.get(3, d3::TIC_FLUSH) == 0 && g.get(3, d3::TSC_FLUSH) == ((7u << 4) | 1) && g.get(3, d3::TEX_CACHE_CTL) == 0x20);
  CHECK(g.count(3, mthd_common::SERIALIZE) == 1);
  CHECK(g.get(6, cp::TIC_FLUSH) == ((3u << 4) | 1) && g.get(6, cp::TSC_FLUSH) == 0 && !g.has(6, cp::TEX_CACHE_CTL));
  Push e;
  CHECK(nv50_emit_bind_texture(e.push, false, 3, 0, 0, true) == S::BadArgument);
  CHECK(nv50_emit_bind_texture(e.push, false, 0, 32, 0, true) == S::BadArgument);
  CHECK(nv50_emit_bind_texture(e.push, false, 0, 0, 2048, true) == S::BadArgument);
  CHECK(nv50_emit_bind_sampler(e.push, false, 0, 16, 0, true) == S::BadArgument);
  CHECK(nv50_emit_bind_sampler(e.push, false, 0, 0, 0x200, true) == S::BadArgument);
  CHECK(nv50_emit_texture_flush(e.push, false, 2048, 0, false) == S::BadArgument);
  CHECK(e.push.size() == 0);
}

// ---- 11.4 ----

void vertices_and_draws() {
  Pgraph g = bound_channel(0x94);
  Push p;
  Nv50VertexBuffer vb;
  vb.slot = 5;
  vb.address = 0xab00001000;
  vb.size = 0x3000;
  vb.stride = 24;
  vb.per_instance = true;
  vb.divisor = 2;
  CHECK(nv50_emit_vertex_buffer(p.push, vb) == S::Ok);
  Nv50VertexBuffer off;
  off.slot = 6;
  off.enable = false;
  CHECK(nv50_emit_vertex_buffer(p.push, off) == S::Ok);
  const Nv50VertexAttrib attribs[2] = {{0, 5, 0, 0x2, 0x3f, false, false}, {3, 5, 12, 0xa, 0x12, false, true}};
  CHECK(nv50_emit_vertex_attribs(p.push, ArrayView<const Nv50VertexAttrib>(attribs, 2)) == S::Ok);
  CHECK(nv50_emit_vertex_flush(p.push) == S::Ok);
  Nv50Draw d;
  d.primitive = 5;
  d.first = 10;
  d.count = 30;
  d.instances = 3;
  d.first_instance = 4;
  CHECK(nv50_emit_draw(p.push, d) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0);
  const uint32_t o = 0x10 * 5;
  CHECK(g.get(3, d3::VERTEX_ARRAY_FETCH + o) == ((1u << 29) | 24) && g.addr(3, d3::VERTEX_ARRAY_START_HIGH + o, d3::VERTEX_ARRAY_START_LOW + o) == vb.address);
  CHECK(g.get(3, d3::VERTEX_ARRAY_DIVISOR + o) == 2);
  CHECK(g.addr(3, d3::VERTEX_ARRAY_LIMIT_HIGH + 8 * 5, d3::VERTEX_ARRAY_LIMIT_LOW + 8 * 5) == vb.address + 0x3000 - 1);
  CHECK(g.get(3, d3::VERTEX_ARRAY_PER_INSTANCE + 4 * 5) == 1);
  CHECK(g.get(3, d3::VERTEX_ARRAY_FETCH + 0x60) == 0 && !g.has(3, d3::VERTEX_ARRAY_START_HIGH + 0x60));
  CHECK(g.get(3, d3::VERTEX_ARRAY_ATTRIB) == (5u | (2u << 19) | (0x3fu << 25)));
  CHECK(g.get(3, d3::VERTEX_ARRAY_ATTRIB + 12) == (5u | (12u << 5) | (0xau << 19) | (0x12u << 25) | (1u << 31)));
  CHECK(g.count(3, d3::VERTEX_ARRAY_FLUSH) == 1);
  CHECK(g.begins == 3 && g.ends == 3 && g.get(3, d3::VB_INSTANCE_BASE) == 4);
  std::vector<uint32_t> begins;
  for (const Call& c : g.calls)
    if (c.method == d3::VERTEX_BEGIN_GL) begins.push_back(c.data);
  CHECK(begins.size() == 3 && begins[0] == 5 && begins[1] == (5u | (1u << 28)) && begins[2] == (5u | (1u << 28)));
  CHECK(g.get(3, d3::VERTEX_BUFFER_FIRST) == 10 && g.get(3, d3::VERTEX_BUFFER_COUNT) == 30);

  // Indexed draws in every size, with tails, and more indices than one header holds.
  for (int size = 0; size < 3; ++size) {
    const uint32_t bytes = size == 0 ? 1 : size == 1 ? 2 : 4;
    for (uint32_t count : {1u, 3u, 5u, 7u, 4097u}) {
      std::vector<uint32_t> indices(count);
      for (uint32_t i = 0; i < count; ++i) indices[i] = (i * 2654435761u) & (bytes == 4 ? 0xffffffffu : (1u << (8 * bytes)) - 1);
      std::vector<uint8_t> raw(count * bytes);
      for (uint32_t i = 0; i < count; ++i)
        for (uint32_t b = 0; b < bytes; ++b) raw[i * bytes + b] = static_cast<uint8_t>(indices[i] >> (8 * b));
      Nv50IndexedDraw id;
      id.primitive = 4;
      id.indices = ArrayView<const uint8_t>(raw.data(), raw.size());
      id.size = size == 0 ? Nv50IndexSize::U8 : size == 1 ? Nv50IndexSize::U16 : Nv50IndexSize::U32;
      id.base_vertex = -3;
      id.instances = 2;
      id.restart = size == 1;
      id.restart_index = 0xffff;
      Pgraph h = bound_channel(0x94);
      Push q;
      CHECK(nv50_emit_draw_indexed(q.push, id) == S::Ok);
      h.run(q.push.words());
      CHECK(h.illegal == 0 && h.bad_header == 0 && h.begins == 2 && h.ends == 2);
      CHECK(h.elements.size() == 2 * count);
      bool same = h.elements.size() == 2 * count;
      for (uint32_t i = 0; same && i < 2 * count; ++i) same = h.elements[i] == indices[i % count];
      CHECK(same);
      CHECK(h.get(3, d3::VB_ELEMENT_BASE) == static_cast<uint32_t>(-3) && h.get(3, d3::PRIM_RESTART_ENABLE) == (size == 1 ? 1u : 0u));
      if (size == 1) CHECK(h.get(3, d3::PRIM_RESTART_INDEX) == 0xffff);
      // Only a tail that does not fill a word goes through U32.
      int u32 = h.count(3, d3::VB_ELEMENT_U32);
      if (size != 2) CHECK(u32 == static_cast<int>(2 * (count % (4 / bytes))));
    }
  }
  // Refusals.
  Push e;
  Nv50VertexBuffer bvb = vb;
  bvb.slot = 16;
  CHECK(nv50_emit_vertex_buffer(e.push, bvb) == S::BadArgument);
  bvb = vb;
  bvb.stride = 0x1000;
  CHECK(nv50_emit_vertex_buffer(e.push, bvb) == S::BadArgument);
  bvb = vb;
  bvb.size = 0;
  CHECK(nv50_emit_vertex_buffer(e.push, bvb) == S::BadArgument);
  bvb = vb;
  bvb.address = (1ull << 40) - 8;
  CHECK(nv50_emit_vertex_buffer(e.push, bvb) == S::BadArgument);
  Nv50VertexAttrib ba[1] = {attribs[0]};
  ba[0].offset = 0x4000;
  CHECK(nv50_emit_vertex_attribs(e.push, ArrayView<const Nv50VertexAttrib>(ba, 1)) == S::BadArgument);
  ba[0] = attribs[0];
  ba[0].buffer = 16;
  CHECK(nv50_emit_vertex_attribs(e.push, ArrayView<const Nv50VertexAttrib>(ba, 1)) == S::BadArgument);
  ba[0] = attribs[0];
  ba[0].index = 16;
  CHECK(nv50_emit_vertex_attribs(e.push, ArrayView<const Nv50VertexAttrib>(ba, 1)) == S::BadArgument);
  ba[0] = attribs[0];
  ba[0].format = 0;
  CHECK(nv50_emit_vertex_attribs(e.push, ArrayView<const Nv50VertexAttrib>(ba, 1)) == S::BadArgument);
  CHECK(nv50_emit_vertex_attribs(e.push, ArrayView<const Nv50VertexAttrib>()) == S::BadArgument);
  Nv50Draw bd = d;
  bd.primitive = 0xe;
  CHECK(nv50_emit_draw(e.push, bd) == S::BadArgument);
  bd = d;
  bd.count = 0;
  CHECK(nv50_emit_draw(e.push, bd) == S::BadArgument);
  bd = d;
  bd.instances = 0;
  CHECK(nv50_emit_draw(e.push, bd) == S::BadArgument);
  const uint8_t three[3] = {1, 2, 3};
  Nv50IndexedDraw bi;
  bi.indices = ArrayView<const uint8_t>(three, 3);
  bi.size = Nv50IndexSize::U16;   // 3 bytes is not a whole number of U16 indices
  CHECK(nv50_emit_draw_indexed(e.push, bi) == S::BadArgument);
  bi.size = Nv50IndexSize::U8;
  bi.primitive = 0xe;
  CHECK(nv50_emit_draw_indexed(e.push, bi) == S::BadArgument);
  CHECK(e.push.size() == 0);
  // An indexed draw that does not fit leaves nothing behind.
  {
    std::vector<uint8_t> raw(4000 * 4, 1);
    Nv50IndexedDraw big;
    big.indices = ArrayView<const uint8_t>(raw.data(), raw.size());
    std::vector<uint32_t> words(1000);
    Nv50PushBuffer push(ArrayView<uint32_t>(words.data(), words.size()));
    CHECK(nv50_emit_draw_indexed(push, big) == S::Overflow && push.size() == 0);
  }
}

// ---- 11.7 ----

void two_d_and_m2mf() {
  Pgraph g = bound_channel(0xaa);
  Push p;
  Nv50Surface2d dst;
  dst.address = 0xab12345600;
  dst.format = fmt::SURFACE_FORMAT_BGRA8_UNORM;
  dst.linear = false;
  dst.tile_mode = 0x10;
  dst.depth = 1;
  dst.width = 800;
  dst.height = 600;
  Nv50Surface2d src;
  src.address = 0x1000;
  src.format = fmt::SURFACE_FORMAT_BGRA8_UNORM;
  src.pitch = 1600;
  src.width = 400;
  src.height = 300;
  CHECK(nv50_emit_2d_surface(p.push, true, dst) == S::Ok);
  CHECK(nv50_emit_2d_surface(p.push, false, src) == S::Ok);
  Nv50Blit b;
  b.dst_x = 10;
  b.dst_y = 20;
  b.dst_w = 800;
  b.dst_h = 600;
  b.src_x = 1;
  b.src_y = 2;
  b.src_w = 400;
  b.src_h = 300;
  b.bilinear = true;
  CHECK(nv50_emit_2d_blit(p.push, b) == S::Ok);
  CHECK(nv50_emit_2d_fill(p.push, fmt::SURFACE_FORMAT_BGRA8_UNORM, 0xff00ff00, 5, 6, 50, 60) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0);
  CHECK(g.get(4, d2::DST_FORMAT) == 0xcf && g.get(4, d2::DST_LINEAR) == 0 && g.get(4, d2::DST_BLOCK_DIMENSIONS) == 0x10);
  CHECK(g.get(4, d2::DST_DEPTH) == 1 && g.get(4, d2::DST_LAYER) == 0 && g.get(4, d2::DST_WIDTH) == 800 && g.get(4, d2::DST_HEIGHT) == 600);
  CHECK(g.addr(4, d2::DST_ADDRESS_HIGH, d2::DST_ADDRESS_LOW) == dst.address);
  CHECK(g.get(4, d2::SRC_LINEAR) == 1 && g.get(4, d2::SRC_PITCH) == 1600 && g.addr(4, d2::SRC_ADDRESS_HIGH, d2::SRC_ADDRESS_LOW) == 0x1000);
  CHECK(g.get(4, d2::BLIT_CONTROL) == 0x11);
  CHECK(g.get(4, d2::BLIT_DST_X) == 10 && g.get(4, d2::BLIT_DST_Y) == 20 && g.get(4, d2::BLIT_DST_W) == 800 && g.get(4, d2::BLIT_DST_H) == 600);
  CHECK(g.get(4, d2::BLIT_DU_DX_FRACT) == 0x80000000u && g.get(4, d2::BLIT_DU_DX_INT) == 0);   // 0.5
  CHECK(g.get(4, d2::BLIT_DV_DY_FRACT) == 0x80000000u && g.get(4, d2::BLIT_DV_DY_INT) == 0);
  CHECK(g.get(4, d2::BLIT_SRC_X_INT) == 1 && g.get(4, d2::BLIT_SRC_Y_INT) == 2);
  CHECK(g.calls.back().method == d2::DRAW_POINT32_Y + 8);
  CHECK(g.get(4, d2::DRAW_SHAPE) == 4 && g.get(4, d2::DRAW_COLOR_FORMAT) == 0xcf && g.get(4, d2::DRAW_COLOR) == 0xff00ff00);
  CHECK(g.get(4, d2::DRAW_POINT32_X) == 5 && g.get(4, d2::DRAW_POINT32_Y) == 6 && g.get(4, d2::DRAW_POINT32_X + 8) == 50);
  // The blit runs on BLIT_SRC_Y_INT: it is the last method of the blit.
  int src_y = -1, src_x = -1;
  for (int i = 0; i < static_cast<int>(g.calls.size()); ++i) {
    if (g.calls[i].method == d2::BLIT_SRC_Y_INT) src_y = i;
    if (g.calls[i].method == d2::BLIT_SRC_X_INT) src_x = i;
  }
  CHECK(src_y > src_x);
  // An enlarging blit by 3: 1/3 in 32.32.
  Push q;
  Nv50Blit third = b;
  third.src_w = 100;
  third.dst_w = 300;
  CHECK(nv50_emit_2d_blit(q.push, third) == S::Ok);
  g.run(q.push.words());
  CHECK(g.get(4, d2::BLIT_DU_DX_FRACT) == 0x55555555u && g.get(4, d2::BLIT_DU_DX_INT) == 0);
  Push e;
  Nv50Surface2d bs = dst;
  bs.tile_mode = 0x7;
  CHECK(nv50_emit_2d_surface(e.push, true, bs) == S::BadArgument);
  bs = src;
  bs.pitch = 0;
  CHECK(nv50_emit_2d_surface(e.push, false, bs) == S::BadArgument);
  bs = src;
  bs.width = 0;
  CHECK(nv50_emit_2d_surface(e.push, false, bs) == S::BadArgument);
  Nv50Blit bb = b;
  bb.dst_w = 0;
  CHECK(nv50_emit_2d_blit(e.push, bb) == S::BadArgument);
  CHECK(nv50_emit_2d_fill(e.push, 0xcf, 0, 5, 5, 5, 6) == S::BadArgument);
  CHECK(nv50_emit_2d_fill(e.push, 0x100, 0, 5, 5, 6, 6) == S::BadArgument);
  CHECK(e.push.size() == 0);

  // M2MF: a linear copy of 300 KB (three passes), run on the memory model.
  {
    Pgraph h = bound_channel(0xa8);
    const uint64_t a = kMemBase + 0x10000, z = kMemBase + 0x200000;
    const uint32_t n = 300 * 1024 + 5;
    for (uint32_t i = 0; i < n; ++i) h.write8(a + i, static_cast<uint8_t>(i * 13 + 1));
    Push c;
    CHECK(nv50_emit_m2mf_linear(c.push, a, z, n) == S::Ok);
    h.run(c.push.words());
    CHECK(h.illegal == 0 && h.bad_access == 0 && h.copies == 3);
    CHECK(memcmp(h.at(z), h.at(a), n) == 0 && h.read8(z + n) == 0);
    for (const Call& x : h.calls)
      if (x.method == mf::LINE_COUNT) CHECK(x.data == 1);
  }
  // A rectangle copy with pitches, more than 2047 lines.
  {
    Pgraph h = bound_channel(0x50);
    Nv50M2mfCopy c;
    c.src.address = kMemBase + 0x1000;
    c.src.pitch = 100;
    c.dst.address = kMemBase + 0x200000;
    c.dst.pitch = 120;
    c.line_bytes = 90;
    c.lines = 5000;
    for (uint32_t i = 0; i < 100 * 5000; ++i) h.write8(c.src.address + i, static_cast<uint8_t>(i % 251));
    Push q2;
    uint32_t error = 1;
    CHECK(nv50_emit_m2mf_copy(q2.push, c, &error) == S::Ok && error == 0);
    h.run(q2.push.words());
    CHECK(h.illegal == 0 && h.bad_access == 0 && h.copies == 3);
    bool same = true;
    for (uint32_t l = 0; same && l < 5000; ++l) {
      same = memcmp(h.at(c.dst.address + uint64_t{l} * 120), h.at(c.src.address + uint64_t{l} * 100), 90) == 0;
      same = same && h.read8(c.dst.address + uint64_t{l} * 120 + 90) == 0;
    }
    CHECK(same);
    // DATA_ERROR for pitches shorter than a line.
    Push e2;
    Nv50M2mfCopy bad = c;
    bad.src.pitch = 89;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::DataError && error == 0x51);
    bad = c;
    bad.dst.pitch = 80;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::DataError && error == 0x53);
    bad.lines = 1;   // one line: pitch does not matter
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::Ok && error == 0);
  }
  // Linear to tiled and back, through the block-linear layout of 9.6.
  {
    Pgraph h = bound_channel(0x96);
    const uint32_t row = 256, rows = 64;
    const uint64_t lin = kMemBase + 0x10000, tiled = kMemBase + 0x100000, back = kMemBase + 0x300000;
    for (uint32_t i = 0; i < row * rows; ++i) h.write8(lin + i, static_cast<uint8_t>(i * 31 + 7));
    Nv50M2mfCopy to;
    to.src.address = lin + row * 3 + 16;
    to.src.pitch = row;
    to.dst.linear = false;
    to.dst.address = tiled;
    to.dst.tile_mode = 0x20;
    to.dst.row_bytes = row;
    to.dst.height = rows;
    to.dst.x_bytes = 16;
    to.dst.y = 3;
    to.line_bytes = 200;
    to.lines = 50;
    uint32_t error = 0;
    Push c;
    CHECK(nv50_emit_m2mf_copy(c.push, to, &error) == S::Ok);
    Nv50M2mfCopy from;
    from.src = to.dst;
    from.dst.address = back + row * 3 + 16;
    from.dst.pitch = row;
    from.line_bytes = 200;
    from.lines = 50;
    CHECK(nv50_emit_m2mf_copy(c.push, from, &error) == S::Ok);
    h.run(c.push.words());
    CHECK(h.illegal == 0 && h.bad_access == 0 && h.copies == 2);
    CHECK(h.get(5, mf::TILING_MODE_IN) == 0x20 && h.get(5, mf::TILING_PITCH_IN) == row && h.get(5, mf::TILING_HEIGHT_IN) == rows);
    CHECK(h.get(5, mf::TILING_POSITION_IN) == ((3u << 16) | 16) && h.get(5, mf::LINEAR_OUT) == 1);
    bool same = true;
    for (uint32_t l = 3; same && l < 53; ++l) same = memcmp(h.at(back + l * row + 16), h.at(lin + l * row + 16), 200) == 0;
    CHECK(same);
    // The tiled copy really is not linear: byte (16, 4) sits where 9.6 puts it.
    Nv50Level level;
    level.pitch = row;
    level.rows = rows;
    level.tile_mode = 0x20;
    uint64_t offset = 0;
    CHECK(nv50_block_linear_offset(level, 16, 4, 0, &offset) && offset != 4 * row + 16);
    CHECK(h.read8(tiled + offset) == h.read8(lin + 4 * row + 16));
    // Refusals.
    Push e2;
    Nv50M2mfCopy bad = to;
    bad.dst.row_bytes = 65600;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::Unsupported);
    bad = to;
    bad.dst.y = 20;   // 20 + 50 rows > 64
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::BadArgument);
    bad = to;
    bad.dst.x_bytes = 100;   // 100 + 200 > 256
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::BadArgument);
    bad = to;
    bad.dst.tile_mode = 0x70;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::BadArgument);
    bad = to;
    bad.dst.z = 1;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::BadArgument);
    bad = to;
    bad.src.address = (1ull << 40) - 100;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::BadArgument);
    bad = to;
    bad.lines = 0;
    CHECK(nv50_emit_m2mf_copy(e2.push, bad, &error) == S::BadArgument);
    CHECK(nv50_emit_m2mf_copy(e2.push, to, nullptr) == S::BadArgument);
    CHECK(nv50_emit_m2mf_linear(e2.push, 0, (1ull << 40) - 4, 8) == S::BadArgument);
    CHECK(nv50_emit_m2mf_linear(e2.push, 0, 0, 0) == S::BadArgument);
    CHECK(e2.push.size() == 0);
  }
}

// ---- 11.8 ----

void queries() {
  const Nv50GfxClasses g84 = nv50_gfx_classes(nv50test::chip(0x84)), gt200 = nv50_gfx_classes(nv50test::chip(0xa0));
  // The table's values from their fields.
  uint32_t w = 0;
  Nv50QueryGet fence;
  fence.unk4 = true;
  fence.short_report = true;
  CHECK(nv50_query_get_word(g84, fence, &w) && w == kNv50QueryFence);
  Nv50QueryGet occlusion;
  occlusion.mode = 2;
  occlusion.select = 1;
  CHECK(nv50_query_get_word(g84, occlusion, &w) && w == kNv50QueryOcclusion);
  Nv50QueryGet generated;
  generated.mode = 2;
  generated.unit = 5;
  generated.counter = true;
  generated.select = 6;
  CHECK(nv50_query_get_word(g84, generated, &w) && w == kNv50QueryPrimitivesGenerated);
  generated.select = 5;
  CHECK(nv50_query_get_word(g84, generated, &w) && w == kNv50QueryPrimitivesEmitted);
  Nv50QueryGet ts;
  ts.mode = 2;
  ts.unit = 5;
  CHECK(nv50_query_get_word(g84, ts, &w) && w == kNv50QueryTimestamp);
  ts.mode = 0;
  ts.unk4 = true;
  CHECK(nv50_query_get_word(g84, ts, &w) && w == kNv50QueryEndMarker);
  Nv50QueryGet stats;
  stats.mode = 2;
  stats.unit = 1;
  stats.counter = true;
  CHECK(nv50_query_get_word(g84, stats, &w) && w == 0x00801002);   // the first pipeline statistic of the table
  stats.unit = 0xa;
  stats.select = 9;
  CHECK(nv50_query_get_word(g84, stats, &w) && w == 0x0980a002);   // the last
  Nv50QueryGet idx;
  idx.index = 2;
  CHECK(!nv50_query_get_word(g84, idx, &w) && nv50_query_get_word(gt200, idx, &w) && w == ((2u << 5) | 0xf000));
  Nv50QueryGet bad;
  bad.mode = 3;
  CHECK(!nv50_query_get_word(g84, bad, &w));
  bad = fence;
  bad.select = 16;
  CHECK(!nv50_query_get_word(g84, bad, &w));
  CHECK(!nv50_query_get_word(g84, fence, nullptr));

  // The fence and a long report run on the model.
  Pgraph g = bound_channel(0xa0);
  const uint64_t f = kMemBase + 0x500000;
  Push p;
  CHECK(nv50_emit_fence(p.push, f, 77) == S::Ok);
  CHECK(nv50_emit_query(p.push, f + 0x40, 5, kNv50QueryOcclusion) == S::Ok);
  CHECK(nv50_emit_streamout_offset_query(p.push, gt200, f + 0x80, 6, 3) == S::Ok);
  CHECK(nv50_emit_counters(p.push, gt200, 0x201, 0x11) == S::Ok);
  CHECK(nv50_emit_condition(p.push, f + 0x40, 2) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0 && g.reports == 3);
  CHECK(g.read32(f) == 77 && g.read32(f + 4) == 0);   // short: only the sequence
  CHECK(g.read32(f + 0x40) == 5 && g.read32(f + 0x44) == 0x1234);
  CHECK(g.get(3, d3::QUERY_GET) == (kNv50QueryStreamOutOffset | (3u << 5)));
  CHECK(g.get(3, d3::COUNTER_ENABLE) == 0x201 && g.get(3, d3::COUNTER_RESET) == 0x11);
  CHECK(g.addr(3, d3::COND_ADDRESS_HIGH, d3::COND_ADDRESS_LOW) == f + 0x40 && g.get(3, d3::COND_MODE) == 2);
  Push e;
  CHECK(nv50_emit_query(e.push, f + 4, 1, kNv50QueryOcclusion) == S::BadArgument);   // a long report needs 16 bytes alignment
  CHECK(nv50_emit_fence(e.push, f + 2, 1) == S::BadArgument);
  CHECK(nv50_emit_fence(e.push, 1ull << 40, 1) == S::BadArgument);
  CHECK(nv50_emit_streamout_offset_query(e.push, g84, f, 1, 0) == S::Unsupported);
  CHECK(nv50_emit_streamout_offset_query(e.push, gt200, f, 1, 4) == S::BadArgument);
  CHECK(nv50_emit_counters(e.push, nv50_gfx_classes(nv50test::chip(0x50)), 0x400, 0) == S::BadArgument);   // UNK0A is G84+
  CHECK(nv50_emit_counters(e.push, g84, 0x800, 0) == S::BadArgument);
  CHECK(nv50_emit_counters(e.push, g84, 0, 0x20) == S::BadArgument);
  CHECK(nv50_emit_condition(e.push, f, 5) == S::BadArgument);
  CHECK(nv50_emit_condition(e.push, f + 8, 1) == S::BadArgument);
  CHECK(e.push.size() == 0);
  CHECK(nv50_emit_fence(e.push, f + 4, 1) == S::Ok);   // a short report needs only 4 bytes
}

// ---- 11.9 ----

void compute_launch() {
  Pgraph g = bound_channel(0xa3);
  const uint32_t params[3] = {0x11, 0x22, 0x33};
  Nv50ComputeLaunch l;
  l.program_offset = 0;
  l.shared_bytes = 100;
  l.registers = 16;
  l.params = ArrayView<const uint32_t>(params, 3);
  l.block[0] = 16;
  l.block[1] = 8;
  l.block[2] = 2;
  l.grid[0] = 40;
  l.grid[1] = 30;
  l.grid[2] = 3;
  l.barriers = 1;
  Push p;
  CHECK(nv50_emit_compute_launch(p.push, l) == S::Ok);
  g.run(p.push.words());
  CHECK(g.illegal == 0);
  CHECK(g.get(6, cp::CP_START_ID) == 0 && g.get(6, cp::CP_REG_ALLOC_TEMP) == 16);
  CHECK(g.get(6, cp::SHARED_SIZE) == ((100 + 12 + 0x14 + 0x3f) & ~0x3fu));
  CHECK(g.get(6, cp::USER_PARAM_COUNT) == (4u << 8));
  CHECK(g.get(6, cp::USER_PARAM + 4) == 0x11 && g.get(6, cp::USER_PARAM + 12) == 0x33 && !g.has(6, cp::USER_PARAM + 16));
  CHECK(g.get(6, cp::BLOCKDIM_XY) == (16u | (8u << 16)) && g.get(6, cp::BLOCKDIM_Z) == 2);
  CHECK(g.get(6, cp::BLOCK_ALLOC) == ((1u << 16) | 256) && g.get(6, cp::BLOCKDIM_LATCH) == 1);
  CHECK(g.get(6, cp::GRIDDIM) == (40u | (30u << 16)) && g.get(6, cp::GRIDID) == 1);
  CHECK(g.launches == 3 && g.launch_z.size() == 3);
  for (uint32_t z = 0; z < 3 && z < g.launch_z.size(); ++z) CHECK(g.launch_z[z] == (3u | (z << 16)));
  CHECK(g.calls.back().method == mthd_common::SERIALIZE && g.calls.back().subchannel == 6);
  // No parameters.
  Push q;
  Nv50ComputeLaunch none = l;
  none.params = ArrayView<const uint32_t>();
  none.grid[2] = 1;
  CHECK(nv50_emit_compute_launch(q.push, none) == S::Ok);
  Pgraph h = bound_channel(0x50);
  h.run(q.push.words());
  CHECK(h.illegal == 0 && h.get(6, cp::USER_PARAM_COUNT) == (1u << 8) && h.launches == 1 && h.get(6, cp::SHARED_SIZE) == 0x80);
  // Refusals.
  Push e;
  Nv50ComputeLaunch b[9];
  for (Nv50ComputeLaunch& x : b) x = l;
  b[0].program_offset = 0x10;
  b[1].registers = 0;
  b[2].block[0] = 0;
  b[3].block[0] = 256;   // 256 x 8 x 2 = 4096: fine
  b[4].block[1] = 0x10000;
  b[5].grid[2] = 0;
  b[6].grid[0] = 0x10000;
  b[7].barriers = 0x100;
  b[8].block[0] = 0x1000;
  b[8].block[1] = 0x10;   // 0x1000 x 0x10 x 2 threads > 0xffff
  for (int i = 0; i < 9; ++i) CHECK(nv50_emit_compute_launch(e.push, b[i]) == (i == 3 ? S::Ok : S::BadArgument));
  e.push.clear();
  std::vector<uint32_t> many(64, 1);
  Nv50ComputeLaunch too_many = l;
  too_many.params = ArrayView<const uint32_t>(many.data(), 64);
  CHECK(nv50_emit_compute_launch(e.push, too_many) == S::BadArgument);
  too_many.params = ArrayView<const uint32_t>(many.data(), 63);
  CHECK(nv50_emit_compute_launch(e.push, too_many) == S::Ok);
  Pgraph k = bound_channel(0xa5);
  k.run(e.push.words());
  CHECK(k.illegal == 0 && k.get(6, cp::USER_PARAM + 63 * 4) == 1);
}

// ---- Every emitter keeps all or nothing ----

void all_or_nothing() {
  const Nv50GfxClasses c = nv50_gfx_classes(nv50test::chip(0xa3));
  const uint8_t bytes[300] = {1};
  const uint32_t words[3000] = {2};
  auto check = [](const char* name, auto&& emit) {
    Push full;
    if (emit(full.push) != S::Ok) {
      printf("all_or_nothing: %s did not succeed\n", name);
      ++nv50test::g_failed;
      return;
    }
    const uint32_t need = full.push.size();
    for (uint32_t size = 0; size < need; ++size) {
      std::vector<uint32_t> w(size + 1);
      Nv50PushBuffer push(ArrayView<uint32_t>(w.data(), size));
      CHECK(push.single(0, 0x100, 0) == (size > 1));   // something already there
      const uint32_t before = push.size();
      if (before + need <= size) continue;
      CHECK(emit(push) == S::Overflow);
      CHECK(push.size() == before);
    }
  };
  check("cb_data", [&](Nv50PushBuffer& p) { return nv50_emit_cb_data(p, false, 1, 0, ArrayView<const uint32_t>(words, 3000)); });
  check("sifc", [&](Nv50PushBuffer& p) { return nv50_emit_sifc_upload(p, 0x1001, ArrayView<const uint8_t>(bytes, 300)); });
  check("m2mf", [&](Nv50PushBuffer& p) { return nv50_emit_m2mf_linear(p, 0, 0x100000, 300000); });
  check("draw", [&](Nv50PushBuffer& p) {
    Nv50Draw d;
    d.count = 3;
    d.instances = 4;
    return nv50_emit_draw(p, d);
  });
  check("compute", [&](Nv50PushBuffer& p) {
    Nv50ComputeLaunch l;
    l.registers = 4;
    l.grid[2] = 5;
    return nv50_emit_compute_launch(p, l);
  });
  check("fragment", [&](Nv50PushBuffer& p) {
    Nv50FragmentProgram fp;
    fp.temps = 2;
    return nv50_emit_fragment_program(p, c, fp);
  });
  check("blend", [&](Nv50PushBuffer& p) { return nv50_emit_blend(p, Nv50Blend{}); });
  for (int s = 0; s < 5; ++s) CHECK(nv50_gfx_status_name(static_cast<S>(s))[0] != '?');
}

}  // namespace

int main() {
  classes_and_scratch();
  initial_state_values();
  framebuffer();
  fixed_function();
  programs();
  uploads();
  textures();
  vertices_and_draws();
  two_d_and_m2mf();
  queries();
  compute_launch();
  all_or_nothing();
  return nv50test::report("Nv50GraphicsTest");
}
