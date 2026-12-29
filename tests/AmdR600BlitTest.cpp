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

// Blits, copies, clears, MSAA resolves and depth decompression of the R600/R700 unit (R600R700/AmdR600Blit, docs/Hardware/AMD/
// R600R700.md 11.15 and the rows of section 16 that belong to it). Every operation is built after the start-of-stream block on
// R600, RV610, RV670, RS780 and RV770 and the stream is run through the unit's own kernel checker (AmdR600Cs), which must accept
// every packet, register, relocation and the surfaces of each draw. Then the register values the draws ran with are compared with
// the document: the DB copy and decompress bits per family, the RV6x0 depth state and depth value, the R6xx MSAA depth rule, the
// EXPAND_SAMPLES and RESOLVE_BOX special ops with their masks and the R6xx scratch CMASK (0xCC) and FMASK, the HTILE fast clear,
// the CP_DMA split, the stream-out fill, the rectangle vertices (RECTLIST), the copy formats
// of compressed, float and SNORM data, the hardware-resolve conditions, the refusals and every out-of-memory point.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeAmdR600Alloc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600StateRegisters.hpp"

using namespace hardware::amd_r600;
using amd_r600_test::FakeAmdR600Alloc;
using hardware::amd_radeon::Family;
using Bs = AmdR600BlitStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kR600 = AmdR600Chip::for_tests(Family::R600, 0x9400);
const AmdR600Chip kRv610 = AmdR600Chip::for_tests(Family::RV610, 0x94C1);
const AmdR600Chip kRv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
const AmdR600Chip kRs780 = AmdR600Chip::for_tests(Family::RS780, 0x9610, true);
const AmdR600Chip kRv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
const AmdR600Chip* const kChips[] = {&kR600, &kRv610, &kRv670, &kRs780, &kRv770};
const AmdR600Tiling kTiling{4, 2, 256};

enum : uint32_t { kShaders = 31, kUpload = 32, kSurfA = 33, kSurfB = 34, kMetaA = 35, kMetaB = 36, kBufA = 37, kBufB = 38 };

uint32_t F(float v) { return __builtin_bit_cast(uint32_t, v); }

AmdR600FormatId id(const char* name) {
  AmdR600FormatId out = 0;
  if (!find_format(name, &out)) printf("no format %s\n", name);
  return out;
}

// A model of one stream: every register value set, in order, and the draws with the register values in force at each.
struct Model {
  struct Reg {
    uint32_t reg, value;
  };
  Reg regs[4096];
  uint32_t count = 0;
  uint32_t opcodes[256] = {};
  uint32_t events[64] = {};
  // At each draw: DB_RENDER_CONTROL, DB_RENDER_OVERRIDE, CB_COLOR_CONTROL, CB_TARGET_MASK, PA_SC_AA_MASK, VGT_PRIMITIVE_TYPE.
  struct Draw {
    uint32_t db_control, db_override, cb_control, target_mask, aa_mask, primitive, count, cp_dma_before;
    bool predicated;
  };
  Draw draws[256];
  uint32_t draw_count = 0;
  uint32_t cp_dma_bytes[64] = {};
  uint32_t cp_dma_count = 0;

  bool get(uint32_t r, uint32_t* v) const {
    for (uint32_t i = count; i-- > 0;) {
      if (regs[i].reg == r) {
        *v = regs[i].value;
        return true;
      }
    }
    return false;
  }
  uint32_t at(uint32_t r) const {
    uint32_t v = 0xDEADBEEF;
    (void)get(r, &v);
    return v;
  }
  // How many times register `r` was given value `v`.
  uint32_t times(uint32_t r, uint32_t v) const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) n += regs[i].reg == r && regs[i].value == v;
    return n;
  }
};

void read_model(ArrayView<const uint32_t> w, Model* m) {
  for (uint64_t i = 0; i < w.size();) {
    const uint32_t h = w[i];
    if ((h >> 30) != 3) {
      ++i;
      continue;
    }
    const uint32_t count = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0xFF;
    ++m->opcodes[op];
    if ((op == 0x68 || op == 0x69) && i + 1 + count <= w.size()) {
      const uint32_t base = op == 0x68 ? 0x8000 : 0x28000;
      for (uint32_t k = 1; k < count && m->count < 4096; ++k) m->regs[m->count++] = {base + (w[i + 1] + k - 1) * 4, w[i + 1 + k]};
    }
    if (op == 0x46 && i + 1 < w.size()) ++m->events[w[i + 1] & 0x3F];
    if (op == 0x41 && i + 5 < w.size() && m->cp_dma_count < 64) m->cp_dma_bytes[m->cp_dma_count++] = w[i + 5] & 0x1FFFFF;
    if ((op == 0x2D || op == 0x2B || op == 0x2E) && m->draw_count < 256) {
      Model::Draw& d = m->draws[m->draw_count++];
      d.db_control = m->at(st::kDbRenderControl);
      d.db_override = m->at(st::kDbRenderOverride);
      d.cb_control = m->at(st::kCbColorControl);
      d.target_mask = m->at(st::kCbTargetMask);
      d.aa_mask = m->at(st::kPaScAaMask);
      d.primitive = m->at(st::kVgtPrimitiveType);
      d.count = op == 0x2D && i + 1 < w.size() ? w[i + 1] : 0;
      d.cp_dma_before = m->cp_dma_count;
      d.predicated = (h & 1) != 0;
    }
    i += 1 + count;
  }
}

// Runs the checker over a copy of the stream with every handle mapped to its own 4 MiB buffer.
AmdR600CsResult check(const AmdR600Chip& chip, const AmdR600CommandStream& s, FakeAmdR600Alloc& alloc) {
  List<uint32_t> ib(alloc);
  CHECK(ib.append(s.words()));
  AmdR600CsRelocation relocs[32];
  const uint64_t n = s.relocations().size();
  CHECK(n <= 32);
  for (uint64_t i = 0; i < n && i < 32; ++i) relocs[i] = {0x10000000ull * (i + 1), 4u << 20, 0};
  AmdR600CsOptions options;
  options.keep_tiling = true;
  return check_cs_stream(chip, kTiling, ib.view(), ArrayView<const AmdR600CsRelocation>(relocs, n < 32 ? n : 32), options);
}

// A surface of `format` with its layout, on handle `handle`.
struct Surface {
  AmdR600SurfaceLayout layout;
  AmdR600BlitSurface s;
};
bool make_surface(Surface* out, uint32_t handle, const char* format, uint32_t w, uint32_t h, uint32_t layers = 1, uint32_t levels = 1,
                  uint32_t samples = 1, AmdR600ArrayMode mode = AmdR600ArrayMode::Tiled1DThin, bool depth = false,
                  AmdR600SurfaceKind kind = AmdR600SurfaceKind::Plain2D, AmdR600Block block = AmdR600Block{1, 1, 4}) {
  AmdR600SurfaceDesc d;
  d.mode = mode;
  d.kind = layers > 1 && kind == AmdR600SurfaceKind::Plain2D ? AmdR600SurfaceKind::Array : kind;
  d.block = block;
  d.width = w;
  d.height = h;
  d.depth = layers;
  d.levels = levels;
  d.samples = samples;
  if (surface_layout(d, kTiling, &out->layout) != AmdR600SurfaceStatus::Ok) return false;
  out->s = AmdR600BlitSurface{};
  out->s.buffer = {handle, 0};
  out->s.format = id(format);
  out->s.block = block;
  out->s.mode = mode;
  out->s.kind = d.kind;
  out->s.samples = samples;
  out->s.depth_buffer = depth;
  out->s.layout = &out->layout;
  return true;
}

void add_msaa_metadata(Surface* surface, uint32_t handle) {
  AmdR600Cmask cmask;
  AmdR600Fmask fmask;
  const AmdR600Level& l = surface->layout.levels[0];
  CHECK(cmask_layout(l.width, l.height, l.depth, kTiling, &cmask));
  CHECK(fmask_layout(l.width, l.height, l.depth, surface->s.samples, kTiling, &fmask));
  surface->s.cmask = surface->s.fmask = true;
  surface->s.cmask_at = {handle, 0};
  surface->s.fmask_at = {handle, 1u << 20};
  surface->s.cmask_block_max = cmask.block_max;
  surface->s.fmask_tile_max = fmask.tile_max;
}

// The shaders and an upload arena for one chip.
struct Rig {
  FakeAmdR600Alloc& alloc;
  const AmdR600Chip& chip;
  List<uint32_t> image;
  AmdR600BlitShaders shaders;
  uint32_t arena_words[1 << 16];
  AmdR600UploadArena arena;
  Rig(FakeAmdR600Alloc& a, const AmdR600Chip& c) : alloc(a), chip(c), image(a) {
    CHECK(build_blit_shaders(chip, alloc, image, &shaders) == AmdR600AsmStatus::Ok);
    shaders.place(kShaders, 0);
    memset(arena_words, 0, sizeof(arena_words));
    arena.base = {kUpload, 0};
    arena.cpu = ArrayView<uint32_t>(arena_words, sizeof(arena_words) / 4);
  }
};

// Starts a stream as user space would, runs `op`, ends it and checks it with the kernel checker.
template <typename Op>
bool run_checked(const AmdR600Chip& chip, FakeAmdR600Alloc& alloc, Model* m, Op op) {
  AmdR600CommandStream s(chip, alloc);
  s.start_of_stream();
  s.gpr_split();
  const Bs status = op(s);
  if (status != Bs::Ok) {
    printf("family %u: blit status %s, stream %s\n", static_cast<unsigned>(chip.family()), blit_status_name(status),
           cmd_status_name(s.status()));
    return false;
  }
  s.end_of_stream();
  if (s.status() != AmdR600CmdStatus::Ok) return false;
  const AmdR600CsResult r = check(chip, s, alloc);
  if (r.status != AmdR600CsStatus::Ok) {
    printf("family %u: checker: %s at word %u reg 0x%X\n", static_cast<unsigned>(chip.family()), cs_status_name(r.status), r.word, r.reg);
    return false;
  }
  if (m) read_model(s.words(), m);
  return true;
}

bool rv6x0(const AmdR600Chip& c) {
  return c.is(Family::RV610) || c.is(Family::RV630) || c.is(Family::RV620) || c.is(Family::RV635);
}

// --- Shaders ---------------------------------------------------------------------------------------------------------------------
void test_shaders() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      List<uint32_t> image(alloc);
      AmdR600BlitShaders shaders;
      CHECK(build_blit_shaders(*chip, alloc, image, &shaders) == AmdR600AsmStatus::Ok);
      const AmdR600BlitProgram* all[] = {&shaders.rect_fetch, &shaders.rect_vertex, &shaders.copy,          &shaders.copy_msaa,
                                         &shaders.copy_depth, &shaders.pass,        &shaders.empty,         &shaders.clear[0],
                                         &shaders.clear[7],   &shaders.fill_fetch[0], &shaders.fill_vertex[3]};
      uint64_t last = 0;
      bool first = true;
      for (const AmdR600BlitProgram* p : all) {
        CHECK(p->where.offset % 256 == 0 && p->info.words > 0);
        CHECK(p->where.offset / 4 + p->info.words <= image.count());
        CHECK(first || p->where.offset > last || p == &shaders.fill_fetch[0] || p == &shaders.clear[0]);
        last = p->where.offset;
        first = false;
      }
      CHECK(shaders.clear[3].info.pixel_exports == 4 && shaders.clear[7].info.pixel_exports == 8);
      CHECK(shaders.copy_depth.info.exports_depth && !shaders.copy.info.exports_depth);
      const uint64_t pass_at = shaders.pass.where.offset;
      shaders.place(7, 0x1000);
      CHECK(shaders.pass.where.handle == 7 && shaders.pass.where.offset == pass_at + 0x1000);
    }
    CHECK(alloc.live() == 0);
    // Every allocation failure fails cleanly with nothing leaked and an empty result.
    for (int64_t n = 0; n < 4000; ++n) {
      FakeAmdR600Alloc fa;
      AmdR600AsmStatus st;
      {
        List<uint32_t> image(fa);
        AmdR600BlitShaders shaders;
        fa.fail_after(n);
        st = build_blit_shaders(*chip, fa, image, &shaders);
        if (st != AmdR600AsmStatus::Ok) CHECK(image.count() == 0 && shaders.pass.info.words == 0);
      }
      CHECK(fa.live() == 0);
      if (fa.failures() == 0) {
        CHECK(st == AmdR600AsmStatus::Ok);
        break;
      }
    }
  }
}

// --- Upload arena ----------------------------------------------------------------------------------------------------------------
void test_upload_arena() {
  uint32_t words[64] = {};
  AmdR600UploadArena a;
  a.base = {5, 0x100};
  a.cpu = ArrayView<uint32_t>(words, 64);
  AmdR600BufferRef where;
  ArrayView<uint32_t> view;
  CHECK(a.take(12, 4, &where, &view) && where.handle == 5 && where.offset == 0x100 && view.size() == 3);
  CHECK(a.take(16, 16, &where, &view) && where.offset == 0x110 && view.size() == 4);
  view[0] = 0x1234;
  CHECK(words[4] == 0x1234);
  CHECK(a.take(4, 256, &where, &view) == false);   // 0x200 is past the 256-byte window
  CHECK(!a.take(0, 4, &where, &view) && !a.take(6, 4, &where, &view) && !a.take(4, 3, &where, &view) && !a.take(4, 2, &where, &view));
  CHECK(a.take(4 * 56, 4, &where, &view) && where.offset == 0x120);
  CHECK(!a.take(4, 4, &where, &view));             // full
  a.reset();
  CHECK(a.take(256, 4, &where, &view) && where.offset == 0x100);
  // An offset near the top of the address space never wraps.
  AmdR600UploadArena b;
  b.base = {5, ~uint64_t{0} - 7};
  b.cpu = ArrayView<uint32_t>(words, 64);
  CHECK(b.take(4, 4, &where, &view) && where.offset == ~uint64_t{0} - 7);
  CHECK(!b.take(4, 64, &where, &view));   // rounding up to 64 would wrap
  b.base.offset = ~uint64_t{0} - 11;
  CHECK(!b.take(4, 64, &where, &view));
}

// --- Decisions -------------------------------------------------------------------------------------------------------------------
void test_decisions() {
  CHECK(depth_samplable_in_place(id("Z16_UNORM"), 1));
  CHECK(depth_samplable_in_place(id("Z32_FLOAT"), 1));
  CHECK(!depth_samplable_in_place(id("Z16_UNORM"), 4));
  CHECK(!depth_samplable_in_place(id("Z24_UNORM_S8_UINT"), 1));
  CHECK(!depth_samplable_in_place(id("Z24X8_UNORM"), 1));
  CHECK(!depth_samplable_in_place(id("Z32_FLOAT_S8X24_UINT"), 1));
  CHECK(!depth_samplable_in_place(id("R8G8B8A8_UNORM"), 1));

  AmdR600CopyFormat c;
  CHECK(copy_format(id("DXT1_RGBA"), kBlockBc1Bc4, &c) && c.format == id("R16G16B16A16_UINT") && c.divide_x == 4 && c.divide_y == 4);
  CHECK(copy_format(id("RGTC1_UNORM"), kBlockBc1Bc4, &c) && c.format == id("R16G16B16A16_UINT"));
  CHECK(copy_format(id("DXT3_RGBA"), kBlockBc2Bc3Bc5, &c) && c.format == id("R32G32B32A32_UINT") && c.divide_x == 4);
  CHECK(copy_format(id("DXT5_SRGBA"), kBlockBc2Bc3Bc5, &c) && c.format == id("R32G32B32A32_UINT"));
  CHECK(copy_format(id("RGTC2_SNORM"), kBlockBc2Bc3Bc5, &c) && c.format == id("R32G32B32A32_UINT"));
  // Float and SNORM data by element size.
  CHECK(copy_format(id("R32_FLOAT"), AmdR600Block{}, &c) && c.format == id("R8G8B8A8_UNORM") && c.divide_x == 1);
  CHECK(copy_format(id("R8G8B8A8_SNORM"), AmdR600Block{}, &c) && c.format == id("R8G8B8A8_UNORM"));
  CHECK(copy_format(id("R32G32B32A32_FLOAT"), AmdR600Block{1, 1, 16}, &c) && c.format == id("R32G32B32A32_UINT"));
  // Depth/stencil data, copied as its element size.
  CHECK(copy_format(id("Z24_UNORM_S8_UINT"), AmdR600Block{}, &c) && c.format == id("R8G8B8A8_UNORM"));
  // Ordinary formats copy as themselves.
  CHECK(copy_format(id("R8G8B8A8_UNORM"), AmdR600Block{}, &c) && c.format == id("R8G8B8A8_UNORM"));
  CHECK(copy_format(id("R8G8B8A8_UINT"), AmdR600Block{}, &c) && c.format == id("R8G8B8A8_UINT"));
  // 4:2:2 subsampled: R8G8B8A8 UINT at half width.
  CHECK(copy_format(id("R8G8B8A8_UNORM"), kBlockSubsampled, &c) && c.format == id("R8G8B8A8_UINT") && c.divide_x == 2 && c.divide_y == 1);
  // 12-byte elements have no colour format: a CPU copy.
  CHECK(!copy_format(id("R32G32B32_UINT"), AmdR600Block{1, 1, 12}, &c));
  CHECK(!copy_format(kFormatCount, AmdR600Block{}, &c));

  // Every resolve condition of 11.15.
  Surface src, dst, dst_linear, dst_small, layered;
  CHECK(make_surface(&src, kSurfA, "R8G8B8A8_UNORM", 64, 64, 1, 1, 4));
  CHECK(make_surface(&dst, kSurfB, "R8G8B8A8_UNORM", 64, 64));
  CHECK(make_surface(&dst_linear, kSurfB, "R8G8B8A8_UNORM", 64, 64, 1, 1, 1, AmdR600ArrayMode::LinearAligned));
  CHECK(make_surface(&dst_small, kSurfB, "R8G8B8A8_UNORM", 32, 64));
  CHECK(make_surface(&layered, kSurfA, "R8G8B8A8_UNORM", 64, 64, 2, 1, 4));
  AmdR600ResolveRequest q;
  q.src = &src.s;
  q.dst = &dst.s;
  q.src_box = q.dst_box = AmdR600Box{0, 0, 0, 64, 64, 1};
  CHECK(resolve_in_hardware(q));
  AmdR600ResolveRequest r = q;
  r.dst = &dst_linear.s;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.dst = &dst_small.s;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.src = &layered.s;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.dst_box.w = 32;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.src_box.x = 1;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.scissor = true;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.swizzle = true;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.colour_mask = 0x7;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.formats_compatible = false;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.dst_pending_fast_clear = true;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.dst = &src.s;   // MSAA destination
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.src = &dst.s;   // single-sample source
  CHECK(!resolve_in_hardware(r));
  Surface int_src;
  CHECK(make_surface(&int_src, kSurfA, "R8G8B8A8_UINT", 64, 64, 1, 1, 4));
  r = q;
  r.src = &int_src.s;
  CHECK(!resolve_in_hardware(r));   // integer formats
  r = q;
  r.src_level = 1;
  CHECK(!resolve_in_hardware(r));
  r = q;
  r.src = nullptr;
  CHECK(!resolve_in_hardware(r));
}

// --- Depth decompression ---------------------------------------------------------------------------------------------------------
void test_flush_depth_in_place() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      Surface z;
      CHECK(make_surface(&z, kSurfA, "Z16_UNORM", 64, 64, 2, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      z.s.htile = true;
      z.s.htile_at = {kMetaA, 0};
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      Model m;
      AmdR600DepthFlushResult result;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) {
        return blitter.flush_depth(s, rig.arena, z.s, nullptr, 0, 0, 1, false, &result);
      }));
      CHECK(result.in_place && !result.marked_clean);
      CHECK(m.draw_count == 2);   // one per layer
      for (uint32_t i = 0; i < m.draw_count; ++i) {
        const Model::Draw& d = m.draws[i];
        CHECK(st::kDbRenderControl_DepthCompressDisable.take(d.db_control) == 1);
        CHECK(st::kDbRenderControl_DepthCopyEnable.take(d.db_control) == 0);
        CHECK(st::kDbRenderOverride_NoopCullDisable.take(d.db_override) == 1);
        CHECK(d.primitive == kPrimRectList && d.count == 3 && !d.predicated);
        CHECK(d.target_mask == 0);
      }
      // Restored afterwards.
      CHECK(st::kDbRenderControl_DepthCompressDisable.take(m.at(st::kDbRenderControl)) == 0);
      // The vertices: (0, 0), (0, 64), (64, 0) at depth 1.0.
      CHECK(rig.arena_words[0] == F(0) && rig.arena_words[1] == F(0) && rig.arena_words[2] == F(1.0f) && rig.arena_words[3] == F(1.0f));
      CHECK(rig.arena_words[8] == F(0) && rig.arena_words[9] == F(64));
      CHECK(rig.arena_words[16] == F(64) && rig.arena_words[17] == F(0));
      // The RV6x0 depth state of section 16: LEQUAL, stencil ALWAYS, z-fail INCR, write mask 0xFF; all off elsewhere.
      const uint32_t dc = m.at(st::kDbDepthControl);
      if (rv6x0(*chip)) {
        CHECK((dc & 2) != 0 && ((dc >> 4) & 7) == 3 && (dc & 1) != 0 && ((dc >> 8) & 7) == 7 && ((dc >> 17) & 7) == 3);
      } else {
        CHECK((dc & 7) == 0);
      }
      // The stencil aspect of a 16-bit buffer is refused.
      AmdR600CommandStream s(*chip, alloc);
      CHECK(blitter.flush_depth(s, rig.arena, z.s, nullptr, 0, 0, 1, true, &result) == Bs::BadArgument);
      CHECK(blitter.flush_depth(s, rig.arena, z.s, nullptr, 0, 0, 2, false, &result) == Bs::BadArgument);   // layer 2 of 2
      CHECK(blitter.flush_depth(s, rig.arena, z.s, nullptr, 1, 0, 0, false, &result) == Bs::BadArgument);   // no level 1
      CHECK(s.words().size() == 0);
    }
    CHECK(alloc.live() == 0);
  }
}

void test_flush_depth_copy() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      Surface z, flushed;
      CHECK(make_surface(&z, kSurfA, "Z24_UNORM_S8_UINT", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      CHECK(make_surface(&flushed, kSurfB, "Z24_UNORM_S8_UINT", 64, 64));
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      Model m;
      AmdR600DepthFlushResult result;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) {
        return blitter.flush_depth(s, rig.arena, z.s, &flushed.s, 0, 0, 0, false, &result);
      }));
      CHECK(!result.in_place && !result.marked_clean && m.draw_count == 1);
      const Model::Draw& d = m.draws[0];
      CHECK(st::kDbRenderControl_DepthCopyEnable.take(d.db_control) == 1);
      CHECK(st::kDbRenderControl_StencilCopyEnable.take(d.db_control) == 1);
      CHECK(st::kDbRenderControl_CopyCentroid.take(d.db_control) == 1);
      CHECK(st::kDbRenderControl_CopySample.take(d.db_control) == 0);
      CHECK(st::kDbRenderOverride_NoopCullDisable.take(d.db_override) == (chip->r7xx() ? 0u : 1u));
      if (rv6x0(*chip)) CHECK(st::kDbRenderOverride_ForceHizEnable.take(d.db_override) == 2);   // FORCE_DISABLE
      CHECK((d.aa_mask & 0xFF) == 1);
      CHECK((d.target_mask & 0xF) == 0xF);
      // Depth value 0.0 on RV610, RV630, RV620, RV635 and 1.0 elsewhere.
      CHECK(rig.arena_words[2] == (rv6x0(*chip) ? F(0) : F(1.0f)));
      // The copy bits are clear afterwards.
      CHECK((m.at(st::kDbRenderControl) & 0xF) == 0);
      // The flushed texture must match.
      Surface wrong;
      CHECK(make_surface(&wrong, kSurfB, "Z24_UNORM_S8_UINT", 32, 64));
      AmdR600CommandStream s(*chip, alloc);
      CHECK(blitter.flush_depth(s, rig.arena, z.s, &wrong.s, 0, 0, 0, false, &result) == Bs::BadArgument);
      CHECK(blitter.flush_depth(s, rig.arena, z.s, nullptr, 0, 0, 0, false, &result) == Bs::BadArgument);
      CHECK(blitter.flush_depth(s, rig.arena, flushed.s, &flushed.s, 0, 0, 0, false, &result) == Bs::BadArgument);   // not a DB surface
    }
    CHECK(alloc.live() == 0);
  }
  // MSAA depth: R6xx marks it clean without a draw; R7xx copies every sample with mask 1 << sample.
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      Surface z, flushed;
      CHECK(make_surface(&z, kSurfA, "Z24_UNORM_S8_UINT", 32, 32, 1, 1, 4, AmdR600ArrayMode::Tiled2DThin, true));
      CHECK(make_surface(&flushed, kSurfB, "Z24_UNORM_S8_UINT", 32, 32, 1, 1, 4, AmdR600ArrayMode::Tiled2DThin));
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      AmdR600DepthFlushResult result;
      if (!chip->r7xx()) {
        AmdR600CommandStream s(*chip, alloc);
        CHECK(blitter.flush_depth(s, rig.arena, z.s, &flushed.s, 0, 0, 0, false, &result) == Bs::Ok);
        CHECK(result.marked_clean && s.words().size() == 0);
        continue;
      }
      Model m;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) {
        return blitter.flush_depth(s, rig.arena, z.s, &flushed.s, 0, 0, 0, false, &result);
      }));
      CHECK(!result.marked_clean && m.draw_count == 4);
      for (uint32_t i = 0; i < m.draw_count && i < 4; ++i) {
        CHECK(st::kDbRenderControl_CopySample.take(m.draws[i].db_control) == i);
        CHECK((m.draws[i].aa_mask & 0xFF) == (1u << i));
      }
    }
    CHECK(alloc.live() == 0);
  }
}

// --- MSAA colour decompression ---------------------------------------------------------------------------------------------------
void test_expand_colour() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      Surface c;
      CHECK(make_surface(&c, kSurfA, "R8G8B8A8_UNORM", 64, 64, 1, 1, 4, AmdR600ArrayMode::Tiled2DThin));
      add_msaa_metadata(&c, kMetaA);
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      Model m;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) { return blitter.expand_colour(s, rig.arena, c.s, 0, 0, 0); }));
      CHECK(m.draw_count == 1);
      CHECK(st::kCbColorControl_SpecialOp.take(m.draws[0].cb_control) == st::kCbColorControl_SpecialExpandSamples);
      CHECK(m.draws[0].target_mask == 0xF && (m.draws[0].aa_mask & 0xF) == 0xF);
      CHECK(st::kCbColorControl_SpecialOp.take(m.at(st::kCbColorControl)) != st::kCbColorControl_SpecialExpandSamples ||
            m.times(st::kCbColorControl, m.at(st::kCbColorControl)) == 0);
      // Single-sample, without metadata, or past level 0: refused.
      Surface plain;
      CHECK(make_surface(&plain, kSurfA, "R8G8B8A8_UNORM", 64, 64));
      AmdR600CommandStream s(*chip, alloc);
      CHECK(blitter.expand_colour(s, rig.arena, plain.s, 0, 0, 0) == Bs::BadArgument);
      Surface bare = c;
      bare.s.layout = &bare.layout;
      bare.s.fmask = false;
      CHECK(blitter.expand_colour(s, rig.arena, bare.s, 0, 0, 0) == Bs::BadArgument);
      CHECK(blitter.expand_colour(s, rig.arena, c.s, 0, 0, 1) == Bs::BadArgument);
    }
    CHECK(alloc.live() == 0);
  }
}

// --- Clears ----------------------------------------------------------------------------------------------------------------------
void test_clears() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      Surface c0, c1, z;
      CHECK(make_surface(&c0, kSurfA, "R8G8B8A8_UNORM", 64, 64));
      CHECK(make_surface(&c1, kSurfB, "R32_FLOAT", 64, 64));
      CHECK(make_surface(&z, kBufA, "Z24_UNORM_S8_UINT", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      z.s.htile = true;
      z.s.htile_at = {kMetaA, 0};
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      AmdR600ClearRequest q;
      q.colour[0] = &c0.s;
      q.colour[1] = &c1.s;
      q.clear_colour = 0x3;
      q.colour_value[0] = F(0.25f);
      q.colour_value[1] = F(0.5f);
      q.colour_value[2] = F(0.75f);
      q.colour_value[3] = F(1.0f);
      q.depth = &z.s;
      q.clear_depth = true;
      q.clear_stencil = true;
      q.depth_value = F(0.5f);
      q.stencil_value = 0x5A;
      Model m;
      AmdR600ClearResult result;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) { return blitter.clear(s, rig.arena, q, &result); }));
      CHECK(result.depth_fast_cleared && result.no_expansion == 0x3);
      CHECK(m.draw_count == 1);
      CHECK(st::kDbRenderControl_DepthClearEnable.take(m.draws[0].db_control) == 1);
      CHECK(m.times(st::kDbDepthClear, F(0.5f)) >= 1);
      CHECK(st::kDbRenderControl_DepthClearEnable.take(m.at(st::kDbRenderControl)) == 0);   // cleared again
      CHECK(m.draws[0].target_mask == 0xFF);
      // The clear colour is in the constant buffer (16 bytes at the 256-byte aligned start of the arena), the vertices at depth 0.5
      // after it.
      CHECK(rig.arena_words[0] == F(0.25f) && rig.arena_words[3] == F(1.0f));
      CHECK(rig.arena_words[4 + 2] == F(0.5f));
      // The stencil reference and the depth state: test ALWAYS, writes on, stencil REPLACE.
      const uint32_t dc = m.at(st::kDbDepthControl);
      CHECK((dc & 7) == 7 && ((dc >> 4) & 7) == 7);

      // A partial clear does not use the fast clear; colour only with conditional rendering.
      AmdR600ClearRequest p = q;
      p.box = AmdR600Box{8, 8, 0, 16, 16, 1};
      p.predicated = true;
      Model m2;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &m2, [&](AmdR600CommandStream& s) { return blitter.clear(s, rig.arena, p, &result); }));
      CHECK(!result.depth_fast_cleared && m2.draw_count == 1 && m2.draws[0].predicated);
      CHECK(st::kDbRenderControl_DepthClearEnable.take(m2.draws[0].db_control) == 0);
      CHECK(rig.arena_words[4] == F(8) && rig.arena_words[4 + 9] == F(24) && rig.arena_words[4 + 16] == F(24));

      // A layered clear draws once per layer; MSAA colour with FMASK still needs expansion.
      Surface arr, msaa;
      CHECK(make_surface(&arr, kSurfA, "R8G8B8A8_UNORM", 32, 32, 3));
      CHECK(make_surface(&msaa, kSurfB, "R8G8B8A8_UNORM", 32, 32, 1, 1, 4, AmdR600ArrayMode::Tiled2DThin));
      add_msaa_metadata(&msaa, kMetaB);
      AmdR600ClearRequest l;
      l.colour[0] = &arr.s;
      l.clear_colour = 1;
      l.last_layer = 2;
      Model m3;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &m3, [&](AmdR600CommandStream& s) { return blitter.clear(s, rig.arena, l, &result); }));
      CHECK(m3.draw_count == 3 && result.no_expansion == 1);
      AmdR600ClearRequest e;
      e.colour[0] = &msaa.s;
      e.clear_colour = 1;
      Model m4;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &m4, [&](AmdR600CommandStream& s) { return blitter.clear(s, rig.arena, e, &result); }));
      CHECK(result.no_expansion == 0 && (m4.draws[0].aa_mask & 0xF) == 0xF);

      // Refusals append nothing.
      AmdR600CommandStream s(*chip, alloc);
      AmdR600ClearRequest bad = q;
      bad.colour[2] = nullptr;
      bad.clear_colour = 0x4;   // a target that is not bound
      CHECK(blitter.clear(s, rig.arena, bad, &result) == Bs::BadArgument);
      bad = q;
      bad.depth = nullptr;
      CHECK(blitter.clear(s, rig.arena, bad, &result) == Bs::BadArgument);
      Surface z16;
      CHECK(make_surface(&z16, kBufA, "Z16_UNORM", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      bad = q;
      bad.depth = &z16.s;
      CHECK(blitter.clear(s, rig.arena, bad, &result) == Bs::BadArgument);   // stencil of a buffer without one
      bad = q;
      bad.colour[1] = &msaa.s;   // sample counts disagree
      CHECK(blitter.clear(s, rig.arena, bad, &result) == Bs::BadArgument);
      bad = q;
      bad.last_layer = 1;
      CHECK(blitter.clear(s, rig.arena, bad, &result) == Bs::BadArgument);
      AmdR600ClearRequest none;
      CHECK(blitter.clear(s, rig.arena, none, &result) == Bs::BadArgument);
      CHECK(s.words().size() == 0);
      // An arena without room.
      AmdR600UploadArena tiny;
      uint32_t w[4];
      tiny.base = {kUpload, 0};
      tiny.cpu = ArrayView<uint32_t>(w, 4);
      AmdR600CommandStream t(*chip, alloc);
      CHECK(blitter.clear(t, tiny, q, &result) == Bs::UploadFull);
    }
    CHECK(alloc.live() == 0);
  }
}

// --- Buffers ---------------------------------------------------------------------------------------------------------------------
void test_buffers() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      Model m;
      // 3 MiB + 12 bytes: two packets of (1 << 21) - 8 and the rest, then WAIT_UNTIL WAIT_CP_DMA_IDLE.
      const uint64_t bytes = (3u << 20) + 12;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) {
        return blitter.copy_buffer(s, {kBufA, 0}, {kBufB, 0}, bytes);
      }));
      CHECK(m.cp_dma_count == 2);
      CHECK(m.cp_dma_bytes[0] == (1u << 21) - 8 && m.cp_dma_bytes[1] == bytes - ((1u << 21) - 8));
      CHECK(r6::kWaitUntil_WaitCpDmaIdleBit.take(m.at(st::kWaitUntil)) == 1);
      AmdR600CommandStream s(*chip, alloc);
      CHECK(blitter.copy_buffer(s, {kBufA, 0}, {kBufB, 0}, 0) == Bs::Ok && s.words().size() == 0);
      CHECK(blitter.copy_buffer(s, {kBufA, (uint64_t{1} << 40) - 4}, {kBufB, 0}, 8) == Bs::BadArgument);

      // Fill: 1, 2 and 4 components in one stream-out draw of size / element points; 3 in three passes.
      for (uint32_t comps = 1; comps <= 4; ++comps) {
        Model f;
        const uint32_t value[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
        rig.arena.reset();
        CHECK(run_checked(*chip, alloc, &f, [&](AmdR600CommandStream& t) {
          return blitter.clear_buffer(t, rig.arena, {kBufA, 0x104}, 4096 * 4 * comps, value, comps);
        }));
        CHECK(f.draw_count == (comps == 3 ? 3u : 1u));
        CHECK(f.draws[0].primitive == kPrimPointList && f.draws[0].count == 4096);
        CHECK(rig.arena_words[0] == 0x11111111 && rig.arena_words[comps - 1] == value[comps - 1]);
        // 0x104 is dword 1 of the 256-byte aligned base: the size register holds offset + size in dwords, the stride the element.
        // (streamout_end sets the size to 0 again, so the values are looked for in the stream).
        if (comps != 3) CHECK(f.times(st::kVgtStrmoutBufferSize_0, 1 + 4096 * comps) == 1);
        CHECK(f.times(st::kVgtStrmoutBufferSize_0 + 4, comps) == (comps == 3 ? 3u : 1u));
        if (comps == 3) CHECK(f.times(st::kVgtStrmoutBufferSize_0, 1 + 4096 * 3) == 3);   // three passes, each ending at the end
      }
      const uint32_t v[4] = {1, 2, 3, 4};
      CHECK(blitter.clear_buffer(s, rig.arena, {kBufA, 2}, 64, v, 1) == Bs::Unsupported);   // misaligned: the CPU writes it
      CHECK(blitter.clear_buffer(s, rig.arena, {kBufA, 0}, 12, v, 2) == Bs::Unsupported);
      CHECK(blitter.clear_buffer(s, rig.arena, {kBufA, 0}, 16, v, 0) == Bs::BadArgument);
      CHECK(blitter.clear_buffer(s, rig.arena, {kBufA, 0}, 16, v, 5) == Bs::BadArgument);
      CHECK(blitter.clear_buffer(s, rig.arena, {kBufA, 0}, 16, nullptr, 1) == Bs::BadArgument);
      CHECK(s.words().size() == 0);
    }
    CHECK(alloc.live() == 0);
  }
}

// --- Copies and blits ------------------------------------------------------------------------------------------------------------
void test_copies() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      // A float texture copies bit-exactly as R8G8B8A8_UNORM.
      Surface a, b;
      CHECK(make_surface(&a, kSurfA, "R32_FLOAT", 64, 64, 1, 3));
      CHECK(make_surface(&b, kSurfB, "R32_FLOAT", 64, 64, 1, 3));
      Model m;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) {
        return blitter.copy_region(s, rig.arena, b.s, 1, 4, 4, 0, a.s, 1, AmdR600Box{0, 0, 0, 16, 16, 1});
      }));
      CHECK(m.draw_count == 1 && m.draws[0].primitive == kPrimRectList);
      CHECK((m.draws[0].target_mask & 0xF) == 0xF);
      AmdR600ColourFormat cf;
      CHECK(colour_format(id("R8G8B8A8_UNORM"), chip->generation(), &cf));
      CHECK(st::kCbColor0Info_Format.take(m.at(st::kCbColor0Info)) == st::kCbColor0Info_Format.take(cf.info));
      // Destination rectangle (4, 4)-(20, 20), texture coordinates (0, 0)-(16, 16).
      CHECK(rig.arena_words[0] == F(4) && rig.arena_words[1] == F(4) && rig.arena_words[4] == F(0) && rig.arena_words[5] == F(0));
      CHECK(rig.arena_words[8 + 1] == F(20) && rig.arena_words[8 + 5] == F(16));
      CHECK(rig.arena_words[16] == F(20) && rig.arena_words[16 + 4] == F(16));

      // BC1 copies whole blocks as R16G16B16A16_UINT, coordinates divided by 4.
      Surface c1, c2;
      CHECK(make_surface(&c1, kSurfA, "DXT1_RGBA", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, false, AmdR600SurfaceKind::Plain2D,
                         kBlockBc1Bc4));
      CHECK(make_surface(&c2, kSurfB, "DXT1_RGBA", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, false, AmdR600SurfaceKind::Plain2D,
                         kBlockBc1Bc4));
      Model mc;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &mc, [&](AmdR600CommandStream& s) {
        return blitter.copy_region(s, rig.arena, c2.s, 0, 8, 0, 0, c1.s, 0, AmdR600Box{16, 4, 0, 32, 8, 1});
      }));
      CHECK(rig.arena_words[0] == F(2) && rig.arena_words[4] == F(4) && rig.arena_words[16] == F(10) && rig.arena_words[8 + 5] == F(3));
      AmdR600CommandStream s(*chip, alloc);
      CHECK(blitter.copy_region(s, rig.arena, c2.s, 0, 2, 0, 0, c1.s, 0, AmdR600Box{0, 0, 0, 4, 4, 1}) == Bs::BadArgument);   // off a block
      // Different element sizes, sample counts, a box outside: refused.
      CHECK(blitter.copy_region(s, rig.arena, c2.s, 0, 0, 0, 0, a.s, 0, AmdR600Box{0, 0, 0, 4, 4, 1}) == Bs::BadArgument);
      CHECK(blitter.copy_region(s, rig.arena, b.s, 0, 0, 0, 0, a.s, 0, AmdR600Box{60, 0, 0, 8, 4, 1}) == Bs::BadArgument);
      CHECK(blitter.copy_region(s, rig.arena, b.s, 0, 60, 0, 0, a.s, 0, AmdR600Box{0, 0, 0, 8, 4, 1}) == Bs::BadArgument);
      CHECK(blitter.copy_region(s, rig.arena, b.s, 3, 0, 0, 0, a.s, 0, AmdR600Box{0, 0, 0, 1, 1, 1}) == Bs::BadArgument);
      // A depth buffer that is not samplable in place must be flushed first.
      Surface z24;
      CHECK(make_surface(&z24, kSurfA, "Z24_UNORM_S8_UINT", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      CHECK(blitter.copy_region(s, rig.arena, b.s, 0, 0, 0, 0, z24.s, 0, AmdR600Box{0, 0, 0, 4, 4, 1}) == Bs::BadArgument);
      CHECK(s.words().size() == 0);

      // A samplable 32-bit float depth buffer copied into another one through the depth export.
      Surface za, zb;
      CHECK(make_surface(&za, kSurfA, "Z32_FLOAT", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      CHECK(make_surface(&zb, kSurfB, "Z32_FLOAT", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
      Model mz;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &mz, [&](AmdR600CommandStream& t) {
        return blitter.copy_region(t, rig.arena, zb.s, 0, 0, 0, 0, za.s, 0, AmdR600Box{0, 0, 0, 64, 64, 1});
      }));
      CHECK(mz.draw_count == 1 && mz.draws[0].target_mask == 0);
      const uint32_t dc = mz.at(st::kDbDepthControl);
      CHECK((dc & 2) != 0 && (dc & 4) != 0 && ((dc >> 4) & 7) == 7);
      CHECK((mz.at(st::kDbShaderControl) & 1) == 1);   // Z_EXPORT_ENABLE

      // A scaled blit of an array layer pair with linear filtering and conditional rendering.
      Surface arr_a, arr_b;
      CHECK(make_surface(&arr_a, kSurfA, "B8G8R8A8_UNORM", 64, 64, 4));
      CHECK(make_surface(&arr_b, kSurfB, "R8G8B8A8_UNORM", 128, 128, 4));
      Model mb;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &mb, [&](AmdR600CommandStream& t) {
        return blitter.blit(t, rig.arena, arr_b.s, 0, AmdR600Box{0, 0, 1, 128, 128, 2}, arr_a.s, 0, AmdR600Box{0, 0, 2, 64, 64, 2}, true,
                            true);
      }));
      CHECK(mb.draw_count == 2 && mb.draws[0].predicated && mb.draws[1].predicated);
      CHECK(rig.arena_words[6] == F(2) && rig.arena_words[24 + 6] == F(3));   // source layers 2 and 3
      CHECK(rig.arena_words[16] == F(128) && rig.arena_words[16 + 4] == F(64));
      CHECK(blitter.blit(s, rig.arena, arr_b.s, 0, AmdR600Box{0, 0, 3, 128, 128, 2}, arr_a.s, 0, AmdR600Box{0, 0, 0, 64, 64, 2}, true,
                         false) == Bs::BadArgument);   // destination layers 3..4 of 4
      CHECK(blitter.blit(s, rig.arena, arr_b.s, 0, AmdR600Box{0, 0, 0, 128, 128, 1}, arr_a.s, 0, AmdR600Box{0, 0, 0, 64, 64, 2}, true,
                         false) == Bs::BadArgument);   // layer counts differ
      CHECK(s.words().size() == 0);

      // An MSAA source with FMASK is expanded before it is copied, then every sample is copied with its own mask.
      Surface ma, mb2;
      CHECK(make_surface(&ma, kSurfA, "R8G8B8A8_UNORM", 32, 32, 1, 1, 2, AmdR600ArrayMode::Tiled2DThin));
      CHECK(make_surface(&mb2, kSurfB, "R8G8B8A8_UNORM", 32, 32, 1, 1, 2, AmdR600ArrayMode::Tiled2DThin));
      add_msaa_metadata(&ma, kMetaA);
      add_msaa_metadata(&mb2, kMetaB);
      Model mm;
      rig.arena.reset();
      CHECK(run_checked(*chip, alloc, &mm, [&](AmdR600CommandStream& t) {
        return blitter.copy_region(t, rig.arena, mb2.s, 0, 0, 0, 0, ma.s, 0, AmdR600Box{0, 0, 0, 32, 32, 1});
      }));
      CHECK(mm.draw_count == 3);
      CHECK(st::kCbColorControl_SpecialOp.take(mm.draws[0].cb_control) == st::kCbColorControl_SpecialExpandSamples);
      CHECK(st::kCbColorControl_SpecialOp.take(mm.draws[1].cb_control) == 0);
      CHECK((mm.draws[1].aa_mask & 3) == 1 && (mm.draws[2].aa_mask & 3) == 2);
    }
    CHECK(alloc.live() == 0);
  }
}

// Rectangles inside 2^14 pixels (every surface of these chips, at most 8192 wide) are one RECTLIST of three vertices.
void test_large_coordinates() {
  FakeAmdR600Alloc alloc;
  {
    Rig rig(alloc, kRv770);
    AmdR600Blitter blitter(kRv770, kTiling, rig.shaders);
    Surface a, b;
    CHECK(make_surface(&a, kSurfA, "R8_UNORM", 64, 64));
    CHECK(make_surface(&b, kSurfB, "R8_UNORM", 64, 64));
    Model m;
    CHECK(run_checked(kRv770, alloc, &m, [&](AmdR600CommandStream& s) {
      return blitter.blit(s, rig.arena, b.s, 0, AmdR600Box{0, 0, 0, 64, 64, 1}, a.s, 0, AmdR600Box{0, 0, 0, 64, 64, 1}, false, false);
    }));
    CHECK(m.draws[0].primitive == kPrimRectList && m.draws[0].count == 3);
  }
  CHECK(alloc.live() == 0);
}

// --- MSAA resolve ----------------------------------------------------------------------------------------------------------------
void test_resolve() {
  for (const AmdR600Chip* chip : kChips) {
    FakeAmdR600Alloc alloc;
    {
      Rig rig(alloc, *chip);
      AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
      Surface src, dst;
      CHECK(make_surface(&src, kSurfA, "R8G8B8A8_UNORM", 64, 64, 1, 1, 4, AmdR600ArrayMode::Tiled2DThin));
      add_msaa_metadata(&src, kMetaA);
      CHECK(make_surface(&dst, kSurfB, "R8G8B8A8_UNORM", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled2DThin));
      AmdR600ResolveRequest q;
      q.src = &src.s;
      q.dst = &dst.s;
      q.src_box = q.dst_box = AmdR600Box{0, 0, 0, 64, 64, 1};
      Model m;
      CHECK(run_checked(*chip, alloc, &m, [&](AmdR600CommandStream& s) { return blitter.resolve(s, rig.arena, q); }));
      CHECK(m.draw_count == 1);
      const Model::Draw& d = m.draws[0];
      CHECK(st::kCbColorControl_SpecialOp.take(d.cb_control) == st::kCbColorControl_SpecialResolveBox);
      CHECK((d.aa_mask & 0xF) == 0xF && d.primitive == kPrimRectList);
      if (chip->r7xx()) {
        CHECK(d.target_mask == 0xF);
        CHECK((m.at(st::kCbColor1Info) & st::kCbColor0Info_TileMode.place(3)) == 0);
      } else {
        CHECK(d.target_mask == 0xFF);
        // Blending on targets 0 and 1 with ADD and every factor ZERO.
        if (chip->is(Family::R600)) {
          CHECK(m.at(st::kCbBlendControl) == 0);
        } else {
          CHECK(m.at(st::kCbBlend0Control) == 0 && m.at(st::kCbBlend0Control + 4) == 0);
        }
        // The scratch CMASK (0xCC bytes) and FMASK of the destination with FRAG_ENABLE.
        CHECK(st::kCbColor0Info_TileMode.take(m.at(st::kCbColor1Info)) == 2);
        const uint32_t mask = m.at(st::kCbColor1Mask);
        AmdR600Cmask cmask;
        AmdR600Fmask fmask;
        CHECK(cmask_layout(64, 64, 1, kTiling, &cmask) && fmask_layout(64, 64, 1, 8, kTiling, &fmask));
        CHECK((mask & 0xFFF) == cmask.block_max && (mask >> 12) == fmask.tile_max);
        bool cc = true;
        for (uint32_t i = 0; i < cmask.bytes / 4; ++i) cc &= rig.arena_words[i] == 0xCCCCCCCCu;
        CHECK(cc);
      }
      // Conditions that fail are Unsupported (the caller resolves into a temporary and blits).
      AmdR600ResolveRequest r = q;
      r.scissor = true;
      AmdR600CommandStream s(*chip, alloc);
      CHECK(blitter.resolve(s, rig.arena, r) == Bs::Unsupported && s.words().size() == 0);
    }
    CHECK(alloc.live() == 0);
  }
}

// Every allocation failure of every operation: an error, a sticky stream error and nothing leaked.
void test_out_of_memory() {
  const AmdR600Chip* const oom_chips[] = {&kRv610, &kRv770};
  for (const AmdR600Chip* chip : oom_chips) {
    FakeAmdR600Alloc setup;
    Rig rig(setup, *chip);
    Surface c, z, flushed, msaa, dst;
    CHECK(make_surface(&c, kSurfA, "R8G8B8A8_UNORM", 64, 64));
    CHECK(make_surface(&z, kSurfB, "Z24_UNORM_S8_UINT", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled1DThin, true));
    CHECK(make_surface(&flushed, kSurfA, "Z24_UNORM_S8_UINT", 64, 64));
    CHECK(make_surface(&msaa, kSurfA, "R8G8B8A8_UNORM", 64, 64, 1, 1, 4, AmdR600ArrayMode::Tiled2DThin));
    add_msaa_metadata(&msaa, kMetaA);
    CHECK(make_surface(&dst, kSurfB, "R8G8B8A8_UNORM", 64, 64, 1, 1, 1, AmdR600ArrayMode::Tiled2DThin));
    AmdR600Blitter blitter(*chip, kTiling, rig.shaders);
    for (uint32_t op = 0; op < 6; ++op) {
      bool reached_end = false;
      for (int64_t n = 0; n < 200 && !reached_end; ++n) {
        FakeAmdR600Alloc alloc;
        Bs status = Bs::Ok;
        {
          AmdR600CommandStream s(*chip, alloc);
          rig.arena.reset();
          alloc.fail_after(n);
          AmdR600DepthFlushResult fr;
          AmdR600ClearResult cr;
          AmdR600ClearRequest q;
          q.colour[0] = &c.s;
          q.clear_colour = 1;
          AmdR600ResolveRequest rq;
          rq.src = &msaa.s;
          rq.dst = &dst.s;
          rq.src_box = rq.dst_box = AmdR600Box{0, 0, 0, 64, 64, 1};
          const uint32_t v[1] = {7};
          switch (op) {
            case 0: status = blitter.flush_depth(s, rig.arena, z.s, &flushed.s, 0, 0, 0, false, &fr); break;
            case 1: status = blitter.clear(s, rig.arena, q, &cr); break;
            case 2: status = blitter.copy_buffer(s, {kBufA, 0}, {kBufB, 0}, 1u << 22); break;
            case 3: status = blitter.clear_buffer(s, rig.arena, {kBufA, 0}, 256, v, 1); break;
            case 4: status = blitter.resolve(s, rig.arena, rq); break;
            default: status = blitter.expand_colour(s, rig.arena, msaa.s, 0, 0, 0); break;
          }
          if (alloc.failures() == 0) {
            CHECK(status == Bs::Ok);
            reached_end = true;
          } else {
            CHECK(status == Bs::StreamError && s.status() == AmdR600CmdStatus::OutOfMemory);
          }
        }
        CHECK(alloc.live() == 0);
      }
      CHECK(reached_end);
    }
  }
}

}  // namespace

int main() {
  test_shaders();
  test_upload_arena();
  test_decisions();
  test_flush_depth_in_place();
  test_flush_depth_copy();
  test_expand_colour();
  test_clears();
  test_buffers();
  test_copies();
  test_large_coordinates();
  test_resolve();
  test_out_of_memory();
  if (g_failed) {
    printf("AmdR600BlitTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("AmdR600BlitTest: all checks passed\n");
  return 0;
}
