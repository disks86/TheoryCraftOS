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

// The 3D class KEPLER_A / KEPLER_B against docs/Hardware/Nvidia/NVE0Kepler.md 11.4 and 11.9 and the method tables of
// NVE0Kepler.Methods3D.md, with the method offsets and field positions written here as literals from the document (not taken from the
// generated header): SET_OBJECT on GK104 (0xa097) and GK110 (0xa197); the 11.9 initial state; render targets, viewports, scissors,
// clears, programs, constant buffers (inline loads through increase-once headers), vertex streams and attributes, blending, depth,
// culling, colour masks, cache invalidations, draws and indexed draws per instance, the report-semaphore fence; every refusal before a
// word is written and a full push buffer taken back whole. Texture headers and samplers against NVC0Fermi.TextureHeaders.md. The SM 3.0
// and SM 3.5 backends of the ShaderIsa unit compile a vertex and a fragment program, which are placed (header at 0x30 in a 0x80 block)
// and turned into SET_PIPELINE_* values; the instance offers the backend. End to end on the VRAM and register models: a 3D channel on
// PGRAPH's runlist, the programs and constants in VRAM, a block-linear colour and a ZF32 depth target cleared, a constant buffer loaded
// inline, a draw and an instanced indexed draw, and the fence, all read back by the independent host model (FakeNvKeplerHost).
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKepler3dMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
namespace gpu = hardware::gpu;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kOne = 0x3f800000u, kHalf = 0x3f000000u, kZero = 0;

mf::NvMemFifoChip memfifo(uint16_t chipset) {
  mf::NvMemFifoChip m;
  CHECK(nvk_memfifo_chip(nvktest::chip(chipset), &m) == NvKeplerStatus::Ok);
  return m;
}

struct Writer {
  explicit Writer(uint32_t words = 4096, uint16_t chipset = 0xe4) : buffer(words, 0), push(memfifo(chipset), ArrayView<uint32_t>(buffer.data(), buffer.size())) {}
  std::vector<uint32_t> buffer;
  mf::NvMemFifoPushWriter push;
};

struct Call {
  uint32_t subchannel, method, value;
};

// Every method call of the stream, decoded by the MemoryAndFifo reader (10.7): an increasing header steps the method per word, an
// increase-once header after the first word, a non-increasing one never; an immediate carries its value in the header.
std::vector<Call> calls(const mf::NvMemFifoPushWriter& push) {
  std::vector<Call> out;
  mf::NvMemFifoPushReader reader(memfifo(0xe4), push.words());
  mf::NvMemFifoPushCommand c;
  while (reader.next(&c)) {
    if (c.kind == mf::NvMemFifoPushKind::Immediate) {
      out.push_back({c.subchannel, c.method, c.value});
      continue;
    }
    for (uint64_t k = 0; k < c.data.size(); ++k) {
      uint32_t step = 0;
      if (c.kind == mf::NvMemFifoPushKind::Increasing) step = static_cast<uint32_t>(k);
      if (c.kind == mf::NvMemFifoPushKind::IncreaseOnce) step = k == 0 ? 0 : 1;
      out.push_back({c.subchannel, c.method + 4 * step, c.data[k]});
    }
  }
  CHECK(reader.error() == mf::NvMemFifoPushError::None);
  return out;
}

// The last value written to `method` (and that it was written at all).
bool value_of(const std::vector<Call>& list, uint32_t method, uint32_t* out) {
  bool found = false;
  for (const Call& c : list) {
    if (c.method == method) {
      *out = c.value;
      found = true;
    }
  }
  return found;
}
uint32_t v(const std::vector<Call>& list, uint32_t method) {
  uint32_t value = 0xdeadbeef;
  CHECK(value_of(list, method, &value));
  return value;
}
bool has(const std::vector<Call>& list, uint32_t method) {
  uint32_t value;
  return value_of(list, method, &value);
}

void bind_and_init() {
  Writer w;
  CHECK(nvk_3d_bind(w.push, nvktest::chip(0xe4)) == NvKeplerStatus::Ok);
  std::vector<Call> c = calls(w.push);
  CHECK(c.size() == 1 && c[0].method == 0 && c[0].subchannel == 0 && c[0].value == 0xa097);
  Writer b;
  CHECK(nvk_3d_bind(b.push, nvktest::chip(0xf0), 3) == NvKeplerStatus::Ok);
  c = calls(b.push);
  CHECK(c.size() == 1 && c[0].subchannel == 3 && c[0].value == 0xa197);
  NvKeplerChip none = nvktest::chip(0xe4);
  none.classes.threed = 0;
  Writer r;
  CHECK(nvk_3d_bind(r.push, none) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_bind(r.push, nvktest::chip(0xe4), 8) == NvKeplerStatus::BadArgument && r.push.size() == 0);

  // Scratch: 11.9 sizes it for 64 warps per SM, per warp 32 threads x the per-thread size rounded to 16.
  uint32_t per_warp = 0;
  uint64_t total = 0;
  CHECK(nvk_3d_local_memory(20, 8, &per_warp, &total) && per_warp == 32 * 32 && total == uint64_t{32 * 32} * 64 * 8);
  CHECK(!nvk_3d_local_memory(1u << 21, 8, &per_warp, &total));   // past the 26-bit per-warp field
  CHECK(!nvk_3d_local_memory(16, 0, &per_warp, &total));

  NvKepler3dSetup s;
  s.code_address = 0x12'3400'0000ull;
  s.local_address = 0x21'0000'0000ull;
  s.local_bytes = 0x1'0008'0000ull;
  s.local_per_warp = 0x800;
  s.tic_address = 0x30'0000'0020ull;
  s.tic_entries = 128;
  s.tsc_address = 0x30'0001'0000ull;
  s.tsc_entries = 64;
  s.bindless_slot = 2;
  s.vab_address = 0x31'0000'0100ull;
  Writer i;
  CHECK(nvk_3d_init(i.push, s) == NvKeplerStatus::Ok);
  c = calls(i.push);
  CHECK(v(c, 0x07fc) == 1);                 // SET_TEXTURE_INSTRUCTION_OPERAND ORDERING = KEPLER_ORDER
  CHECK(v(c, 0x075c) == 3);                 // SET_MAX_TI_WARPS_PER_BATCH
  CHECK(v(c, 0x12ac) == 0);                 // SET_SHADER_SCHEDULING OLDEST_THREAD_FIRST
  CHECK(v(c, 0x1608) == 0x12 && v(c, 0x160c) == 0x34000000u);   // SET_PROGRAM_REGION_A/B
  CHECK(v(c, 0x0790) == 0x21 && v(c, 0x0794) == 0 && v(c, 0x0798) == 1 && v(c, 0x079c) == 0x80000 && v(c, 0x07a0) == 0x800);
  CHECK(v(c, 0x077c) == 0xff000000u);
  CHECK(v(c, 0x155c) == 0x30 && v(c, 0x1560) == 0x10000 && v(c, 0x1564) == 63);   // TSC pool, MAXIMUM_INDEX = entries - 1
  CHECK(v(c, 0x1574) == 0x30 && v(c, 0x1578) == 0x20 && v(c, 0x157c) == 127);
  CHECK(v(c, 0x2608) == 2);
  CHECK(v(c, 0x17bc) == 0x31 && v(c, 0x17c0) == 0x100 && v(c, 0x17c4) == 3);     // VAB, BYTES_256K
  CHECK(v(c, 0x13ac) == 0);                 // SET_WINDOW_ORIGIN UPPER_LEFT, no flip
  CHECK(v(c, 0x192c) == 1 && v(c, 0x0d7c) == 1 && v(c, 0x1528) == 0 && v(c, 0x12e4) == 1);
  for (const Call& k : c) CHECK(k.subchannel == 0);

  // Refusals: nothing written.
  NvKepler3dSetup bad = s;
  bad.code_address = uint64_t{1} << 40;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.local_address += 8;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.local_per_warp = 0x808 | 4;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.tic_entries = 0;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.tsc_entries = (1u << 20) + 1;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.tic_address += 16;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.bindless_slot = 18;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  bad = s;
  bad.vab_address = (uint64_t{1} << 40) - 0x100;
  CHECK(nvk_3d_init(i.push, bad) == NvKeplerStatus::BadArgument);
  CHECK(calls(i.push).size() == c.size());
  // A buffer too small for the group: taken back whole.
  Writer tiny(30);
  CHECK(nvk_3d_init(tiny.push, s) == NvKeplerStatus::OutOfMemory && tiny.push.size() == 0);
}

NvKepler3dFramebuffer framebuffer() {
  NvKepler3dFramebuffer fb;
  fb.color_count = 1;
  fb.color[0].address = 0x2'0000'0200ull;
  fb.color[0].format = 0xcf;   // A8R8G8B8
  fb.color[0].width = 100;
  fb.color[0].height = 40;
  fb.color[0].block_height = 2;
  fb.has_depth = true;
  fb.depth.address = 0x2'0010'0000ull;
  fb.depth.format = 0xa;       // ZF32
  fb.depth.width = 100;
  fb.depth.height = 40;
  fb.depth.block_height = 1;
  fb.width = 100;
  fb.height = 40;
  return fb;
}

void targets_viewports_clears() {
  Writer w;
  const NvKepler3dFramebuffer fb = framebuffer();
  CHECK(nvk_3d_framebuffer(w.push, fb) == NvKeplerStatus::Ok);
  std::vector<Call> c = calls(w.push);
  CHECK(v(c, 0x0800) == 2 && v(c, 0x0804) == 0x200 && v(c, 0x0808) == 100 && v(c, 0x080c) == 40 && v(c, 0x0810) == 0xcf);
  // MEMORY: BLOCK_WIDTH 3:0 one GOB, BLOCK_HEIGHT 7:4, BLOCK_DEPTH 11:8, LAYOUT 12 BLOCKLINEAR, THIRD_DIMENSION_CONTROL 16 array size.
  CHECK(v(c, 0x0814) == (2u << 4) && v(c, 0x0818) == 1 && v(c, 0x081c) == 0);
  for (uint32_t j = 1; j < 8; ++j) CHECK(v(c, 0x0810 + j * 0x40) == 0);   // the other targets disabled
  CHECK(v(c, 0x121c) == 1);                // CT_SELECT: one target, TARGET0 = 0
  CHECK(v(c, 0x0fe0) == 2 && v(c, 0x0fe4) == 0x100000 && v(c, 0x0fe8) == 0xa && v(c, 0x0fec) == (1u << 4) && v(c, 0x0ff0) == 0);
  CHECK(v(c, 0x1228) == 100 && v(c, 0x122c) == 40 && v(c, 0x1230) == (1u | 1u << 16));
  CHECK(v(c, 0x1538) == 1);
  CHECK(v(c, 0x0ff4) == (100u << 16) && v(c, 0x0ff8) == (40u << 16));

  // Two targets: TARGET1 (bits 9:7) names target 1.
  NvKepler3dFramebuffer two = fb;
  two.color_count = 2;
  two.color[1] = fb.color[0];
  two.color[1].address = 0x2'0020'0000ull;
  two.color[1].format = 0xd5;
  two.has_depth = false;
  Writer t;
  CHECK(nvk_3d_framebuffer(t.push, two) == NvKeplerStatus::Ok);
  c = calls(t.push);
  CHECK(v(c, 0x121c) == (2u | 1u << 7) && v(c, 0x0850) == 0xd5 && v(c, 0x1538) == 0 && !has(c, 0x0fe0));

  // Refusals.
  Writer r;
  NvKepler3dFramebuffer bad = fb;
  bad.color[0].address += 0x100;           // not a whole GOB
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.color[0].width = 99;                 // smaller than the clip
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.color[0].block_height = 6;
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.color_count = 9;
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.color[0].format = 0;                 // a selected target without a format
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.depth.address = uint64_t{1} << 40;
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.width = 0;
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = fb;
  bad.color_count = 0;
  bad.has_depth = false;
  CHECK(nvk_3d_framebuffer(r.push, bad) == NvKeplerStatus::BadArgument);
  CHECK(r.push.size() == 0);
  Writer tiny(20);   // the group takes more
  CHECK(nvk_3d_framebuffer(tiny.push, fb) == NvKeplerStatus::OutOfMemory && tiny.push.size() == 0);

  // Viewport 3 and scissor 2.
  NvKepler3dViewport vp;
  vp.scale[0] = 0x42480000u;   // 50
  vp.scale[1] = 0x41a00000u;   // 20
  vp.scale[2] = kOne;
  vp.offset[0] = 0x42480000u;
  vp.offset[1] = 0x41a00000u;
  vp.offset[2] = kZero;
  vp.x = 0;
  vp.y = 0;
  vp.width = 100;
  vp.height = 40;
  Writer p;
  CHECK(nvk_3d_viewport(p.push, 3, vp) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_scissor(p.push, 2, true, 10, 90, 5, 35) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_scissor(p.push, 4, false, 0, 0, 0, 0) == NvKeplerStatus::Ok);
  c = calls(p.push);
  CHECK(v(c, 0x0a60) == 0x42480000u && v(c, 0x0a64) == 0x41a00000u && v(c, 0x0a68) == kOne && v(c, 0x0a6c) == 0x42480000u && v(c, 0x0a74) == 0);
  CHECK(v(c, 0x0c30) == (100u << 16) && v(c, 0x0c34) == (40u << 16) && v(c, 0x0c38) == 0 && v(c, 0x0c3c) == kOne);
  CHECK(v(c, 0x0e20) == 1 && v(c, 0x0e24) == (10u | 90u << 16) && v(c, 0x0e28) == (5u | 35u << 16) && v(c, 0x0e40) == 0);
  Writer pr;
  CHECK(nvk_3d_viewport(pr.push, 16, vp) == NvKeplerStatus::BadArgument);
  vp.width = 0x10000;
  CHECK(nvk_3d_viewport(pr.push, 0, vp) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_scissor(pr.push, 0, true, 20, 10, 0, 1) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_scissor(pr.push, 0, true, 0, 0x10000, 0, 1) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_scissor(pr.push, 16, false, 0, 0, 0, 0) == NvKeplerStatus::BadArgument && pr.push.size() == 0);

  // Clears: colour of target 1 (R and A only), then depth alone.
  NvKepler3dClear clear;
  clear.target = 1;
  clear.color_mask = 0x9;
  clear.color[0] = kOne;
  clear.color[1] = kHalf;
  clear.color[3] = kOne;
  clear.layer = 3;
  Writer k;
  CHECK(nvk_3d_clear(k.push, clear) == NvKeplerStatus::Ok);
  c = calls(k.push);
  CHECK(v(c, 0x0d80) == kOne && v(c, 0x0d84) == kHalf && v(c, 0x0d8c) == kOne && !has(c, 0x0d90));
  // CLEAR_SURFACE: Z 0, STENCIL 1, R 2, G 3, B 4, A 5, MRT_SELECT 9:6, RT_ARRAY_INDEX 25:10.
  CHECK(v(c, 0x19d0) == (1u << 2 | 1u << 5 | 1u << 6 | 3u << 10));
  NvKepler3dClear depth;
  depth.depth = true;
  depth.depth_value = kOne;
  Writer d;
  CHECK(nvk_3d_clear(d.push, depth) == NvKeplerStatus::Ok);
  c = calls(d.push);
  CHECK(c.size() == 2 && v(c, 0x0d90) == kOne && v(c, 0x19d0) == 1);
  Writer kr;
  NvKepler3dClear nothing;
  CHECK(nvk_3d_clear(kr.push, nothing) == NvKeplerStatus::BadArgument);
  clear.target = 8;
  CHECK(nvk_3d_clear(kr.push, clear) == NvKeplerStatus::BadArgument);
  clear.target = 0;
  clear.color_mask = 0x10;
  CHECK(nvk_3d_clear(kr.push, clear) == NvKeplerStatus::BadArgument && kr.push.size() == 0);
}

void programs_constants_state() {
  NvKepler3dProgram vp;
  vp.stage = NvKepler3dStage::Vertex;
  vp.offset = 0x30;
  vp.registers = 8;
  vp.binding = 0;
  NvKepler3dProgram fp;
  fp.stage = NvKepler3dStage::Pixel;
  fp.offset = 0x1b0;
  fp.registers = 6;
  fp.binding = 4;
  Writer w;
  CHECK(nvk_3d_program(w.push, vp) == NvKeplerStatus::Ok && nvk_3d_program(w.push, fp) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_disable_program(w.push, NvKepler3dStage::Geometry) == NvKeplerStatus::Ok);
  std::vector<Call> c = calls(w.push);
  // SET_PIPELINE_SHADER(j) at 0x2000 + 0x40 j: ENABLE 0, TYPE 7:4; PROGRAM +4, REGISTER_COUNT +0xc, BINDING +0x10.
  CHECK(v(c, 0x2040) == (1u | 1u << 4) && v(c, 0x2044) == 0x30 && v(c, 0x204c) == 8 && v(c, 0x2050) == 0);
  CHECK(v(c, 0x2140) == (1u | 5u << 4) && v(c, 0x2144) == 0x1b0 && v(c, 0x214c) == 6 && v(c, 0x2150) == 4);
  CHECK(v(c, 0x2100) == (4u << 4));
  Writer r;
  NvKepler3dProgram bad = vp;
  bad.offset = 0x80;                       // the header must sit 0x30 into a 0x80 block
  CHECK(nvk_3d_program(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = vp;
  bad.registers = 0;
  CHECK(nvk_3d_program(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = vp;
  bad.registers = 256;
  CHECK(nvk_3d_program(r.push, bad) == NvKeplerStatus::BadArgument);
  bad = vp;
  bad.binding = 5;
  CHECK(nvk_3d_program(r.push, bad) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_disable_program(r.push, NvKepler3dStage::Vertex) == NvKeplerStatus::BadArgument && r.push.size() == 0);

  // Constant buffers: bind slot 1 of group 4, invalidate slot 3; load 20 words at byte 0x40 (two increase-once groups).
  Writer b;
  CHECK(nvk_3d_bind_constants(b.push, 4, 1, 0x5'0000'0100ull, 0x1000) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_bind_constants(b.push, 0, 3, 0, 0) == NvKeplerStatus::Ok);
  c = calls(b.push);
  CHECK(v(c, 0x2380) == 0x1000 && v(c, 0x2384) == 5 && v(c, 0x2388) == 0x100);
  CHECK(c.size() == 5 && c[3].method == 0x2490 && c[3].value == (1u | 1u << 4) && c[4].method == 0x2410 && c[4].value == (3u << 4));
  std::vector<uint32_t> words(20);
  for (uint32_t i = 0; i < 20; ++i) words[i] = 0x1000 + i;
  Writer l;
  CHECK(nvk_3d_load_constants(l.push, 0x5'0000'0100ull, 0x1000, 0x40, ArrayView<const uint32_t>(words.data(), words.size())) == NvKeplerStatus::Ok);
  c = calls(l.push);
  CHECK(c.size() == 3 + 2 + 16 + 4);
  if (c.size() == 25) {
    CHECK(c[3].method == 0x238c && c[3].value == 0x40);
    for (uint32_t i = 0; i < 16; ++i) CHECK(c[4 + i].method == 0x2390 && c[4 + i].value == 0x1000 + i);
    CHECK(c[20].method == 0x238c && c[20].value == 0x80);
    for (uint32_t i = 0; i < 4; ++i) CHECK(c[21 + i].method == 0x2390 && c[21 + i].value == 0x1010 + i);
  }
  Writer lr;
  CHECK(nvk_3d_bind_constants(lr.push, 5, 0, 0x100, 0x100) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_bind_constants(lr.push, 0, 18, 0x100, 0x100) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_bind_constants(lr.push, 0, 0, 0x180, 0x100) == NvKeplerStatus::BadArgument);    // not 256-byte aligned
  CHECK(nvk_3d_bind_constants(lr.push, 0, 0, 0x100, 0x10004) == NvKeplerStatus::BadArgument);  // above 64 KiB
  CHECK(nvk_3d_load_constants(lr.push, 0x100, 0x50, 0x10, ArrayView<const uint32_t>(words.data(), words.size())) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_load_constants(lr.push, 0x100, 0x1000, 0x42, ArrayView<const uint32_t>(words.data(), 1)) == NvKeplerStatus::BadArgument);
  CHECK(lr.push.size() == 0);
  Writer ltiny(20);
  CHECK(nvk_3d_load_constants(ltiny.push, 0x100, 0x1000, 0, ArrayView<const uint32_t>(words.data(), words.size())) == NvKeplerStatus::OutOfMemory);
  CHECK(ltiny.push.size() == 0);

  // Vertex stream 2 instanced with divisor 3, attributes 0 and 1.
  NvKepler3dVertexStream s;
  s.index = 2;
  s.enable = true;
  s.address = 0x7'0000'0040ull;
  s.limit = 0x7'0000'0fffull;
  s.stride = 28;
  s.per_instance = true;
  s.divisor = 3;
  NvKepler3dVertexAttribute a[2];
  a[0].index = 0;
  a[0].stream = 2;
  a[0].offset = 0;
  a[0].widths = 2;    // R32_G32_B32
  a[0].type = 7;      // NUM_FLOAT
  a[1].index = 1;
  a[1].stream = 2;
  a[1].offset = 12;
  a[1].widths = 1;    // R32_G32_B32_A32
  a[1].type = 7;
  a[1].swap_rb = true;
  Writer vs;
  CHECK(nvk_3d_vertex_stream(vs.push, s) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_vertex_attributes(vs.push, ArrayView<const NvKepler3dVertexAttribute>(a, 2)) == NvKeplerStatus::Ok);
  c = calls(vs.push);
  CHECK(v(c, 0x1c20) == (28u | 1u << 12) && v(c, 0x1c24) == 7 && v(c, 0x1c28) == 0x40 && v(c, 0x1c2c) == 3);
  CHECK(v(c, 0x1f10) == 7 && v(c, 0x1f14) == 0xfff && v(c, 0x1888) == 1);
  // SET_VERTEX_ATTRIBUTE_A: STREAM 4:0, SOURCE 6 (ACTIVE 0), OFFSET 20:7, COMPONENT_BIT_WIDTHS 26:21, NUMERICAL_TYPE 29:27, SWAP 31.
  CHECK(v(c, 0x1160) == (2u | 2u << 21 | 7u << 27) && v(c, 0x1164) == (2u | 12u << 7 | 1u << 21 | 7u << 27 | 1u << 31));
  Writer vr;
  NvKepler3dVertexStream bs = s;
  bs.limit = s.address - 1;
  CHECK(nvk_3d_vertex_stream(vr.push, bs) == NvKeplerStatus::BadArgument);
  bs = s;
  bs.stride = 0x1000;
  CHECK(nvk_3d_vertex_stream(vr.push, bs) == NvKeplerStatus::BadArgument);
  bs = s;
  bs.index = 32;
  CHECK(nvk_3d_vertex_stream(vr.push, bs) == NvKeplerStatus::BadArgument);
  NvKepler3dVertexAttribute ba[1] = {a[1]};   // index 1 in position 0
  CHECK(nvk_3d_vertex_attributes(vr.push, ArrayView<const NvKepler3dVertexAttribute>(ba, 1)) == NvKeplerStatus::BadArgument);
  ba[0] = a[0];
  ba[0].offset = 0x4000;
  CHECK(nvk_3d_vertex_attributes(vr.push, ArrayView<const NvKepler3dVertexAttribute>(ba, 1)) == NvKeplerStatus::BadArgument);
  CHECK(vr.push.size() == 0);
  Writer off;
  bs = s;
  bs.enable = false;
  CHECK(nvk_3d_vertex_stream(off.push, bs) == NvKeplerStatus::Ok);
  c = calls(off.push);
  CHECK(c.size() == 1 && c[0].method == 0x1c20 && c[0].value == 0);

  // Blending (target 0 alpha blending, target 1 off), depth, culling, colour mask, invalidations.
  NvKepler3dBlend blend;
  blend.targets = 2;
  blend.target[0].enable = true;
  blend.target[0].color_src = 0x4302;   // OGL_SRC_ALPHA
  blend.target[0].color_dst = 0x4303;   // OGL_ONE_MINUS_SRC_ALPHA
  blend.constant[0] = kHalf;
  Writer st;
  CHECK(nvk_3d_blend(st.push, blend) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_depth(st.push, true, false, 0x201) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_cull(st.push, true, 0x901, 0x405) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_color_write(st.push, 1, 0x5) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_invalidate_textures(st.push, true) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_invalidate_shaders(st.push) == NvKeplerStatus::Ok);
  c = calls(st.push);
  CHECK(v(c, 0x131c) == kHalf && v(c, 0x1360) == 1 && v(c, 0x1364) == 0);
  CHECK(v(c, 0x1e00) == 1 && v(c, 0x1e04) == 0x8006 && v(c, 0x1e08) == 0x4302 && v(c, 0x1e0c) == 0x4303 && v(c, 0x1e10) == 0x8006 &&
        v(c, 0x1e14) == 0x4001 && v(c, 0x1e18) == 0x4000);
  CHECK(!has(c, 0x1e20));
  CHECK(v(c, 0x12cc) == 1 && v(c, 0x12e8) == 0 && v(c, 0x130c) == 0x201);
  CHECK(v(c, 0x1918) == 1 && v(c, 0x191c) == 0x901 && v(c, 0x1920) == 0x405);
  CHECK(v(c, 0x1a04) == (1u | 1u << 8));
  CHECK(v(c, 0x1334) == 0 && v(c, 0x1330) == 0 && v(c, 0x1338) == 0 && v(c, 0x021c) == (1u | 1u << 4 | 1u << 12));
  Writer sr;
  blend.targets = 0;
  CHECK(nvk_3d_blend(sr.push, blend) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_depth(sr.push, true, true, 0x208) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_cull(sr.push, true, 0x902, 0x405) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_cull(sr.push, true, 0x900, 0x406) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_color_write(sr.push, 8, 0xf) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_color_write(sr.push, 0, 0x10) == NvKeplerStatus::BadArgument && sr.push.size() == 0);
}

void draws_and_fence() {
  NvKepler3dDraw d;
  d.topology = 4;
  d.first = 6;
  d.count = 3;
  d.instances = 2;
  d.first_instance = 5;
  Writer w;
  CHECK(nvk_3d_draw(w.push, d) == NvKeplerStatus::Ok);
  std::vector<Call> c = calls(w.push);
  // SET_GLOBAL_BASE_INSTANCE_INDEX, then per instance BEGIN (OP 15:0, INSTANCE_ID 27:26 FIRST 0 / SUBSEQUENT 1), START, COUNT, END.
  CHECK(c.size() == 1 + 2 * 4);
  if (c.size() == 9) {
    CHECK(c[0].method == 0x1438 && c[0].value == 5);
    CHECK(c[1].method == 0x1618 && c[1].value == 4 && c[2].method == 0x0d74 && c[2].value == 6 && c[3].method == 0x0d78 && c[3].value == 3);
    CHECK(c[4].method == 0x1614 && c[5].method == 0x1618 && c[5].value == (4u | 1u << 26) && c[8].method == 0x1614);
  }
  NvKepler3dIndexedDraw x;
  x.topology = 5;
  x.address = 0x9'0000'0010ull;
  x.limit = 0x9'0000'010full;   // 128 16-bit indices
  x.size = NvKepler3dIndexSize::U16;
  x.first = 100;
  x.count = 28;
  x.base_vertex = -4;
  Writer i;
  CHECK(nvk_3d_draw_indexed(i.push, x) == NvKeplerStatus::Ok);
  c = calls(i.push);
  CHECK(v(c, 0x17c8) == 9 && v(c, 0x17cc) == 0x10 && v(c, 0x17d0) == 9 && v(c, 0x17d4) == 0x10f && v(c, 0x17d8) == 1);
  CHECK(v(c, 0x1434) == 0xfffffffcu && v(c, 0x1438) == 0 && v(c, 0x1618) == 5 && v(c, 0x17dc) == 100 && v(c, 0x17e0) == 28 && has(c, 0x1614));
  Writer r;
  NvKepler3dDraw bd = d;
  bd.count = 0;
  CHECK(nvk_3d_draw(r.push, bd) == NvKeplerStatus::BadArgument);
  bd = d;
  bd.instances = 0;
  CHECK(nvk_3d_draw(r.push, bd) == NvKeplerStatus::BadArgument);
  bd = d;
  bd.topology = 0xf;
  CHECK(nvk_3d_draw(r.push, bd) == NvKeplerStatus::BadArgument);
  bd = d;
  bd.first = 0xfffffffeu;
  CHECK(nvk_3d_draw(r.push, bd) == NvKeplerStatus::BadArgument);
  NvKepler3dIndexedDraw bx = x;
  bx.count = 29;                            // one index past the buffer
  CHECK(nvk_3d_draw_indexed(r.push, bx) == NvKeplerStatus::BadArgument);
  bx = x;
  bx.address += 1;                          // misaligned for 16-bit indices
  CHECK(nvk_3d_draw_indexed(r.push, bx) == NvKeplerStatus::BadArgument);
  bx = x;
  bx.limit = x.address - 2;
  CHECK(nvk_3d_draw_indexed(r.push, bx) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_fence(r.push, 0x1002, 1) == NvKeplerStatus::BadArgument);
  CHECK(nvk_3d_fence(r.push, (uint64_t{1} << 40) - 2, 1) == NvKeplerStatus::BadArgument && r.push.size() == 0);
  Writer f;
  CHECK(nvk_3d_fence(f.push, 0xa'0000'0100ull, 77) == NvKeplerStatus::Ok);
  c = calls(f.push);
  // SET_REPORT_SEMAPHORE_D: OPERATION 1:0 RELEASE 0, RELEASE 4 AFTER_ALL_PRECEEDING_WRITES 1, PIPELINE_LOCATION 15:12 ALL 0xf, ONE_WORD 28.
  CHECK(c.size() == 4 && v(c, 0x1b00) == 0xa && v(c, 0x1b04) == 0x100 && v(c, 0x1b08) == 77 && v(c, 0x1b0c) == (1u << 4 | 0xfu << 12 | 1u << 28));
  Writer tiny(12);
  d.instances = 4;
  CHECK(nvk_3d_draw(tiny.push, d) == NvKeplerStatus::OutOfMemory && tiny.push.size() == 0);
}

// Bits hi:lo of word w of an eight-word entry.
uint32_t field(const uint32_t* words, uint32_t word, uint32_t hi, uint32_t lo) {
  const uint32_t width = hi - lo + 1;
  return (words[word] >> lo) & (width == 32 ? 0xffffffffu : (1u << width) - 1);
}

void textures() {
  NvKeplerTextureView t;
  t.address = 0x12'3456'7800ull;
  t.components = 0x8;                      // A8B8G8R8
  t.width = 300;
  t.height = 200;
  t.block_height = 3;
  t.levels = 4;
  t.first_level = 1;
  t.last_level = 2;
  t.srgb = true;
  t.source[0] = 4;                         // IN_B (a swizzled view)
  NvKeplerTicEntry e;
  CHECK(nvk_tic_entry(t, &e) == NvKeplerStatus::Ok);
  const uint32_t* w = e.words;
  CHECK(field(w, 0, 5, 0) == 0x8 && field(w, 0, 8, 6) == 2 && field(w, 0, 11, 9) == 2 && field(w, 0, 14, 12) == 2 && field(w, 0, 17, 15) == 2);
  CHECK(field(w, 0, 20, 18) == 4 && field(w, 0, 23, 21) == 3 && field(w, 0, 26, 24) == 4 && field(w, 0, 29, 27) == 5);
  CHECK(w[1] == 0x34567800u && field(w, 2, 7, 0) == 0x12 && field(w, 2, 10, 10) == 1 && field(w, 2, 17, 14) == 1 && field(w, 2, 18, 18) == 0);
  CHECK(field(w, 2, 21, 19) == 0 && field(w, 2, 24, 22) == 3 && field(w, 2, 27, 25) == 0 && field(w, 2, 30, 30) == 1 && field(w, 2, 31, 31) == 1);
  CHECK(field(w, 3, 31, 30) == 0);         // Kepler reserves bits 30 and 31 of word 3 (11.4)
  CHECK(field(w, 4, 29, 0) == 300 && field(w, 4, 31, 31) == 1 && field(w, 5, 15, 0) == 200 && field(w, 5, 27, 16) == 1 && field(w, 5, 31, 28) == 3);
  CHECK(field(w, 7, 3, 0) == 1 && field(w, 7, 7, 4) == 2 && field(w, 7, 15, 12) == 0);
  NvKeplerTextureView arr = t;
  arr.array = true;
  arr.depth = 6;
  CHECK(nvk_tic_entry(arr, &e) == NvKeplerStatus::Ok && field(e.words, 2, 17, 14) == 5 && field(e.words, 5, 27, 16) == 6);
  NvKeplerTicEntry untouched;
  untouched.words[0] = 0x5a5a5a5a;
  NvKeplerTextureView bad = t;
  bad.address += 0x100;
  CHECK(nvk_tic_entry(bad, &untouched) == NvKeplerStatus::BadArgument);
  bad = t;
  bad.depth = 2;                           // a 2D (not array) texture has one layer
  CHECK(nvk_tic_entry(bad, &untouched) == NvKeplerStatus::BadArgument);
  bad = t;
  bad.last_level = 4;
  CHECK(nvk_tic_entry(bad, &untouched) == NvKeplerStatus::BadArgument);
  bad = t;
  bad.height = 0x10000;
  CHECK(nvk_tic_entry(bad, &untouched) == NvKeplerStatus::BadArgument);
  bad = t;
  bad.components = 0x40;
  CHECK(nvk_tic_entry(bad, &untouched) == NvKeplerStatus::BadArgument);
  bad = t;
  bad.source[1] = 1;                       // no source 1 in the table
  CHECK(nvk_tic_entry(bad, &untouched) == NvKeplerStatus::BadArgument);
  CHECK(untouched.words[0] == 0x5a5a5a5a);

  NvKeplerSamplerState s;
  s.address[0] = 2;                        // CLAMP_TO_EDGE
  s.address[1] = 3;                        // BORDER
  s.address[2] = 0;
  s.compare = true;
  s.compare_func = 3;
  s.max_anisotropy = 4;
  s.mag_filter = 2;
  s.min_filter = 2;
  s.mip_filter = 3;
  s.lod_bias = -256;                       // -1.0 in 4.8
  s.min_lod = 0x100;
  s.max_lod = 0xc00;
  s.border[0] = kOne;
  s.border[3] = kHalf;
  s.srgb_border[0] = 0xff;
  NvKeplerTscEntry z;
  CHECK(nvk_tsc_entry(s, &z) == NvKeplerStatus::Ok);
  const uint32_t* q = z.words;
  CHECK(field(q, 0, 2, 0) == 2 && field(q, 0, 5, 3) == 3 && field(q, 0, 8, 6) == 0 && field(q, 0, 9, 9) == 1 && field(q, 0, 12, 10) == 3);
  CHECK(field(q, 0, 22, 20) == 4);
  CHECK(field(q, 1, 2, 0) == 2 && field(q, 1, 5, 4) == 2 && field(q, 1, 7, 6) == 3 && field(q, 1, 24, 12) == (0x2000u - 256));
  CHECK(field(q, 2, 11, 0) == 0x100 && field(q, 2, 23, 12) == 0xc00 && field(q, 2, 31, 24) == 0xff);
  CHECK(q[4] == kOne && q[5] == 0 && q[6] == 0 && q[7] == kHalf);
  NvKeplerSamplerState bs = s;
  bs.min_lod = 0xd00;
  CHECK(nvk_tsc_entry(bs, &z) == NvKeplerStatus::BadArgument);
  bs = s;
  bs.lod_bias = 4096;
  CHECK(nvk_tsc_entry(bs, &z) == NvKeplerStatus::BadArgument);
  bs = s;
  bs.mag_filter = 3;
  CHECK(nvk_tsc_entry(bs, &z) == NvKeplerStatus::BadArgument);
  bs = s;
  bs.address[2] = 8;
  CHECK(nvk_tsc_entry(bs, &z) == NvKeplerStatus::BadArgument);
  bs = s;
  bs.srgb_border[2] = 0x100;
  CHECK(nvk_tsc_entry(bs, &z) == NvKeplerStatus::BadArgument);

  uint32_t handle = 0;
  CHECK(nvk_texture_handle(0x12345, 0x67, &handle) && handle == (0x12345u | 0x67u << 20));
  CHECK(!nvk_texture_handle(1u << 20, 0, &handle) && !nvk_texture_handle(0, 1u << 12, &handle));
}

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "DCL CONST[0]\n"
    "ADD OUT[0], IN[0], CONST[0]\n"
    "END\n";
const char* const kPixel =
    "FRAG\n"
    "DCL OUT[0], COLOR\n"
    "IMM[0] FLT32 { 1.0, 0.5, 0.0, 1.0 }\n"
    "MOV OUT[0], IMM[0]\n"
    "END\n";

void shaders() {
  DmaArena arena;
  // GK104 and GK107 are SM 3.0 (Kepler A), GK110 and GK208 SM 3.5 (Kepler B).
  for (const uint16_t chipset : {uint16_t{0xe4}, uint16_t{0xe7}, uint16_t{0xf0}, uint16_t{0x108}}) {
    hardware::nv_isa::Generation g;
    CHECK(nvk_shader_generation(nvktest::chip(chipset), &g) == NvKeplerStatus::Ok);
    CHECK(g.sm == (chipset >= 0xf0 ? 35 : 30));
    const hardware::nv_isa::NvIsaPreVoltaBackend backend(arena, g);
    gpu::ShaderSource vs;
    vs.stage = gpu::ShaderBackendStage::Vertex;
    vs.text = StringView(kVertex);
    gpu::ShaderBinary vb(arena);
    CHECK(backend.compile(vs, gpu::ShaderOptions{}, vb) == gpu::ShaderError::None);
    gpu::ShaderSource ps;
    ps.stage = gpu::ShaderBackendStage::Fragment;
    ps.text = StringView(kPixel);
    gpu::ShaderBinary pb(arena);
    CHECK(backend.compile(ps, gpu::ShaderOptions{}, pb) == gpu::ShaderError::None);
    NvKeplerProgramPlace a, b;
    CHECK(nvk_place_3d_program(g, 0, vb.code.size(), &a) == NvKeplerStatus::Ok);
    CHECK(a.header_offset == 0x30 && a.end == 0x30 + vb.code.size());
    CHECK(nvk_place_3d_program(g, a.end, pb.code.size(), &b) == NvKeplerStatus::Ok);
    CHECK(b.header_offset % 0x80 == 0x30 && b.header_offset >= a.end && b.header_offset < a.end + 0x80);
    NvKepler3dProgram p;
    uint32_t local = 99;
    CHECK(nvk_3d_program_of(vb, static_cast<uint32_t>(a.header_offset), 0, &p, &local) == NvKeplerStatus::Ok);
    CHECK(p.stage == NvKepler3dStage::Vertex && p.offset == 0x30 && p.registers >= 4 && p.registers <= 255 && local == 0);
    CHECK(nvk_3d_program_of(pb, static_cast<uint32_t>(b.header_offset), 4, &p) == NvKeplerStatus::Ok && p.stage == NvKepler3dStage::Pixel);
    Writer w;
    CHECK(nvk_3d_program(w.push, p) == NvKeplerStatus::Ok);
    CHECK(nvk_3d_program_of(pb, 0x40, 4, &p) == NvKeplerStatus::BadArgument);
    CHECK(nvk_3d_program_of(pb, 0x30, 5, &p) == NvKeplerStatus::BadArgument);
    gpu::ShaderBinary empty(arena);
    CHECK(nvk_3d_program_of(empty, 0x30, 0, &p) == NvKeplerStatus::BadArgument);
    CHECK(nvk_place_3d_program(g, 0, 0x20, &a) == NvKeplerStatus::BadArgument);
    CHECK(nvk_place_3d_program(g, 0xffffff00u, 0x200, &a) == NvKeplerStatus::BadArgument);
  }
  // Not Kepler: Fermi's generation is refused.
  hardware::nv_isa::Generation fermi;
  CHECK(hardware::nv_isa::generation_for_chipset(0xc0, &fermi));
  NvKeplerProgramPlace a;
  CHECK(nvk_place_3d_program(fermi, 0, 0x100, &a) == NvKeplerStatus::BadArgument);
}

void end_to_end() {
  DmaArena arena;
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  FakeNvKeplerVram vram(bar0, 128 * kMiB, 64 * kMiB);
  bar0.poke(0x100c80, 0x00ff8000u);
  bar0.define(0x000204).read_only(~uint64_t{0x7});
  nvktest::write_ptop(bar0, nvktest::kepler_board());
  const NvKeplerChip chip = nvktest::chip(0xf0);
  NvKeplerInstmem instmem(arena, chip, bar0, time, vram);
  NvKeplerInstmemConfig ic;
  ic.heap_address = 32 * kMiB;
  ic.heap_bytes = 12 * kMiB;
  ic.bar1_bytes = 64 * kMiB;
  ic.bar2_bytes = 16 * kMiB;
  vram.bar2_bytes = ic.heap_bytes;
  CHECK(instmem.start(ic) == NvKeplerStatus::Ok);
  NvKeplerVm vm(arena, instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerFifoManager fifo(arena, instmem);
  CHECK(fifo.start() == NvKeplerStatus::Ok);
  const Optional<uint32_t> gr = fifo.engine_runlist(NvKeplerEngineKind::Gr);
  CHECK(gr.has_value());
  NvKeplerChannel ch(fifo, vm);
  NvKeplerChannelConfig cc;
  cc.runlist = gr.has_value() ? gr.value() : 0;
  cc.gpfifo_entries = 32;
  cc.push_bytes = 0x8000;
  CHECK(ch.create(cc) == NvKeplerStatus::Ok);

  // VRAM: code at 80 MiB, constants and the fence at 81 MiB, the colour target at 82 MiB, depth at 84 MiB, vertices and indices at
  // 86 MiB; each mapped in the channel VM.
  const uint64_t code = 80 * kMiB, misc = 81 * kMiB, color = 82 * kMiB, depth = 84 * kMiB, verts = 86 * kMiB;
  for (uint64_t i = 0; i < 8 * kMiB; ++i) vram.data()[code + i] = 0;
  NvKeplerMapRequest r;
  NvKeplerMapping mcode, mmisc, mcolor, mdepth, mverts;
  r.bytes = 0x10000;
  r.physical = code;
  CHECK(vm.map(r, &mcode) == NvKeplerStatus::Ok);
  r.physical = misc;
  CHECK(vm.map(r, &mmisc) == NvKeplerStatus::Ok);
  r.physical = verts;
  CHECK(vm.map(r, &mverts) == NvKeplerStatus::Ok);
  r.bytes = 0x20000;
  r.physical = color;
  CHECK(vm.map(r, &mcolor) == NvKeplerStatus::Ok);
  r.physical = depth;
  CHECK(vm.map(r, &mdepth) == NvKeplerStatus::Ok);

  // The two programs, compiled for SM 3.5 and copied into the code area (the binaries freed before the arena is checked).
  NvKeplerProgramPlace pv, pp;
  NvKepler3dProgram vprog, pprog;
  {
    hardware::nv_isa::Generation g;
    CHECK(nvk_shader_generation(chip, &g) == NvKeplerStatus::Ok);
    const hardware::nv_isa::NvIsaPreVoltaBackend backend(arena, g);
    gpu::ShaderSource vs;
    vs.stage = gpu::ShaderBackendStage::Vertex;
    vs.text = StringView(kVertex);
    gpu::ShaderSource ps;
    ps.stage = gpu::ShaderBackendStage::Fragment;
    ps.text = StringView(kPixel);
    gpu::ShaderBinary vb(arena), pb(arena);
    CHECK(backend.compile(vs, gpu::ShaderOptions{}, vb) == gpu::ShaderError::None);
    CHECK(backend.compile(ps, gpu::ShaderOptions{}, pb) == gpu::ShaderError::None);
    CHECK(nvk_place_3d_program(g, 0, vb.code.size(), &pv) == NvKeplerStatus::Ok);
    CHECK(nvk_place_3d_program(g, pv.end, pb.code.size(), &pp) == NvKeplerStatus::Ok);
    for (uint64_t i = 0; i < vb.code.size(); ++i) vram.data()[code + pv.header_offset + i] = vb.code.view()[i];
    for (uint64_t i = 0; i < pb.code.size(); ++i) vram.data()[code + pp.header_offset + i] = pb.code.view()[i];
    CHECK(nvk_3d_program_of(vb, static_cast<uint32_t>(pv.header_offset), 0, &vprog) == NvKeplerStatus::Ok);
    CHECK(nvk_3d_program_of(pb, static_cast<uint32_t>(pp.header_offset), 4, &pprog) == NvKeplerStatus::Ok);
  }
  std::vector<uint32_t> words(0x1800, 0);
  mf::NvMemFifoPushWriter push(fifo.instmem().memfifo(), ArrayView<uint32_t>(words.data(), words.size()));
  CHECK(nvk_3d_bind(push, chip) == NvKeplerStatus::Ok);
  NvKepler3dSetup s;
  s.code_address = mcode.va;
  s.local_address = mmisc.va + 0x8000;
  s.local_bytes = 0x4000;
  s.local_per_warp = 0x200;
  s.tic_address = mmisc.va + 0x2000;
  s.tic_entries = 16;
  s.tsc_address = mmisc.va + 0x3000;
  s.tsc_entries = 16;
  s.bindless_slot = 2;
  s.vab_address = mverts.va + 0x8000;
  CHECK(nvk_3d_init(push, s) == NvKeplerStatus::Ok);
  NvKepler3dFramebuffer fb;
  fb.color_count = 1;
  fb.color[0].address = mcolor.va;
  fb.color[0].format = 0xcf;
  fb.color[0].width = 70;
  fb.color[0].height = 20;
  fb.color[0].block_height = 1;
  fb.has_depth = true;
  fb.depth.address = mdepth.va;
  fb.depth.format = 0xa;
  fb.depth.width = 70;
  fb.depth.height = 20;
  fb.depth.block_height = 0;
  fb.width = 70;
  fb.height = 20;
  CHECK(nvk_3d_framebuffer(push, fb) == NvKeplerStatus::Ok);
  NvKepler3dClear clear;
  clear.color_mask = 0xf;
  clear.color[0] = kOne;     // R
  clear.color[1] = kHalf;    // G
  clear.color[2] = kZero;    // B
  clear.color[3] = kOne;     // A
  clear.depth = true;
  clear.depth_value = kHalf;
  CHECK(nvk_3d_clear(push, clear) == NvKeplerStatus::Ok);
  // Constants: c[0] of the vertex program (constant slot 0 of group 0) 16 words loaded inline at 0x100.
  const uint64_t cb = mmisc.va + 0x1000;
  CHECK(nvk_3d_bind_constants(push, 0, 0, cb, 0x400) == NvKeplerStatus::Ok);
  uint32_t constants[17];
  for (uint32_t i = 0; i < 17; ++i) constants[i] = 0xc0de0000u + i;
  CHECK(nvk_3d_load_constants(push, cb, 0x400, 0x100, ArrayView<const uint32_t>(constants, 17)) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_program(push, vprog) == NvKeplerStatus::Ok && nvk_3d_program(push, pprog) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_invalidate_shaders(push) == NvKeplerStatus::Ok);
  NvKepler3dVertexStream stream;
  stream.index = 0;
  stream.enable = true;
  stream.address = mverts.va;
  stream.limit = mverts.va + 0xfff;
  stream.stride = 16;
  CHECK(nvk_3d_vertex_stream(push, stream) == NvKeplerStatus::Ok);
  NvKepler3dVertexAttribute attribute;
  attribute.widths = 1;
  attribute.type = 7;
  CHECK(nvk_3d_vertex_attributes(push, ArrayView<const NvKepler3dVertexAttribute>(&attribute, 1)) == NvKeplerStatus::Ok);
  NvKepler3dDraw draw;
  draw.count = 3;
  CHECK(nvk_3d_draw(push, draw) == NvKeplerStatus::Ok);
  NvKepler3dIndexedDraw indexed;
  indexed.address = mverts.va + 0x1000;
  indexed.limit = mverts.va + 0x1fff;
  indexed.size = NvKepler3dIndexSize::U32;
  indexed.first = 2;
  indexed.count = 6;
  indexed.base_vertex = 1;
  indexed.instances = 2;
  indexed.first_instance = 3;
  CHECK(nvk_3d_draw_indexed(push, indexed) == NvKeplerStatus::Ok);
  CHECK(nvk_3d_fence(push, mmisc.va + 0x10, 0x1234) == NvKeplerStatus::Ok);
  vram.write32(misc + 0x10, 0);
  CHECK(ch.submit(push.words()) == NvKeplerStatus::Ok);

  FakeNvKeplerHost host(vram, ch.instance().address, fifo.userd_bar1() + uint64_t{ch.id()} * 0x200);
  CHECK(host.run() == 1);
  CHECK(host.errors == 0 && host.unsupported == 0 && host.clears == 1 && host.reports == 1 && ch.idle());
  CHECK(vram.read32(misc + 0x10) == 0x1234);
  // The clear in the block-linear layout (64-byte by 8-row GOBs, two GOBs a block): A8R8G8B8 of (1, 0.5, 0, 1).
  bool cleared = true;
  for (uint32_t y = 0; y < 20; ++y) {
    for (uint32_t x = 0; x < 70; ++x) {
      const uint64_t gobs_x = (70 * 4 + 63) / 64;
      const uint64_t at = (y / 16) * gobs_x * 1024 + (x * 4 / 64) * 1024 + ((y % 16) / 8) * 512 + (y % 8) * 64 + (x * 4) % 64;
      cleared &= vram.read32(color + at) == 0xffff8000u;
      const uint64_t z = (y / 8) * gobs_x * 512 + (x * 4 / 64) * 512 + (y % 8) * 64 + (x * 4) % 64;
      cleared &= vram.read32(depth + z) == kHalf;
    }
  }
  CHECK(cleared);
  CHECK(host.constant_words == 17);
  for (uint32_t i = 0; i < 17; ++i) CHECK(vram.read32(misc + 0x1000 + 0x100 + i * 4) == 0xc0de0000u + i);
  CHECK(host.draws.size() == 3);
  if (host.draws.size() == 3) {
    const FakeNvKeplerHost::Draw& a = host.draws[0];
    CHECK(!a.indexed && a.topology == 4 && a.first == 0 && a.count == 3 && a.first_instance && a.base_instance == 0);
    CHECK(a.vertex_program == pv.header_offset && a.pixel_program == pp.header_offset && a.stream0 == mverts.va);
    CHECK(a.stream0_format == (16u | 1u << 12) && a.attribute0 == (1u << 21 | 7u << 27));
    const FakeNvKeplerHost::Draw& b = host.draws[1];
    const FakeNvKeplerHost::Draw& c = host.draws[2];
    CHECK(b.indexed && b.first == 2 && b.count == 6 && b.base_vertex == 1 && b.base_instance == 3 && b.index_size == 2 && b.first_instance);
    CHECK(b.index_address == mverts.va + 0x1000 && c.indexed && !c.first_instance);
  }

  CHECK(ch.destroy() == NvKeplerStatus::Ok);
  CHECK(vm.unmap(&mcode) == NvKeplerStatus::Ok && vm.unmap(&mmisc) == NvKeplerStatus::Ok && vm.unmap(&mcolor) == NvKeplerStatus::Ok);
  CHECK(vm.unmap(&mdepth) == NvKeplerStatus::Ok && vm.unmap(&mverts) == NvKeplerStatus::Ok);
  fifo.stop();
  vm.shutdown();
  instmem.stop();
  CHECK(arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  bind_and_init();
  targets_viewports_clears();
  programs_constants_state();
  draws_and_fence();
  textures();
  shaders();
  end_to_end();
  return nvktest::report("NvKepler3dTest");
}
