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

// Host test of A3xx GMEM and bypass rendering (AdrenoA3xxGmem) against docs/Hardware/Qualcomm/AdrenoA3xx.md 11.10, 11.12 and 16:
//
//   - the plan (bins, GMEM placement, the binning decision) and every framebuffer refusal;
//   - the per-bin registers worked out by hand (RB_MRT[n].BUF_INFO / BUF_BASE, SP_FS_IMAGE_OUTPUT, RB_DEPTH_INFO / PITCH, RB_STENCIL_INFO / PITCH);
//   - the binning pass in the document's order, on A330 and on A320 with the dummy resolve-pass draw before and after it;
//   - the resolve (colour, Z24S8, Z32F with DEPTH32_RESOLVE, separate S8) and the restore (texture coordinates written with CP_MEM_WRITE, UCHE
//     invalidated, the blit registers, depth through its colour view, Z32F through the depth-writing shader);
//   - whole batches run on the GMEM model (FakeAdrenoA3xxGmem.hpp): framebuffers of many bins, MRT of three formats, Z24S8, Z32F_S8X24, Z16, partial
//     draws over loaded contents, every bin rendered exactly once in serpentine order, and identical memory with and without hardware binning;
//   - bypass rendering and its refusals; every refusal of check_batch, and the writer left without a dword on a bad batch.
// The blit shaders are compiled from TGSI by the real ir3 compiler for an A320.
#include <stdio.h>
#include <string.h>
#include <set>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA3xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRaster.hpp"
#include "FakeAdrenoA3xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using drivertest::A3xxGmemModel;
using drivertest::A3xxStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_alloc(64ull << 20);

constexpr uint32_t kA320 = 0x03020002, kA330 = 0x03030002, kA306 = 0x03000600;
constexpr uint32_t kMemoryBase = 0x01000000, kMemoryBytes = 8u << 20;
constexpr uint32_t kRenderingIb = 0x00800000, kBinningIb = 0x00900000;

struct Stream {
  List<uint32_t> words{g_alloc};
  StreamWriter out{Generation::A3xx, words};
  A3xxStream decode() const {
    std::vector<uint32_t> copy;
    for (const uint32_t w : words.view()) copy.push_back(w);
    return A3xxStream(copy);
  }
};

float as_float(uint32_t bits) {
  float f;
  memcpy(&f, &bits, 4);
  return f;
}

// --- the blit shaders, compiled by ir3 ---

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : bin(a) {}
  gpu::ShaderBinary bin;
};

struct BlitShaders {
  Compiled solid_vs{g_alloc}, solid_fs{g_alloc}, blit_vs{g_alloc}, blit_fs{g_alloc}, depth_fs{g_alloc};
  ShaderInfo info[5];
  GmemShaders g;
  bool ok = false;
};

bool compile(const char* text, gpu::ShaderBackendStage stage, Compiled& out) {
  const adreno_ir3::ChipInfo a320 = adreno_ir3::identify_gpu_id(320).value();
  adreno_ir3::AdrenoIr3ShaderBackend backend(g_alloc, a320);
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  const gpu::ShaderError e = backend.compile(src, gpu::ShaderOptions(), out.bin);
  if (e != gpu::ShaderError::None) printf("compile failed: %s (line %u)\n", out.bin.message, out.bin.line);
  return e == gpu::ShaderError::None;
}

BlitShaders* g_shaders = nullptr;

void build_shaders(BlitShaders& s) {
  using St = gpu::ShaderBackendStage;
  const char* solid_vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
  const char* solid_fs = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\n0: MOV OUT[0], IMM[0]\n1: END\n";
  const char* blit_vs = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
  const char* blit_fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                        "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
  const char* depth_fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
                         "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MOV OUT[0].z, TEMP[0].xxxx\n2: END\n";
  s.ok = compile(solid_vs, St::Vertex, s.solid_vs) && compile(solid_fs, St::Fragment, s.solid_fs) && compile(blit_vs, St::Vertex, s.blit_vs) &&
         compile(blit_fs, St::Fragment, s.blit_fs) && compile(depth_fs, St::Fragment, s.depth_fs);
  if (!s.ok) return;
  Compiled* all[5] = {&s.solid_vs, &s.solid_fs, &s.blit_vs, &s.blit_fs, &s.depth_fs};
  for (uint32_t i = 0; i < 5; ++i) s.ok &= shader_info_from(all[i]->bin.metadata, 0x00100000 + i * 0x1000, &s.info[i]) == ProgramError::None;
  s.g.solid_vs = &s.info[0];
  s.g.solid_fs = &s.info[1];
  s.g.blit_vs = &s.info[2];
  s.g.blit_fs = &s.info[3];
  s.g.depth_fs = &s.info[4];
  s.g.solid_position_regid = static_cast<uint8_t>(s.solid_vs.bin.metadata.inputs[0].location);
  s.g.blit_position_regid = static_cast<uint8_t>(s.blit_vs.bin.metadata.inputs[0].location);
  s.g.blit_texcoord_regid = static_cast<uint8_t>(s.blit_vs.bin.metadata.inputs[1].location);
}

// --- memory of the model ---

struct Arena {
  uint32_t next = kMemoryBase;
  uint32_t take(uint32_t bytes) {
    const uint32_t a = next;
    next += (bytes + 4095) & ~4095u;
    return a;
  }
};

GmemSurface surface(Arena& a, Format f, uint32_t width, uint32_t height, uint32_t cpp, uint32_t pad = 64) {
  GmemSurface s;
  s.format = f;
  s.pitch = ((width * cpp + 31) & ~31u) + pad;
  s.address = a.take(s.pitch * height);
  return s;
}

// The plan of one batch plus everything the GmemBatch points at.
struct Setup {
  GmemFramebuffer fb;
  GmemPlan plan;
  GmemShaders shaders;
  uint32_t pipe_data[kVscPipes] = {};
  GmemBatch batch;
  void finish(uint32_t gmem_bytes, bool allow_binning, Arena& arena) {
    CHECK(plan_gmem(fb, gmem_bytes, allow_binning, &plan) == GmemError::None);
    shaders = g_shaders->g;
    shaders.vertices = arena.take(kBlitVertexBytes);
    shaders.scratch = arena.take(kA320ScratchBytes);
    for (uint32_t& p : pipe_data) p = arena.take(4096);
    batch.plan = &plan;
    batch.fb = &fb;
    batch.shaders = &shaders;
    batch.visibility.size_address = arena.take(kVscSizeBufferBytes);
    batch.visibility.pipe_data = ArrayView<const uint32_t>(pipe_data, kVscPipes);
    batch.visibility.pipe_data_bytes = 4096;
    batch.streams = GmemStreams{kBinningIb, 64, kRenderingIb, 128};
  }
};

// --- plan ---

void test_plan() {
  Arena a;
  GmemFramebuffer fb;
  fb.width = 1920;
  fb.height = 1080;
  fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 1920, 1080, 4);
  fb.colour_count = 1;
  fb.depth = surface(a, Format::Z24UnormS8Uint, 1920, 1080, 4);
  GmemPlan p;
  CHECK(plan_gmem(fb, 512 * 1024, true, &p) == GmemError::None);
  CHECK(p.layout.bin_width % 32 == 0 && p.layout.bin_height % 32 == 0 && p.layout.columns * p.layout.bin_width >= 1920 &&
        p.layout.rows * p.layout.bin_height >= 1080 && p.layout.gmem_used <= 512 * 1024);
  CHECK(p.layout.colour_base[0] == 0 && p.layout.depth_base % (16 * 1024) == 0 && p.layout.depth_base >= p.layout.bin_width * p.layout.bin_height * 4);
  CHECK(p.layout.stencil_base == 0xffffffff && p.binning && p.pipes.pipe_count > 0 && p.mrt_count == 1);
  CHECK(plan_gmem(fb, 512 * 1024, false, &p) == GmemError::None && !p.binning && p.pipes.pipe_count == 0);
  // One bin: no binning.
  GmemFramebuffer small;
  small.width = small.height = 64;
  small.colour[0] = surface(a, Format::R8g8b8a8Unorm, 64, 64, 4);
  small.colour_count = 1;
  CHECK(plan_gmem(small, 512 * 1024, true, &p) == GmemError::None && p.layout.bins() == 1 && !p.binning);
  // Separate stencil: Z32F_S8X24 takes 4 + 1 bytes per pixel.
  GmemFramebuffer z;
  z.width = z.height = 64;
  z.depth = surface(a, Format::Z32FloatS8x24Uint, 64, 64, 4);
  z.stencil = surface(a, Format::S8Uint, 64, 64, 1);
  CHECK(plan_gmem(z, 512 * 1024, true, &p) == GmemError::None && p.layout.depth_base == 0 && p.layout.stencil_base == 16 * 1024 && p.mrt_count == 1);
  // Refusals.
  GmemFramebuffer bad = small;
  bad.width = 0;
  CHECK(plan_gmem(bad, 512 * 1024, true, &p) == GmemError::BadFramebuffer);
  bad = small;
  bad.width = 8193;
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = small;
  bad.colour[0].address += 16;
  CHECK(check_framebuffer(bad) == GmemError::BadArgument);
  bad = small;
  bad.colour[0].pitch = 64 * 4 - 32;   // shorter than a row
  CHECK(check_framebuffer(bad) == GmemError::BadArgument);
  bad = small;
  bad.colour[0].pitch += 8;   // not a multiple of 32
  CHECK(check_framebuffer(bad) == GmemError::BadArgument);
  bad = small;
  bad.colour[0].format = Format::R8Snorm;   // not renderable
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = small;
  bad.colour_count = 0;   // a bound target past the count
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = small;
  bad.colour_count = 5;
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = z;
  bad.stencil = GmemSurface();   // Z32F_S8X24 without its S8 plane
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = small;
  bad.depth = surface(a, Format::Z24UnormS8Uint, 64, 64, 4);
  bad.stencil = surface(a, Format::S8Uint, 64, 64, 1);   // packed depth/stencil plus a separate stencil
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = small;
  bad.depth = surface(a, Format::R8g8b8a8Unorm, 64, 64, 4);   // not a depth format
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  bad = small;
  bad.stencil = surface(a, Format::R8Unorm, 64, 64, 1);
  CHECK(check_framebuffer(bad) == GmemError::BadFramebuffer);
  GmemFramebuffer none;
  none.width = none.height = 64;
  CHECK(check_framebuffer(none) == GmemError::BadFramebuffer);
  CHECK(plan_gmem(small, 1024, true, &p) == GmemError::DoesNotFit);
  // Z16 with a separate S8 is a valid combination.
  GmemFramebuffer zs = small;
  zs.depth = surface(a, Format::Z16Unorm, 64, 64, 2);
  zs.stencil = surface(a, Format::S8Uint, 64, 64, 1);
  CHECK(check_framebuffer(zs) == GmemError::None);
  CHECK(strcmp(gmem_error_name(GmemError::DoesNotFit), "does not fit GMEM") == 0);
}

// --- per-bin registers by hand ---

void test_bin_registers() {
  Arena a;
  Setup s;
  s.fb.width = 256;
  s.fb.height = 128;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Srgb, 256, 128, 4);
  s.fb.colour[1] = surface(a, Format::R8g8Unorm, 256, 128, 2);
  s.fb.colour_count = 2;
  s.fb.depth = surface(a, Format::Z16Unorm, 256, 128, 2);
  s.fb.stencil = surface(a, Format::S8Uint, 256, 128, 1);
  s.finish(1024 * 1024, true, a);
  const BinLayout& l = s.plan.layout;
  CHECK(l.bins() == 1 && l.bin_width == 256 && l.bin_height == 128);
  CHECK(l.colour_base[0] == 0 && l.colour_base[1] == 131072 && l.depth_base == 196608 && l.stencil_base == 262144);
  Stream st;
  emit_bin_colour_targets(st.out, s.plan, s.fb);
  emit_bin_depth_stencil(st.out, s.plan, s.fb);
  CHECK(st.out.ok());
  const A3xxStream d = st.decode();
  // RB_MRT[0]: RGBA8 format 8, TILE_32X32 (2 << 6), pitch 1024 >> 5 = 32 at bit 17, swap WZYX, sRGB bit 14.
  CHECK(d.reg(reg::kRbMrtBufInfo.at(0)) == (8u | 2u << 6 | 32u << 17 | 1u << 14));
  CHECK(d.reg(reg::kRbMrtBufBase.at(0)) == 0);
  // RB_MRT[1]: RG8 format 12, pitch 512 >> 5 = 16, base 131072 >> 5 in 31:4.
  CHECK(d.reg(reg::kRbMrtBufInfo.at(1)) == (12u | 2u << 6 | 16u << 17) && d.reg(reg::kRbMrtBufBase.at(1)) == (131072u >> 5) << 4);
  CHECK(d.reg(reg::kRbMrtBufInfo.at(2)) == 0 && d.reg(reg::kRbMrtBufBase.at(3)) == 0);
  // SP_FS_IMAGE_OUTPUT: sRGB renders through R16G16B16A16_FLOAT (27), RG8 as itself (12).
  CHECK(d.reg(reg::kSpFsImageOutput.at(0)) == 27 && d.reg(reg::kSpFsImageOutput.at(1)) == 12 && d.reg(reg::kSpFsImageOutput.at(2)) == 0);
  // Depth: base 196608 >> 12 = 48 at bit 11, DEPTHX_16; pitch 256 * 2 >> 3 = 64. Stencil: base 64 at bit 11, pitch 256 >> 3 = 32.
  CHECK(d.reg(reg::kRbDepthInfo) == (48u << 11 | 0) && d.reg(reg::kRbDepthPitch) == 64);
  CHECK(d.reg(reg::kRbStencilInfo) == (64u << 11) && d.reg(reg::kRbStencilPitch) == 32);
  // Without depth and stencil both are written 0.
  Setup c;
  c.fb.width = c.fb.height = 64;
  c.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 64, 64, 4);
  c.fb.colour_count = 1;
  c.finish(1024 * 1024, true, a);
  Stream st2;
  emit_bin_depth_stencil(st2.out, c.plan, c.fb);
  const A3xxStream d2 = st2.decode();
  CHECK(d2.reg(reg::kRbDepthInfo) == 0 && d2.reg(reg::kRbDepthPitch) == 0 && d2.reg(reg::kRbStencilInfo) == 0 && d2.reg(reg::kRbStencilPitch) == 0);
}

// --- binning pass ---

uint32_t first_value(const A3xxStream& d, uint32_t r) {
  const int i = d.write_index(r);
  return i < 0 ? 0xdeadbeef : d.steps[i].value;
}

void test_binning_pass() {
  Arena a;
  Setup s;
  s.fb.width = 1920;
  s.fb.height = 1080;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 1920, 1080, 4);
  s.fb.colour[1] = surface(a, Format::R8g8b8a8Unorm, 1920, 1080, 4);
  s.fb.colour_count = 2;
  s.finish(1024 * 1024, true, a);
  CHECK(s.plan.binning);
  const uint32_t bw = s.plan.layout.bin_width >> 5;
  Stream st;
  emit_binning_pass(st.out, chip_config(kA330), s.batch);
  CHECK(st.out.ok());
  const A3xxStream d = st.decode();
  CHECK(d.error.empty() && d.packets(pkt::kOpDrawIndx2).empty() && d.packets(pkt::kOpInvalidateState).empty());
  const int enable = d.write_index(reg::kVscBinControl);
  const int ib = d.packet_index(pkt::kOpIndirectBufferPfd);
  const int disable = d.write_index(reg::kVscBinControl, enable + 1);
  CHECK(enable >= 0 && ib > enable && disable > ib && d.steps[enable].value == 1 && d.steps[disable].value == 0);
  CHECK(d.steps[ib].payload[0] == kBinningIb && d.steps[ib].payload[1] == 64);
  // Steps 3-9 before the call.
  CHECK(first_value(d, reg::kGrasScControl) == (1u << 4));   // RB_TILING_PASS, MSAA_ONE
  CHECK(d.reg(reg::kRbFrameBufferDimension) == (1920u | 1080u << 14));
  CHECK(first_value(d, reg::kRbRenderControl) == (1u << 12 | bw << 4));   // ALPHA never, DISABLE_COLOR_PIPE, BIN_WIDTH
  CHECK(first_value(d, reg::kRbLrzVscControl) == 2 && first_value(d, reg::kRbWindowOffset) == 0);
  CHECK(d.reg(reg::kGrasScScreenScissorTl) == 0 && d.reg(reg::kGrasScScreenScissorBr) == (1919u | 1079u << 16));
  CHECK(first_value(d, reg::kRbModeControl) == (1u << 8 | 1u << 15));   // TILING, MARB_CACHE_SPLIT_MODE, MRT 0
  for (uint32_t n = 0; n < 4; ++n) CHECK(d.write_index(reg::kRbMrtControl.at(n)) >= 0 && d.write_index(reg::kRbMrtControl.at(n)) < ib && d.reg(reg::kRbMrtControl.at(n)) == 0);
  CHECK(first_value(d, reg::kPcVstreamControl) == (1u << 16));
  // Step 11 after the call.
  CHECK(d.reg(reg::kSpSpCtrlReg) == (1u << 16 | 1u << 18 | 1u << 20) && d.write_index(reg::kSpSpCtrlReg) > ib);
  CHECK(d.reg(reg::kRbLrzVscControl) == 0 && d.reg(reg::kGrasScControl) == 0);
  CHECK(d.reg(reg::kRbModeControl) == (1u << 15 | 1u << 12));   // RENDERING, MARB, MRT 1 (2 targets)
  CHECK(d.reg(reg::kRbRenderControl) == (1u << 13 | bw << 4));
  // Step 12: CACHE_FLUSH, WFI, NOP of 4, WFI; no dummy draw on A330.
  CHECK(d.packets(pkt::kOpEventWrite).size() == 1 && d.packets(pkt::kOpEventWrite)[0][0] == pkt::kEventCacheFlush);
  CHECK(d.packets(pkt::kOpNop).size() == 1 && d.packets(pkt::kOpNop)[0].size() == 4 && d.packets(pkt::kOpDrawIndx).empty());

  // A320: the workaround before (then WFI and CP_INVALIDATE_STATE 0x7fff) and after; the dummy draw after the flush.
  Stream w;
  emit_binning_pass(w.out, chip_config(kA320), s.batch);
  CHECK(w.out.ok());
  const A3xxStream e = w.decode();
  const std::vector<std::vector<uint32_t>> d2 = e.packets(pkt::kOpDrawIndx2);
  CHECK(d2.size() == 2 && e.packets(pkt::kOpInvalidateState).size() == 1 && e.packets(pkt::kOpInvalidateState)[0][0] == 0x7fff);
  const int first_wa = e.packet_index(pkt::kOpDrawIndx2);
  const int inval = e.packet_index(pkt::kOpInvalidateState);
  const int call = e.packet_index(pkt::kOpIndirectBufferPfd);
  const int second_wa = e.packet_index(pkt::kOpDrawIndx2, first_wa + 1);
  const int dummy = e.packet_index(pkt::kOpDrawIndx, call);
  CHECK(first_wa < inval && inval < call && call < dummy && dummy < second_wa);
  CHECK(e.steps[dummy].payload[2] == 0 && pkt::kDrawIndx_1_PrimType.take(e.steps[dummy].payload[1]) == 1 &&
        pkt::kDrawIndx_1_VisCull.take(e.steps[dummy].payload[1]) == 0);
  // Without hardware binning or a binning stream: refused.
  Setup nb = s;
  nb.plan.binning = false;
  nb.batch.plan = &nb.plan;
  Stream r;
  emit_binning_pass(r.out, chip_config(kA330), nb.batch);
  CHECK(!r.out.ok() && r.out.dwords() == 0);
}

void test_a320_workaround() {
  Arena a;
  Setup s;
  s.fb.width = 1024;
  s.fb.height = 768;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 1024, 768, 4);
  s.fb.colour_count = 1;
  s.finish(512 * 1024, true, a);
  Stream st;
  emit_a320_binning_workaround(st.out, chip_config(kA320), s.plan, s.shaders);
  CHECK(st.out.ok());
  const A3xxStream d = st.decode();
  CHECK(first_value(d, reg::kRbModeControl) == (2u << 8 | 1u << 15));
  CHECK(first_value(d, reg::kRbRenderControl) == (1u << 4 | 1u << 12));   // BIN_WIDTH 32, DISABLE_COLOR_PIPE, never
  CHECK(d.reg(reg::kRbCopyControl) == 0 && d.reg(reg::kRbCopyDestBase) == (s.shaders.scratch >> 5) << 4 && d.reg(reg::kRbCopyDestPitch) == 4);
  CHECK(d.reg(reg::kRbCopyDestInfo) == (8u << 2 | 0xfu << 14));
  CHECK(first_value(d, reg::kGrasScControl) == (2u << 4 | 1u << 12));
  // HLSQ_CONTROL_0..3 of the workaround (the last write of 0 is the "afterwards" value).
  const int h0 = d.write_index(reg::kHlsqControl0Reg, d.packet_index(pkt::kOpLoadState) < 0 ? 0 : d.packet_index(pkt::kOpLoadState));
  CHECK(h0 >= 0 && d.steps[h0].value == (1u << 4 | 1u << 6 | 1u << 10 | 1u << 29));
  CHECK(d.steps[h0 + 1].value == (1u << 8) && d.steps[h0 + 2].value == (31u << 26) && d.steps[h0 + 3].value == 0);
  CHECK(d.reg(reg::kHlsqConstFspresvRangeReg) == 0x00200020);
  CHECK(d.reg(reg::kRbMsaaControl) == (1u << 10 | 0xffffu << 16) && d.reg(reg::kRbDepthControl) == 0 && d.reg(reg::kRbStencilControl) == 0);
  CHECK(d.reg(reg::kGrasScWindowScissorTl) == (1u << 16) && d.reg(reg::kGrasScWindowScissorBr) == (1u << 16));
  CHECK(d.reg(reg::kGrasScScreenScissorTl) == 0 && d.reg(reg::kGrasScScreenScissorBr) == 31);
  CHECK(d.reg(reg::kGrasClVportXoffset) == 0 && d.reg(reg::kGrasClVportXscale) == kFloatOne && d.reg(reg::kGrasClVportYscale) == kFloatOne &&
        d.reg(reg::kGrasClVportZscale) == kFloatOne);
  CHECK(first_value(d, reg::kGrasClClipCntl) == (1u << 16 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21) && d.reg(reg::kGrasClClipCntl) == 0);
  CHECK(d.reg(reg::kGrasClGbClipAdj) == 0);
  const std::vector<std::vector<uint32_t>> draws = d.packets(pkt::kOpDrawIndx2);
  CHECK(draws.size() == 1 && draws[0].size() == 5 && draws[0][0] == 0 && draws[0][2] == 2 && draws[0][3] == 2 && draws[0][4] == 1);
  CHECK(draws[0][1] == (8u | 1u << 6 | 1u << 11 | 1u << 14));   // RECTLIST, immediate, 32-bit, PRE_DRAW_INITIATOR_ENABLE
  // Afterwards: HLSQ_CONTROL_0 TWO_QUADS, VFD_PERFCOUNTER0_SELECT 0, VSC_BIN_SIZE, RENDERING_PASS.
  CHECK(d.reg(reg::kHlsqControl0Reg) == 0 && d.reg(reg::kVfdPerfcounter0Select) == 0 && d.reg(reg::kGrasScControl) == 0);
  CHECK(d.reg(reg::kVscBinSize) == ((s.plan.layout.bin_width >> 5) | (s.plan.layout.bin_height >> 5) << 5));
  // The solid program's vertex fetch reads the blit vertex buffer.
  CHECK(d.reg(reg::kVfdFetchInstr1.at(0)) == s.shaders.vertices);
  GmemShaders noscratch = s.shaders;
  noscratch.scratch = 0;
  Stream r;
  emit_a320_binning_workaround(r.out, chip_config(kA320), s.plan, noscratch);
  CHECK(!r.out.ok() && r.out.dwords() == 0);
}

// --- resolve and restore ---

void test_resolve() {
  Arena a;
  Setup s;
  s.fb.width = s.fb.height = 64;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 64, 64, 4);
  s.fb.colour_count = 1;
  s.fb.depth = surface(a, Format::Z32FloatS8x24Uint, 64, 64, 4);
  s.fb.depth.tiled = true;
  s.fb.stencil = surface(a, Format::S8Uint, 64, 64, 1);
  s.finish(1024 * 1024, true, a);
  Stream st;
  emit_resolve(st.out, chip_config(kA330), s.batch);
  CHECK(st.out.ok());
  const A3xxStream d = st.decode();
  CHECK(d.reg(reg::kRbDepthControl) == 0 && d.reg(reg::kRbStencilControl) == 0);
  CHECK(d.reg(reg::kRbStencilrefmask) == 0xffff0000 && d.reg(reg::kRbStencilrefmaskBf) == 0xffff0000);
  CHECK(d.reg(reg::kGrasSuModeControl) == 0 && d.reg(reg::kGrasClClipCntl) == 0);
  CHECK(as_float(d.reg(reg::kGrasClVportXoffset)) == 31.5f && as_float(d.reg(reg::kGrasClVportXscale)) == 32.0f &&
        as_float(d.reg(reg::kGrasClVportYoffset)) == 31.5f && as_float(d.reg(reg::kGrasClVportYscale)) == -32.0f &&
        as_float(d.reg(reg::kGrasClVportZscale)) == 1.0f && d.reg(reg::kGrasClVportZoffset) == 0);
  CHECK(d.reg(reg::kRbModeControl) == (2u << 8 | 1u << 15));
  CHECK(d.reg(reg::kRbRenderControl) == (1u << 12 | 1u << 13 | (64u >> 5) << 4));
  CHECK(d.reg(reg::kGrasScControl) == (2u << 4 | 1u << 12));
  CHECK(d.reg(reg::kPcPrimVtxCntl) == (2u << 5 | 2u << 8 | 1u << 25));
  CHECK(d.reg(reg::kGrasScWindowScissorTl) == 0 && d.reg(reg::kGrasScWindowScissorBr) == (63u | 63u << 16));
  CHECK(d.reg(reg::kVfdIndexMin) == 0 && d.reg(reg::kVfdIndexMax) == 2);
  // Three copies, each RB_COPY_CONTROL..DEST_INFO then a RECTLIST of 2 vertices.
  std::vector<uint32_t> controls, bases, infos;
  for (size_t i = 0; i < d.steps.size(); ++i) {
    if (d.steps[i].kind == drivertest::A3xxStep::Kind::Write && d.steps[i].reg == reg::kRbCopyControl) {
      controls.push_back(d.steps[i].value);
      bases.push_back(d.steps[i + 1].value);
      infos.push_back(d.steps[i + 3].value);
    }
  }
  CHECK(controls.size() == 3);
  CHECK(controls[0] == (1u << 4 | 0));   // RB_COPY_RESOLVE, GMEM 0
  CHECK(controls[1] == (5u << 4 | s.plan.layout.depth_base | 1u << 12));   // RB_COPY_DEPTH_STENCIL, DEPTH32_RESOLVE
  CHECK(controls[2] == (5u << 4 | s.plan.layout.stencil_base));
  CHECK(bases[0] == (s.fb.colour[0].address >> 5) << 4 && bases[1] == (s.fb.depth.address >> 5) << 4 && bases[2] == (s.fb.stencil.address >> 5) << 4);
  CHECK(infos[0] == (8u << 2 | 0xfu << 14) && infos[1] == (1u | 8u << 2 | 0xfu << 14) && infos[2] == (21u << 2 | 0xfu << 14));
  const std::vector<std::vector<uint32_t>> draws = d.packets(pkt::kOpDrawIndx);
  CHECK(draws.size() == 3 && draws[0][1] == (8u | 2u << 6 | 1u << 14) && draws[0][2] == 2);
  // Z24S8: no DEPTH32_RESOLVE; nothing stored: nothing emitted.
  Setup z = s;
  z.fb.depth = surface(a, Format::Z24UnormS8Uint, 64, 64, 4);
  z.fb.stencil = GmemSurface();
  z.finish(1024 * 1024, true, a);
  Stream st2;
  emit_resolve(st2.out, chip_config(kA330), z.batch);
  const A3xxStream d2 = st2.decode();
  CHECK(st2.out.ok() && d2.reg(reg::kRbCopyControl) == (5u << 4 | z.plan.layout.depth_base));
  z.batch.ops.store_colour[0] = false;
  z.batch.ops.store_depth = false;
  Stream st3;
  emit_resolve(st3.out, chip_config(kA330), z.batch);
  CHECK(st3.out.ok() && st3.out.dwords() == 0);
  // Patch level 0: the dummy draw (VIS_CULL use) and HLSQ_CONST_VSPRESV_RANGE_REG = 0 before every copy draw.
  Stream p0;
  emit_resolve(p0.out, chip_config(kA306), s.batch);
  const A3xxStream d3 = p0.decode();
  uint32_t dummies = 0;
  for (const std::vector<uint32_t>& dr : d3.packets(pkt::kOpDrawIndx)) dummies += dr[2] == 0 && pkt::kDrawIndx_1_VisCull.take(dr[1]) == 1;
  CHECK(p0.out.ok() && dummies == 3 && d3.write_count(reg::kHlsqConstVspresvRangeReg) == 3);
}

void test_restore() {
  Arena a;
  Setup s;
  s.fb.width = 1000;
  s.fb.height = 500;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 1000, 500, 4);
  s.fb.colour_count = 1;
  s.fb.depth = surface(a, Format::Z24UnormS8Uint, 1000, 500, 4);
  s.finish(256 * 1024, false, a);
  s.batch.ops.load_colour[0] = true;
  s.batch.ops.load_depth = true;
  const BinLayout& l = s.plan.layout;
  CHECK(l.columns > 1 && l.rows > 1);
  CHECK(check_batch(chip_config(kA330), s.batch) == GmemError::None);
  Stream st;
  emit_restore(st.out, chip_config(kA330), s.batch, 1, 1);
  CHECK(st.out.ok());
  const A3xxStream d = st.decode();
  const BinRect r = bin_rect(l, 1, 1);
  const std::vector<std::vector<uint32_t>> writes = d.packets(pkt::kOpMemWrite);
  CHECK(writes.size() == 1 && writes[0].size() == 5 && writes[0][0] == s.shaders.vertices + kBlitTexcoordOffset);
  CHECK(as_float(writes[0][1]) == static_cast<float>(r.x1) / 1000.0f && as_float(writes[0][2]) == static_cast<float>(r.y1) / 500.0f);
  CHECK(as_float(writes[0][3]) == static_cast<float>(r.x1 + r.width()) / 1000.0f && as_float(writes[0][4]) == static_cast<float>(r.y1 + r.height()) / 500.0f);
  // Flush, WFI, then the UCHE invalidated, before the draws.
  const int mw = d.packet_index(pkt::kOpMemWrite);
  const int inval = d.write_index(reg::kUcheCacheInvalidate1Reg);
  CHECK(inval > mw && d.steps[inval].value == 0x90000000 && d.reg(reg::kUcheCacheInvalidate0Reg) == 0 && inval < d.packet_index(pkt::kOpDrawIndx));
  CHECK(d.reg(reg::kRbRenderControl) == (7u << 24 | (l.bin_width >> 5) << 4));   // ALPHA always, no ENABLE_GMEM
  CHECK(d.reg(reg::kRbDepthControl) == (1u << 4) && d.reg(reg::kRbDepthInfo) == 0 && d.reg(reg::kRbWindowOffset) == 0);
  CHECK(d.reg(reg::kRbStencilControl) == (7u << 8 | 7u << 20) && d.reg(reg::kGrasClClipCntl) == (1u << 12));
  CHECK(d.reg(reg::kGrasScControl) == (1u << 12) && d.reg(reg::kPcPrimVtxCntl) == 2);
  CHECK(d.reg(reg::kGrasScScreenScissorBr) == ((r.width() - 1) | (r.height() - 1) << 16) && d.reg(reg::kGrasScWindowScissorBr) == d.reg(reg::kGrasScScreenScissorBr));
  CHECK(as_float(d.reg(reg::kGrasClVportXscale)) == r.width() / 2.0f && as_float(d.reg(reg::kGrasClVportYscale)) == -(r.height() / 2.0f));
  CHECK(d.reg(reg::kRbMrtControl.at(0)) == (12u << 8 | 0xfu << 24) && d.reg(reg::kRbMrtBlendControl.at(0)) == (1u | 1u << 16));
  // Two draws: colour into GMEM 0, then the depth through its RGBA8 view at the depth base.
  CHECK(d.packets(pkt::kOpDrawIndx).size() == 2 && d.reg(reg::kRbMrtBufBase.at(0)) == (l.depth_base >> 5) << 4);
  // The last texture is the Z24S8 surface seen as R8G8B8A8_UNORM (TFMT 51), nearest, clamp to edge.
  std::vector<uint32_t> descriptor;
  for (const std::vector<uint32_t>& p : d.packets(pkt::kOpLoadState))
    if (pkt::kLoadState_0_StateBlock.take(p[0]) == pkt_enums::adreno_state_block::kSbFragTex && pkt::kLoadState_1_StateType.take(p[1]) == 1) descriptor = p;
  CHECK(descriptor.size() == 6 && reg::kTexConst0_Fmt.take(descriptor[2]) == 51 && reg::kTexConst1_Width.take(descriptor[3]) == 1000 &&
        reg::kTexConst2_Pitch.take(descriptor[4]) == s.fb.depth.pitch);
  // Vertex fetch: position and texture coordinate from the blit vertex buffer.
  CHECK(d.reg(reg::kVfdFetchInstr1.at(0)) == s.shaders.vertices && d.reg(reg::kVfdFetchInstr1.at(1)) == s.shaders.vertices + kBlitTexcoordOffset);
  // Z32F: the depth-writing program, RB_DEPTH_CONTROL and RB_DEPTH_INFO of 11.10.
  Setup z;
  z.fb.width = z.fb.height = 64;
  z.fb.depth = surface(a, Format::Z32Float, 64, 64, 4);
  z.finish(1024 * 1024, true, a);
  z.batch.ops.load_depth = true;
  Stream sz;
  emit_restore(sz.out, chip_config(kA330), z.batch, 0, 0);
  CHECK(sz.out.ok());
  const A3xxStream dz = sz.decode();
  CHECK(dz.reg(reg::kRbDepthControl) == (1u | 1u << 1 | 1u << 2 | 1u << 3 | 7u << 4));
  CHECK(dz.reg(reg::kRbDepthInfo) == ((z.plan.layout.depth_base >> 12) << 11 | 2u) && dz.reg(reg::kRbDepthPitch) == (4u * 64) >> 3);
  CHECK(dz.reg(reg::kRbMrtControl.at(0)) == 0 && dz.packets(pkt::kOpDrawIndx).size() == 1);
  CHECK(reg::kSpFsOutputReg_DepthEnable.take(dz.reg(reg::kSpFsOutputReg)) == 1);
  // Nothing loaded: nothing emitted; a bin outside the layout: refused.
  z.batch.ops.load_depth = false;
  Stream none;
  emit_restore(none.out, chip_config(kA330), z.batch, 0, 0);
  CHECK(none.out.ok() && none.out.dwords() == 0);
  Stream out_of_range;
  emit_restore(out_of_range.out, chip_config(kA330), s.batch, l.columns, 0);
  CHECK(!out_of_range.out.ok() && out_of_range.out.dwords() == 0);
}

// --- whole batches on the model ---

uint8_t pattern(uint32_t x, uint32_t y, uint32_t id, uint32_t k) { return static_cast<uint8_t>(x * 7 + y * 13 + id * 31 + k * 3 + 1); }

struct ModelRun {
  std::vector<uint8_t> before, after;
  uint32_t bins_rendered = 0, binning_calls = 0;
  std::set<std::pair<uint32_t, uint32_t>> bins_seen;
  std::vector<uint32_t> order;   // bin x1 per call, for the serpentine check
  uint32_t resolves = 0, restores = 0, depth_restores = 0, workaround_draws = 0;
  bool ok = true;
};

struct Draw {
  uint32_t x0, y0, x1, y1;   // the area the rendering stream covers (exclusive end)
};

ModelRun run_batch(uint32_t chip_id, Setup& s, const Draw& draw, uint32_t gmem_bytes) {
  ModelRun run;
  A3xxGmemModel model(kMemoryBase, kMemoryBytes, gmem_bytes);
  uint32_t seed = 12345;
  for (uint8_t& b : model.memory) {
    seed = seed * 1103515245u + 12345u;
    b = static_cast<uint8_t>(seed >> 16);
  }
  run.before = model.memory;
  const GmemFramebuffer& fb = s.fb;
  const GmemPlan& plan = s.plan;
  model.on_ib = [&](A3xxGmemModel& m, uint32_t address, uint32_t) {
    if (address == kBinningIb) {
      ++run.binning_calls;
      if (m.reg(reg::kVscBinControl) != 1 || reg::kGrasScControl_RenderMode.take(m.reg(reg::kGrasScControl)) != 1 || m.render_mode() != 1 ||
          m.reg(reg::kRbLrzVscControl) != 2)
        m.errors.push_back("binning stream called outside the binning pass");
      return;
    }
    if (address != kRenderingIb) {
      m.errors.push_back("unknown IB");
      return;
    }
    ++run.bins_rendered;
    const uint32_t wx = m.window_x(), wy = m.window_y();
    run.order.push_back(wx);
    run.bins_seen.insert({wx, wy});
    if (m.render_mode() != 0 || reg::kGrasScControl_RenderMode.take(m.reg(reg::kGrasScControl)) != 0 || m.bin[0] != wx || m.bin[1] != wy ||
        m.reg(reg::kGrasScScreenScissorTl) != (wx | wy << 16))
      m.errors.push_back("rendering stream called with the wrong bin state");
    const uint32_t column = wx / plan.layout.bin_width, row = wy / plan.layout.bin_height;
    if (plan.binning) {
      const uint32_t pipe = plan.pipes.pipe_of(column, row);
      const uint32_t vs = m.reg(reg::kPcVstreamControl);
      if (reg::kPcVstreamControl_N.take(vs) != plan.pipes.index_in_pipe(column, row) ||
          reg::kPcVstreamControl_Size.take(vs) != plan.pipes.pipes[pipe].w * plan.pipes.pipes[pipe].h || m.bin_data.size() != 2 ||
          m.bin_data[0] != s.pipe_data[pipe] || m.bin_data[1] != s.batch.visibility.size_address + 4 * pipe)
        m.errors.push_back("visibility stream of the bin");
    } else if (m.reg(reg::kPcVstreamControl) != 0) {
      m.errors.push_back("PC_VSTREAM_CONTROL without binning");
    }
    const uint32_t br = m.reg(reg::kGrasScScreenScissorBr);
    const uint32_t bx2 = reg::kGrasScScreenScissorBr_X.take(br), by2 = reg::kGrasScScreenScissorBr_Y.take(br);
    // "Draw": fill every bound buffer's pixels of the draw area inside this bin.
    auto fill = [&](uint32_t gbase, uint32_t gpitch, uint32_t cpp, uint32_t id) {
      for (uint32_t y = wy; y <= by2; ++y)
        for (uint32_t x = wx; x <= bx2; ++x) {
          if (x < draw.x0 || x >= draw.x1 || y < draw.y0 || y >= draw.y1) continue;
          uint8_t* p = m.gmem_at(gbase + (y - wy) * gpitch + (x - wx) * cpp, cpp);
          if (!p) return;
          for (uint32_t k = 0; k < cpp; ++k) p[k] = pattern(x, y, id, k);
        }
    };
    for (uint32_t n = 0; n < fb.colour_count; ++n) {
      if (!fb.colour[n].bound()) continue;
      uint32_t b, p, c;
      m.mrt(n, &b, &p, &c);
      fill(b, p, c, n);
    }
    if (fb.depth.bound())
      fill(reg::kRbDepthInfo_DepthBase.take(m.reg(reg::kRbDepthInfo)) << 12, m.reg(reg::kRbDepthPitch) << 3, depth_gmem_cpp(fb.depth.format), 10);
    if (fb.stencil.bound()) fill(reg::kRbStencilInfo_StencilBase.take(m.reg(reg::kRbStencilInfo)) << 12, m.reg(reg::kRbStencilPitch) << 3, 1, 11);
  };
  Stream st;
  // The blit vertex buffer as the device fills it.
  uint8_t* v = model.at(s.shaders.vertices, kBlitVertexBytes);
  CHECK(v && fill_blit_vertices(ByteView(v, kBlitVertexBytes)));
  run.before = model.memory;
  emit_gmem_batch(st.out, chip_config(chip_id), s.batch);
  CHECK(st.out.ok());
  model.run(st.decode());
  for (const std::string& e : model.errors) printf("model: %s\n", e.c_str());
  run.ok = model.errors.empty() && st.out.ok();
  run.after = model.memory;
  run.resolves = model.resolves;
  run.restores = model.restores;
  run.depth_restores = model.depth_restores;
  run.workaround_draws = model.workaround_draws;
  return run;
}

// Every byte of `surface` as expected: the pattern inside the draw, the original contents elsewhere (when loaded or, outside the stored rows,
// always: row padding and everything a resolve must not touch).
bool surface_matches(const ModelRun& run, const GmemSurface& sf, uint32_t width, uint32_t height, uint32_t cpp, uint32_t id, const Draw& draw,
                     bool loaded) {
  uint32_t bad = 0;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t b = 0; b < sf.pitch; ++b) {
      const uint32_t at = sf.address - kMemoryBase + y * sf.pitch + b;
      const uint32_t x = b / cpp, k = b % cpp;
      const bool pixel = x < width;
      const bool inside = pixel && x >= draw.x0 && x < draw.x1 && y >= draw.y0 && y < draw.y1;
      if (inside) {
        bad += run.after[at] != pattern(x, y, id, k);
      } else if (!pixel || loaded) {
        bad += run.after[at] != run.before[at];
      }
    }
  }
  if (bad) printf("surface %u: %u bytes differ\n", id, bad);
  return bad == 0;
}

void test_model_colour_depth() {
  // Many bins of RGBA8 + Z24S8, nothing loaded, the whole framebuffer drawn.
  Arena a;
  a.next = kMemoryBase + (1u << 20);
  Setup s;
  s.fb.width = 200;
  s.fb.height = 120;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 200, 120, 4);
  s.fb.colour_count = 1;
  s.fb.depth = surface(a, Format::Z24UnormS8Uint, 200, 120, 4);
  s.finish(48 * 1024, false, a);
  CHECK(s.plan.layout.bins() > 4 && !s.plan.binning);
  const Draw full{0, 0, 200, 120};
  ModelRun r = run_batch(kA330, s, full, 48 * 1024);
  CHECK(r.ok && r.bins_rendered == s.plan.layout.bins() && r.bins_seen.size() == s.plan.layout.bins() && r.binning_calls == 0);
  CHECK(r.resolves == 2 * s.plan.layout.bins() && r.restores == 0);
  CHECK(surface_matches(r, s.fb.colour[0], 200, 120, 4, 0, full, false));
  CHECK(surface_matches(r, s.fb.depth, 200, 120, 4, 10, full, false));
  // Serpentine: the second row starts at the right.
  CHECK(r.order.size() > s.plan.layout.columns && r.order[s.plan.layout.columns] == (s.plan.layout.columns - 1) * s.plan.layout.bin_width);
  // Loaded, drawn only in part: the rest keeps the earlier contents.
  s.batch.ops.load_colour[0] = true;
  s.batch.ops.load_depth = true;
  const Draw part{50, 30, 150, 90};
  r = run_batch(kA330, s, part, 48 * 1024);
  CHECK(r.ok && r.restores == 2 * s.plan.layout.bins() && r.resolves == 2 * s.plan.layout.bins());
  CHECK(surface_matches(r, s.fb.colour[0], 200, 120, 4, 0, part, true));
  CHECK(surface_matches(r, s.fb.depth, 200, 120, 4, 10, part, true));
  // Not stored: memory untouched.
  s.batch.ops.store_depth = false;
  r = run_batch(kA330, s, part, 48 * 1024);
  CHECK(r.ok && r.resolves == s.plan.layout.bins());
  const Draw nothing{0, 0, 0, 0};
  CHECK(surface_matches(r, s.fb.depth, 200, 120, 4, 10, nothing, true));
}

void test_model_mrt_binning() {
  // Three targets of three sizes, Z32F with its S8 plane, everything loaded, a partial draw; with and without hardware binning.
  Arena a;
  a.next = kMemoryBase + (1u << 20);
  Setup s;
  s.fb.width = 256;
  s.fb.height = 256;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 256, 256, 4);
  s.fb.colour[1] = surface(a, Format::R8Unorm, 256, 256, 1);
  s.fb.colour[2] = surface(a, Format::R16g16b16a16Float, 256, 256, 8);
  s.fb.colour_count = 3;
  s.fb.depth = surface(a, Format::Z32FloatS8x24Uint, 256, 256, 4);
  s.fb.stencil = surface(a, Format::S8Uint, 256, 256, 1);
  s.finish(128 * 1024, true, a);
  CHECK(s.plan.binning && s.plan.layout.bins() > 2 && s.plan.mrt_count == 3);
  for (uint32_t n = 0; n < 3; ++n) s.batch.ops.load_colour[n] = true;
  s.batch.ops.load_depth = s.batch.ops.load_stencil = true;
  const Draw part{17, 40, 230, 201};
  CHECK(check_batch(chip_config(kA320), s.batch) == GmemError::None);
  const ModelRun with = run_batch(kA320, s, part, 128 * 1024);
  const uint32_t bins = s.plan.layout.bins();
  CHECK(with.ok && with.binning_calls == 1 && with.bins_rendered == bins && with.bins_seen.size() == bins);
  CHECK(with.restores == 4 * bins && with.depth_restores == bins && with.resolves == 5 * bins && with.workaround_draws == 2);
  const uint32_t cpp[3] = {4, 1, 8};
  for (uint32_t n = 0; n < 3; ++n) CHECK(surface_matches(with, s.fb.colour[n], 256, 256, cpp[n], n, part, true));
  CHECK(surface_matches(with, s.fb.depth, 256, 256, 4, 10, part, true));
  CHECK(surface_matches(with, s.fb.stencil, 256, 256, 1, 11, part, true));
  // The same batch without hardware binning gives the same memory.
  Setup nb = s;
  nb.finish(128 * 1024, false, a);
  for (uint32_t n = 0; n < 3; ++n) nb.batch.ops.load_colour[n] = true;
  nb.batch.ops.load_depth = nb.batch.ops.load_stencil = true;
  nb.shaders.vertices = s.shaders.vertices;
  nb.shaders.scratch = s.shaders.scratch;
  const ModelRun without = run_batch(kA320, nb, part, 128 * 1024);
  CHECK(without.ok && without.binning_calls == 0 && without.workaround_draws == 0);
  CHECK(with.after == without.after);
  // The query base is written at the start of every bin.
  s.batch.query_base = 0x40000000;
  Stream q;
  emit_gmem_batch(q.out, chip_config(kA330), s.batch);
  CHECK(q.out.ok() && q.decode().write_count(reg::kCpScratchReg4) == bins);
}

void test_model_depth_only() {
  // Z16 alone (no colour target), loaded, a few bins.
  Arena a;
  a.next = kMemoryBase + (1u << 20);
  Setup s;
  s.fb.width = 300;
  s.fb.height = 100;
  s.fb.depth = surface(a, Format::Z16Unorm, 300, 100, 2);
  s.finish(32 * 1024, true, a);
  s.batch.ops.load_depth = true;
  const Draw part{10, 10, 290, 50};
  const ModelRun r = run_batch(kA330, s, part, 32 * 1024);
  CHECK(r.ok && r.restores == s.plan.layout.bins() && r.resolves == s.plan.layout.bins());
  CHECK(surface_matches(r, s.fb.depth, 300, 100, 2, 10, part, true));
}

// --- bypass ---

void test_bypass() {
  Arena a;
  GmemFramebuffer fb;
  fb.width = 128;
  fb.height = 64;
  fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 128, 64, 4, 0);
  fb.colour[0].tiled = true;
  fb.colour[1] = surface(a, Format::R8g8Unorm, 128, 64, 2, 0);
  fb.colour_count = 2;
  const GmemStreams streams{0, 0, kRenderingIb, 32};
  CHECK(bypass_bin_width(fb).has_value() && bypass_bin_width(fb).value() == 128);
  CHECK(check_bypass(fb, streams) == GmemError::None);
  Stream st;
  emit_bypass_batch(st.out, fb, streams);
  CHECK(st.out.ok());
  const A3xxStream d = st.decode();
  CHECK(d.reg(reg::kRbFrameBufferDimension) == (128u | 64u << 14));
  CHECK(d.reg(reg::kRbMrtBufInfo.at(0)) == (8u | 1u << 6 | (512u >> 5) << 17 | 0u << 10));   // TILE_4X4, WZYX
  CHECK(d.reg(reg::kRbMrtBufInfo.at(1)) == (12u | 0u << 6 | (256u >> 5) << 17));
  CHECK(d.reg(reg::kRbMrtBufBase.at(0)) == (fb.colour[0].address >> 5) << 4 && d.reg(reg::kRbMrtBufBase.at(1)) == (fb.colour[1].address >> 5) << 4);
  CHECK(d.reg(reg::kRbWindowOffset) == 0 && d.reg(reg::kGrasScScreenScissorBr) == (127u | 63u << 16));
  CHECK(d.reg(reg::kRbModeControl) == (1u << 7 | 1u << 15 | 1u << 12) && d.reg(reg::kPcVstreamControl) == 0);
  CHECK(d.packets(pkt::kOpIndirectBufferPfd).size() == 1 && d.packets(pkt::kOpIndirectBufferPfd)[0][0] == kRenderingIb);
  // Refusals.
  GmemFramebuffer bad = fb;
  bad.depth = surface(a, Format::Z16Unorm, 128, 64, 2);
  CHECK(check_bypass(bad, streams) == GmemError::BadFramebuffer);
  bad = fb;
  bad.colour[0].pitch = 4 * 136;   // 136 pixels: not a multiple of 32 (544 bytes are)
  CHECK(check_bypass(bad, streams) == GmemError::BadFramebuffer && !bypass_bin_width(bad).has_value());
  bad = fb;
  bad.colour[0].pitch = 4 * 8192;   // above BIN_WIDTH's 8160
  CHECK(check_bypass(bad, streams) == GmemError::BadFramebuffer);
  CHECK(check_bypass(fb, GmemStreams()) == GmemError::BadArgument);
  Stream r;
  emit_bypass_batch(r.out, bad, streams);
  CHECK(!r.out.ok() && r.out.dwords() == 0);
}

// --- batch refusals ---

void test_batch_refusals() {
  Arena a;
  Setup s;
  s.fb.width = 512;
  s.fb.height = 512;
  s.fb.colour[0] = surface(a, Format::R8g8b8a8Unorm, 512, 512, 4);
  s.fb.colour_count = 1;
  s.fb.depth = surface(a, Format::Z32Float, 512, 512, 4);
  s.finish(256 * 1024, true, a);
  s.batch.ops.load_depth = true;
  const ChipConfig a320 = chip_config(kA320);
  CHECK(s.plan.binning && check_batch(a320, s.batch) == GmemError::None);
  CHECK(check_batch(ChipConfig(), s.batch) == GmemError::BadArgument);
  GmemBatch b = s.batch;
  b.plan = nullptr;
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  b = s.batch;
  b.streams.rendering = 0;
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  b = s.batch;
  b.streams.binning_dwords = 0;
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  b = s.batch;
  b.visibility.pipe_data = ArrayView<const uint32_t>();
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  b = s.batch;
  b.visibility.size_address = 2;
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  GmemShaders sh = s.shaders;
  sh.scratch = 0;   // A320 with binning needs the workaround's destination
  b = s.batch;
  b.shaders = &sh;
  CHECK(check_batch(a320, b) == GmemError::BadArgument && check_batch(chip_config(kA330), b) == GmemError::None);
  sh = s.shaders;
  sh.vertices = 6;
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  sh = s.shaders;
  sh.solid_fs = nullptr;
  CHECK(check_batch(a320, b) == GmemError::BadProgram);
  sh = s.shaders;
  sh.depth_fs = nullptr;   // the Z32F load needs the depth-writing shader
  CHECK(check_batch(a320, b) == GmemError::BadProgram);
  sh = s.shaders;
  ShaderInfo broken = *sh.blit_fs;
  broken.varyings[0].location = 4;   // below the reserved varying locations: does not link
  sh.blit_fs = &broken;
  b.ops.load_colour[0] = true;
  CHECK(check_batch(a320, b) == GmemError::BadProgram);
  // A plan made for another framebuffer (no GMEM place for the depth buffer).
  Setup other;
  other.fb = s.fb;
  other.fb.depth = GmemSurface();
  other.finish(256 * 1024, true, a);
  b = s.batch;
  b.plan = &other.plan;
  CHECK(check_batch(a320, b) == GmemError::BadArgument);
  Stream st;
  emit_gmem_batch(st.out, a320, b);
  CHECK(!st.out.ok() && st.out.dwords() == 0);
  // emit_bin refuses a bin outside the layout.
  Stream st2;
  emit_bin(st2.out, a320, s.batch, 0, s.plan.layout.rows);
  CHECK(!st2.out.ok() && st2.out.dwords() == 0);
  // fill_blit_vertices: the three positions, and a short view refused.
  uint8_t buffer[kBlitVertexBytes];
  CHECK(fill_blit_vertices(ByteView(buffer, sizeof buffer)) && !fill_blit_vertices(ByteView(buffer, sizeof buffer - 1)));
  float f[13];
  memcpy(f, buffer, sizeof f);
  CHECK(f[0] == -1.0f && f[1] == 1.0f && f[2] == 0.0f && f[3] == 1.0f && f[4] == -1.0f && f[6] == -1.0f && f[7] == -1.0f && f[9] == 0.0f);
}

}  // namespace

int main() {
  BlitShaders shaders;
  build_shaders(shaders);
  CHECK(shaders.ok);
  if (!shaders.ok) {
    printf("AdrenoA3xxGmemTest: blit shaders did not compile\n");
    return 1;
  }
  g_shaders = &shaders;
  test_plan();
  test_bin_registers();
  test_binning_pass();
  test_a320_workaround();
  test_resolve();
  test_restore();
  test_model_colour_depth();
  test_model_mrt_binning();
  test_model_depth_only();
  test_bypass();
  test_batch_refusals();
  if (g_failed) {
    printf("AdrenoA3xxGmemTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxGmemTest: all passed\n");
  return 0;
}
