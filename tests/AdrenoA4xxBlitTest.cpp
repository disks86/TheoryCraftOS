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

// Host test of the restore and resolve programs (AdrenoA4xxBlit; docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Tiled rendering (GMEM)"): the
// programs compiled for every part with their linkage (position, coordinate, colour and depth outputs), the code buffer and its placement,
// the colour restore for 1-8 buffers (vertex fetch, program, MRTs with sRGB off, samplers and textures including the empty slot, render
// components, the RECTLIST draw), the Z32F and Z32F_S8X24 depth restores, the resolve program, and every refusal appending nothing.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA4xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using formats::ApiFormat;
using gcn::TgsiSemantic;
using gpu::ShaderError;
using P = AdrenoA4xxBlitPrograms;
namespace r = hardware::adreno_a4xx::reg;
namespace ir3 = hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{64ull << 20};

struct Stream {
  drivertest::DmaArena arena{1ull << 20};
  List<uint32_t> list{arena};
  StreamWriter out{Generation::A4xx, list};
  FakeAdrenoA4xxStream run() const { return FakeAdrenoA4xxStream::from(list); }
};

constexpr uint32_t kBase = 0x00200000;
constexpr BlitBuffers kBuffers{0x00300000, 0x00300100};

uint32_t field(uint32_t value, const driver::RegisterField& f) { return (value >> f.shift) & ((1u << f.bits) - 1); }

P& programs() {
  static P* p = nullptr;
  if (!p) {
    static P storage(g_arena);
    p = &storage;
    const ChipInfo& chip = *find_chip(0x04020000);
    CHECK(p->compile(chip) == ShaderError::None);
    CHECK(p->place(kBase));
  }
  return *p;
}

void test_compile() {
  for (const ChipInfo& chip : chip_catalog()) {
    P p(g_arena);
    CHECK(!p.ready() && p.code_bytes() == 0);
    CHECK(p.compile(chip) == ShaderError::None);
    CHECK(p.ready());
    // The blit VS: position from IN[0], GENERIC[0].xy from IN[1].
    const gpu::ShaderMetadata& vs = p.shader(P::kBlitVs).binary.metadata;
    CHECK(vs.target[ir3::kTargetPosition] != 0xfc);
    CHECK(vs.outputs[1].semantic == TgsiSemantic::Generic && ir3::target_output_mask(vs.target, 1) == 3);
    CHECK(ir3::target_input_mask(vs.target, 0) == 0xf && ir3::target_input_mask(vs.target, 1) == 3);
    // The solid VS: position only.
    CHECK(p.shader(P::kSolidVs).binary.metadata.output_count == 1);
    CHECK(p.shader(P::kSolidFs).constlen == 4);
    // Blit FS for n buffers: n colours, n samplers.
    for (uint32_t n = 1; n <= 8; ++n) {
      const AdrenoA4xxShader& fs = p.shader(static_cast<P::Program>(P::kBlitFs1 + n - 1));
      CHECK(fs.stage == Stage::Fragment);
      CHECK(fs.binary.metadata.color_outputs == (1u << n) - 1);
      CHECK(fs.texture_slots == n);
      CHECK(fs.binary.metadata.input_count == 1 && fs.binary.metadata.inputs[0].location == 8);
    }
    CHECK(p.shader(P::kDepthFs).binary.metadata.writes_depth && p.shader(P::kDepthFs).binary.metadata.color_outputs == 0);
    CHECK(p.shader(P::kDepthStencilFs).binary.metadata.writes_depth && p.shader(P::kDepthStencilFs).binary.metadata.color_outputs == 1);
    CHECK(p.shader(P::kDepthStencilFs).texture_slots == 2);
    // The code buffer: back to back, whole units.
    uint32_t total = 0;
    for (uint32_t i = 0; i < P::kCount; ++i) {
      CHECK(p.offset(static_cast<P::Program>(i)) == total);
      CHECK(p.shader(static_cast<P::Program>(i)).binary.code.size() % 128 == 0);
      total += static_cast<uint32_t>(p.shader(static_cast<P::Program>(i)).binary.code.size());
    }
    CHECK(p.code_bytes() == total);
    std::vector<uint8_t> buffer(total, 0xcc);
    CHECK(p.write_code(ByteView(buffer.data(), buffer.size())));
    for (uint32_t i = 0; i < P::kCount; ++i) {
      const ConstByteView code = p.shader(static_cast<P::Program>(i)).binary.code.view();
      CHECK(memcmp(buffer.data() + p.offset(static_cast<P::Program>(i)), &code[0], code.size()) == 0);
    }
    CHECK(!p.write_code(ByteView(buffer.data(), buffer.size() - 1)));
    // Placement.
    CHECK(!p.placed());
    CHECK(!p.place(0));
    CHECK(!p.place(kBase + 64));
    CHECK(!p.place(0xffffff80u));
    CHECK(p.place(kBase));
    for (uint32_t i = 0; i < P::kCount; ++i) CHECK(p.address(static_cast<P::Program>(i)) == kBase + p.offset(static_cast<P::Program>(i)));
  }
  // An unknown chip.
  ChipInfo unknown = *find_chip(0x04020000);
  unknown.chip_id = 0x04090000;
  P p(g_arena);
  CHECK(p.compile(unknown) == ShaderError::Unsupported && !p.ready() && p.message()[0] != 0);
  CHECK(!p.place(kBase));
}

void test_allocation_failure() {
  bool succeeded = false;
  for (uint32_t n = 0; n < 20000 && !succeeded; n += 7) {
    drivertest::DmaArena arena{16ull << 20};
    P p(arena);
    arena.fail_after(n);
    const ShaderError e = p.compile(*find_chip(0x04030000));
    arena.clear_failures();
    if (e == ShaderError::None) {
      succeeded = true;
    } else {
      CHECK(e == ShaderError::OutOfMemory);
      CHECK(!p.ready());
    }
  }
  CHECK(succeeded);
}

struct Surfaces {
  SurfaceLayout layout[kMaxRenderTargets];
  TextureView views[kMaxRenderTargets];
  RenderTarget targets[kMaxRenderTargets];
  explicit Surfaces(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
      SurfaceRequest req;
      req.format = i == 0 ? ApiFormat::R8G8B8A8_SRGB : ApiFormat::R16G16B16A16_FLOAT;
      req.width = 256;
      req.height = 128;
      CHECK(layout_surface(req, layout[i]));
      views[i].layout = &layout[i];
      views[i].address = 0x01000000 + i * 0x100000;
      targets[i].format = req.format;
      targets[i].gmem_base = i * 0x10000;
    }
  }
};

void test_restore_color() {
  for (uint32_t n = 1; n <= 8; ++n) {
    Surfaces s(n);
    if (n == 3) s.views[1].layout = nullptr;   // a slot without a surface
    MrtState mrt;
    mrt.targets = ArrayView<const RenderTarget>(s.targets, n);
    mrt.gmem = true;
    mrt.bin_width = 128;
    Stream t;
    emit_restore_color(t.out, programs(), mrt, ArrayView<const TextureView>(s.views, n), kBuffers);
    CHECK(t.out.ok());
    FakeAdrenoA4xxStream m = t.run();
    CHECK(m.ok());
    // Vertex fetch: the positions and the coordinates.
    CHECK(m.reg(r::kVfdFetchInstr1(0)) == kBuffers.positions);
    CHECK(m.reg(r::kVfdFetchInstr1(1)) == kBuffers.coordinates);
    // The program: the blit FS for n buffers.
    CHECK(m.reg(r::kSpVsObjStart) == programs().address(P::kBlitVs));
    CHECK(m.reg(r::kSpFsObjStart) == programs().address(static_cast<P::Program>(P::kBlitFs1 + n - 1)));
    CHECK(m.reg(r::kRbFsOutputReg) == n);
    // sRGB off in the program and the MRTs.
    for (uint32_t i = 0; i < n; ++i) {
      CHECK(field(m.reg(r::kSpFsMrt(i)), r::kSpFsMrt_ColorSrgb) == 0);
      CHECK(field(m.reg(r::kSpFsMrt(i)), r::kSpFsMrt_Mrtformat) == color_format(s.targets[i].format).value().format);
      CHECK(field(m.reg(r::kRbMrtBufInfo(i)), r::kRbMrtBufInfo_ColorSrgb) == 0);
      CHECK(m.reg(r::kRbMrtBase(i)) == s.targets[i].gmem_base);
    }
    // Samplers (padded to pairs) and textures in the FS_TEX block, the render components and the draw last.
    std::vector<FakeAdrenoA4xxStream::LoadState> tex;
    for (const auto& l : m.loads())
      if (l.block == texture_block(Stage::Fragment)) tex.push_back(l);
    CHECK(tex.size() == 2);
    if (tex.size() == 2) {
      CHECK(tex[0].type == 0 && tex[0].data.size() == 2 * ((n + 1) / 2 * 2));
      uint32_t one[2];
      restore_sampler(one);
      CHECK(tex[0].data[0] == one[0] && tex[0].data[1] == one[1]);
      CHECK(field(one[0], r::kTexSamp0_WrapS) == 1 && field(one[0], r::kTexSamp0_WrapT) == 1 && field(one[0], r::kTexSamp0_WrapR) == 0);
      CHECK(tex[1].type == 1 && tex[1].data.size() == 8 * n);
      // The first texture: the surface without its SRGB bit.
      TextureView raw = s.views[0];
      raw.srgb_decode = false;
      uint32_t expected[8];
      CHECK(texture_descriptor(raw, expected));
      for (uint32_t k = 0; k < 8; ++k) CHECK(tex[1].data[k] == expected[k]);
      if (n == 3) {
        uint32_t empty[8];
        empty_texture_descriptor(empty);
        for (uint32_t k = 0; k < 8; ++k) CHECK(tex[1].data[8 + k] == empty[k]);
        CHECK(empty[0] == (5u << 4 | 5u << 7 | 5u << 10 | 5u << 13));
      }
    }
    CHECK(m.reg(r::kRbRenderComponents) == render_components(n));
    const auto draws = m.commands_of(0x38);   // CP_DRAW_INDX_OFFSET
    CHECK(draws.size() == 1);
    if (!draws.empty()) CHECK(draws[0].position + 4 == t.list.count());
  }
}

void test_restore_depth() {
  BinLayout layout;
  layout.bin_width = 128;
  layout.bin_height = 64;
  layout.depth_base = 0x20000;
  layout.stencil_base = 0x30000;
  SurfaceRequest dreq;
  dreq.format = ApiFormat::Z32_FLOAT;
  dreq.width = 256;
  dreq.height = 128;
  SurfaceLayout dl;
  CHECK(layout_surface(dreq, dl));
  TextureView depth;
  depth.layout = &dl;
  depth.address = 0x02000000;
  {
    Stream t;
    emit_restore_depth(t.out, programs(), layout, ApiFormat::Z32_FLOAT, depth, nullptr, kBuffers);
    CHECK(t.out.ok());
    FakeAdrenoA4xxStream m = t.run();
    CHECK(m.ok());
    CHECK(field(m.reg(r::kRbDepthControl), r::kRbDepthControl_ZWriteEnable) == 1);
    CHECK(m.reg(r::kGrasClClipCntl) == 0x80000);
    CHECK(m.reg(r::kSpFsObjStart) == programs().address(P::kDepthFs));
    CHECK(m.reg(r::kRbFsOutputReg) == (1u | r::kRbFsOutputReg_FragWritesZ.place(1)));
    CHECK(field(m.reg(r::kSpFsOutputReg), r::kSpFsOutputReg_DepthEnable) == 1);
    CHECK(m.reg(r::kRbRenderComponents) == 0);
    CHECK(!m.has(r::kRbMrtBufInfo(0)));
    uint32_t textures = 0;
    for (const auto& l : m.loads()) textures += l.block == texture_block(Stage::Fragment) && l.type == 1 ? l.data.size() / 8 : 0;
    CHECK(textures == 1);
    CHECK(m.commands_of(0x38).size() == 1);
  }
  {
    // Z32F_S8X24: the stencil plane as colour 0 from sampler 0, the depth from sampler 1.
    SurfaceRequest sreq;
    sreq.format = ApiFormat::S8_UINT;
    sreq.width = 256;
    sreq.height = 128;
    SurfaceLayout sl;
    CHECK(layout_surface(sreq, sl));
    TextureView stencil;
    stencil.layout = &sl;
    stencil.address = 0x03000000;
    stencil.format = ApiFormat::X32_S8X24_UINT;
    Stream t;
    emit_restore_depth(t.out, programs(), layout, ApiFormat::Z32_FLOAT_S8X24_UINT, depth, &stencil, kBuffers);
    CHECK(t.out.ok());
    FakeAdrenoA4xxStream m = t.run();
    CHECK(m.ok());
    CHECK(m.reg(r::kSpFsObjStart) == programs().address(P::kDepthStencilFs));
    CHECK(m.reg(r::kRbMrtBase(0)) == layout.stencil_base);
    CHECK(field(m.reg(r::kSpFsMrt(0)), r::kSpFsMrt_ColorUint) == 1);
    CHECK(m.reg(r::kRbRenderComponents) == render_components(1));
    std::vector<uint32_t> descs;
    for (const auto& l : m.loads())
      if (l.block == texture_block(Stage::Fragment) && l.type == 1) descs = l.data;
    CHECK(descs.size() == 16);
    uint32_t s0[8], d1[8];
    CHECK(texture_descriptor(stencil, s0));
    TextureView raw = depth;
    raw.srgb_decode = false;
    CHECK(texture_descriptor(raw, d1));
    if (descs.size() == 16)
      for (uint32_t k = 0; k < 8; ++k) CHECK(descs[k] == s0[k] && descs[8 + k] == d1[k]);
  }
}

void test_resolve() {
  Stream t;
  emit_resolve_program(t.out, programs(), kBuffers.positions);
  CHECK(t.out.ok());
  FakeAdrenoA4xxStream m = t.run();
  CHECK(m.ok());
  CHECK(m.reg(r::kVfdFetchInstr1(0)) == kBuffers.positions);
  CHECK(m.reg(r::kSpVsObjStart) == programs().address(P::kSolidVs));
  CHECK(m.reg(r::kSpFsObjStart) == programs().address(P::kSolidFs));
  // The colour constant: one vec4 of zeros into the FS constants.
  bool constant = false;
  for (const auto& l : m.loads()) {
    if (l.block == shader_block(Stage::Fragment) && l.type == 1 && l.data.size() == 4) {
      constant = l.data[0] == 0 && l.data[1] == 0 && l.data[2] == 0 && l.data[3] == 0 && l.dst_offset == 0;
    }
  }
  CHECK(constant);
}

void test_refusals() {
  Surfaces s(2);
  MrtState mrt;
  mrt.targets = ArrayView<const RenderTarget>(s.targets, 2);
  mrt.gmem = true;
  mrt.bin_width = 128;
  const ArrayView<const TextureView> views(s.views, 2);
  auto refused = [](auto&& emit) {
    Stream t;
    emit(t.out);
    return !t.out.ok() && t.list.count() == 0;
  };
  P unready(g_arena);
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, unready, mrt, views, kBuffers); }));
  P unplaced(g_arena);
  CHECK(unplaced.compile(*find_chip(0x04000500)) == ShaderError::None);
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, unplaced, mrt, views, kBuffers); }));
  CHECK(refused([&](StreamWriter& o) { emit_resolve_program(o, unplaced, kBuffers.positions); }));
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), mrt, ArrayView<const TextureView>(s.views, 1), kBuffers); }));
  MrtState none = mrt;
  none.targets = ArrayView<const RenderTarget>();
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), none, ArrayView<const TextureView>(), kBuffers); }));
  MrtState linear = mrt;
  linear.gmem = false;
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), linear, views, kBuffers); }));
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), mrt, views, BlitBuffers{0, 0x100}); }));
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), mrt, views, BlitBuffers{0x100, 0x102}); }));
  TextureView bad[2] = {s.views[0], s.views[1]};
  bad[1].address = 0x01000004;   // not 32-byte aligned
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), mrt, ArrayView<const TextureView>(bad, 2), kBuffers); }));
  RenderTarget etc[2] = {s.targets[0], s.targets[1]};
  etc[1].format = ApiFormat::ETC1_RGB8;
  MrtState etc_mrt = mrt;
  etc_mrt.targets = ArrayView<const RenderTarget>(etc, 2);
  CHECK(refused([&](StreamWriter& o) { emit_restore_color(o, programs(), etc_mrt, views, kBuffers); }));
  BinLayout layout;
  CHECK(refused([&](StreamWriter& o) { emit_restore_depth(o, programs(), layout, ApiFormat::Z24X8_UNORM, s.views[0], nullptr, kBuffers); }));
  CHECK(refused([&](StreamWriter& o) {
    emit_restore_depth(o, programs(), layout, ApiFormat::Z32_FLOAT_S8X24_UINT, s.views[0], nullptr, kBuffers);
  }));
  TextureView empty;
  CHECK(refused([&](StreamWriter& o) { emit_restore_depth(o, programs(), layout, ApiFormat::Z32_FLOAT, empty, nullptr, kBuffers); }));
  CHECK(refused([&](StreamWriter& o) { emit_resolve_program(o, programs(), 2); }));
}

}  // namespace

int main() {
  test_compile();
  test_allocation_failure();
  test_restore_color();
  test_restore_depth();
  test_resolve();
  test_refusals();
  if (g_failed) {
    printf("AdrenoA4xxBlitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxBlitTest: all passed\n");
  return 0;
}
