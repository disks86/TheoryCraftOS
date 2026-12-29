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

// The Gen11 3D state encoders (IntelIcl3d): the URB plan of 11.2 for every Ice Lake fusing, every packet's header and length against
// the generated tables, the field values each one writes, the structures (viewports, scissors, blend, surfaces, samplers), the
// refusals with nothing written, and running out of room part-way (nothing written, the writer failed).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIcl3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclFormats.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace c = command;
namespace st = structure;

static uint32_t g_space[1024];

static IntelMemCommandWriter writer(uint32_t size = 1024) {
  for (uint32_t& d : g_space) d = 0xDEADBEEF;
  return IntelMemCommandWriter{ArrayView<uint32_t>(g_space, size)};
}

static IclTopology topology(uint32_t subslice_disable) {
  IclFuses f;
  f.subslice_disable = subslice_disable;
  IclTopology t;
  if (decode_topology(IclPlatform::IceLake, f, &t) != MemStatus::Ok) printf("topology refused\n");
  return t;
}

static uint64_t fv(ArrayView<const uint32_t> d, CommandField f) {
  uint64_t v = ~0ull;
  if (!get_field(d, f, &v)) printf("field out of range\n");
  return v;
}

// The packet at `at` of the stream: its header must be `header` and its DWord Length `length` - `bias`.
static ArrayView<const uint32_t> expect(ArrayView<const uint32_t> s, uint64_t at, uint32_t header, uint32_t length, uint32_t bias, int line) {
  if (at + length > s.size()) {
    printf("FAILED line %d: stream too short\n", line);
    ++g_failed;
    return ArrayView<const uint32_t>();
  }
  const uint32_t mask = 0xFFFF0000u;   // command type, pipeline and opcodes
  const uint32_t want_len = length - bias;
  const uint32_t h = s[at];
  const uint32_t len_mask = (header >> 29) == 3 && ((header >> 27) & 3) == 2 ? 0xFFFFu : 0xFFu;
  if ((h & mask) != (header & mask) || (bias != 1 && (h & len_mask) != want_len)) {
    printf("FAILED line %d: packet at %llu is 0x%08X, wanted 0x%08X length %u\n", line, (unsigned long long)at, h, header, length);
    ++g_failed;
  }
  return s.subview(at, length);
}
#define EXPECT(stream, at, ns) expect(stream, at, c::ns::kHeader, c::ns::kLength, c::ns::kBias, __LINE__)

static bool untouched(uint64_t from = 0) {
  for (uint64_t i = from; i < 1024; ++i)
    if (g_space[i] != 0xDEADBEEF) return false;
  return true;
}

// A field of one dword (the structures below are checked a dword at a time).
static uint32_t ex(CommandField f, uint32_t v) { return (v >> f.lo) & (f.width >= 32 ? 0xFFFFFFFFu : (1u << f.width) - 1); }

static uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

static void test_urb() {
  // Full Ice Lake GT2. The plan follows urb_kib(): the chunks after the 4 of push constants, entries of 64-byte rows.
  const IclTopology full = topology(0);
  IclUrbPlan p;
  CHECK(plan_urb(full, 4 * 64, &p) == MemStatus::Ok);
  const uint32_t chunks = urb_kib(full) / kUrbChunkKib;
  uint64_t expect_entries = uint64_t{chunks - kUrbPushConstantChunks} * kUrbChunkBytes / 256;
  expect_entries = expect_entries > kVsMaxUrbEntries ? kVsMaxUrbEntries : expect_entries;
  expect_entries -= expect_entries % 8;
  CHECK(p.vs_start == kUrbPushConstantChunks && p.vs_entry_rows == 4 && p.vs_entries == expect_entries);
  CHECK(p.vs_entries % 8 == 0 && p.vs_entries >= kVsMinUrbEntries && p.vs_entries <= kVsMaxUrbEntries);
  // Large entries: granularity 1 past 8 rows; the count is what fits.
  CHECK(plan_urb(full, 20 * 64 + 1, &p) == MemStatus::Ok);
  CHECK(p.vs_entry_rows == 21);
  CHECK(p.vs_entries == (uint64_t{chunks - kUrbPushConstantChunks} * kUrbChunkBytes / (21 * 64) > kVsMaxUrbEntries
                             ? kVsMaxUrbEntries
                             : uint64_t{chunks - kUrbPushConstantChunks} * kUrbChunkBytes / (21 * 64)));
  // Refusals.
  CHECK(plan_urb(full, 0, &p) == MemStatus::BadArgument && p.vs_entries == 0);
  CHECK(plan_urb(full, 513 * 64, &p) == MemStatus::BadArgument);
  // Every fusing gives a plan for a small VUE.
  for (uint32_t fuse = 0; fuse < 0xFF; fuse += 0x11) {
    const IclTopology t = topology(fuse);
    if (t.subslices == 0) continue;
    CHECK(plan_urb(t, 128, &p) == MemStatus::Ok);
  }

  CHECK(plan_urb(full, 4 * 64, &p) == MemStatus::Ok);
  IntelMemCommandWriter w = writer();
  CHECK(emit_urb(w, p) == MemStatus::Ok);
  const ArrayView<const uint32_t> s = w.written();
  CHECK(s.size() == 18);
  const auto vs_alloc = EXPECT(s, 0, gfx3dstate_push_constant_alloc_vs);
  CHECK(fv(vs_alloc, c::gfx3dstate_push_constant_alloc_vs::kConstantBufferOffset) == 0);
  CHECK(fv(vs_alloc, c::gfx3dstate_push_constant_alloc_vs::kConstantBufferSize) == kVsPushConstantKib);
  EXPECT(s, 2, gfx3dstate_push_constant_alloc_hs);
  EXPECT(s, 4, gfx3dstate_push_constant_alloc_ds);
  EXPECT(s, 6, gfx3dstate_push_constant_alloc_gs);
  const auto ps_alloc = EXPECT(s, 8, gfx3dstate_push_constant_alloc_ps);
  CHECK(fv(ps_alloc, c::gfx3dstate_push_constant_alloc_ps::kConstantBufferOffset) == kVsPushConstantKib);
  CHECK(fv(ps_alloc, c::gfx3dstate_push_constant_alloc_ps::kConstantBufferSize) == kPsPushConstantKib);
  CHECK(s[3] == 0 && s[5] == 0 && s[7] == 0);
  const auto urb = EXPECT(s, 10, gfx3dstate_urb_vs);
  CHECK(fv(urb, c::gfx3dstate_urb_vs::kVsUrbStartingAddress) == 4);
  CHECK(fv(urb, c::gfx3dstate_urb_vs::kVsUrbEntryAllocationSize) == 3);
  CHECK(fv(urb, c::gfx3dstate_urb_vs::kVsNumberOfUrbEntries) == p.vs_entries);
  const auto hs = EXPECT(s, 12, gfx3dstate_urb_hs);
  CHECK(fv(hs, c::gfx3dstate_urb_hs::kHsUrbStartingAddress) == 4 && fv(hs, c::gfx3dstate_urb_hs::kHsNumberOfUrbEntries) == 0);
  EXPECT(s, 14, gfx3dstate_urb_ds);
  const auto gs = EXPECT(s, 16, gfx3dstate_urb_gs);
  CHECK(fv(gs, c::gfx3dstate_urb_gs::kGsUrbStartingAddress) == 4 && fv(gs, c::gfx3dstate_urb_gs::kGsNumberOfUrbEntries) == 0);

  // No room: nothing written, the writer failed.
  IntelMemCommandWriter small = writer(17);
  CHECK(emit_urb(small, p) == MemStatus::NoSpace && small.count() == 0 && !small.ok() && untouched());
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_urb(w2, IclUrbPlan{}) == MemStatus::BadArgument && w2.count() == 0 && w2.ok());
}

static void test_vs_ps() {
  IclVsState vs;
  vs.kernel_offset = 0x1C0;
  vs.binding_entries = 0;
  vs.urb_read_length = 2;
  vs.grf_start = 3;
  vs.vue_slots = 5;
  IntelMemCommandWriter w = writer();
  CHECK(emit_vs(w, vs) == MemStatus::Ok);
  auto p = EXPECT(w.written(), 0, gfx3dstate_vs);
  CHECK(w.count() == c::gfx3dstate_vs::kLength);
  CHECK(fv(p, c::gfx3dstate_vs::kKernelStartPointer) == 0x1C0 >> 6);
  CHECK(fv(p, c::gfx3dstate_vs::kEnable) == 1 && fv(p, c::gfx3dstate_vs::kSimd8DispatchEnable) == 1);
  CHECK(fv(p, c::gfx3dstate_vs::kMaximumNumberOfThreads) == kVsMaxThreads - 1);
  CHECK(fv(p, c::gfx3dstate_vs::kVertexUrbEntryReadLength) == 2 && fv(p, c::gfx3dstate_vs::kDispatchGrfStartRegisterForUrbData) == 3);
  CHECK(fv(p, c::gfx3dstate_vs::kVertexUrbEntryOutputReadOffset) == 1);
  CHECK(fv(p, c::gfx3dstate_vs::kVertexUrbEntryOutputLength) == 2);   // slots 2..4: two 256-bit units
  CHECK(fv(p, c::gfx3dstate_vs::kSamplerCount) == 0 && fv(p, c::gfx3dstate_vs::kStatisticsEnable) == 1);
  CHECK(fv(p, c::gfx3dstate_vs::kPerThreadScratchSpace) == 0);
  // Header and position only: output length is still one unit.
  vs.vue_slots = 2;
  IntelMemCommandWriter w1 = writer();
  CHECK(emit_vs(w1, vs) == MemStatus::Ok);
  CHECK(fv(w1.written(), c::gfx3dstate_vs::kVertexUrbEntryOutputLength) == 1);
  // Scratch.
  vs.scratch_offset = 0x4000;
  vs.scratch_encoding = 2;
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_vs(w2, vs) == MemStatus::Ok);
  CHECK(fv(w2.written(), c::gfx3dstate_vs::kPerThreadScratchSpace) == 2);
  CHECK(fv(w2.written(), c::gfx3dstate_vs::kScratchSpaceBasePointer) == 0x4000 >> 10);
  // Refusals, nothing written.
  const IclVsState good = vs;
  IclVsState bad[6] = {good, good, good, good, good, good};
  bad[0].kernel_offset = 0x1C4;
  bad[1].urb_read_length = 0;
  bad[2].grf_start = 32;
  bad[3].vue_slots = 1;
  bad[4].binding_entries = 256;
  bad[5].scratch_offset = 0x4100;
  for (const IclVsState& b : bad) {
    IntelMemCommandWriter wb = writer();
    CHECK(emit_vs(wb, b) == MemStatus::BadArgument && wb.count() == 0 && untouched());
  }
  IntelMemCommandWriter ws = writer(8);
  CHECK(emit_vs(ws, good) == MemStatus::NoSpace && ws.count() == 0 && untouched());

  // Disabled stages.
  IntelMemCommandWriter wd = writer();
  CHECK(emit_disabled_stages(wd) == MemStatus::Ok);
  uint64_t at = 0;
  const auto hs = EXPECT(wd.written(), at, gfx3dstate_hs);
  at += c::gfx3dstate_hs::kLength;
  EXPECT(wd.written(), at, gfx3dstate_te);
  at += c::gfx3dstate_te::kLength;
  EXPECT(wd.written(), at, gfx3dstate_ds);
  at += c::gfx3dstate_ds::kLength;
  const auto gs = EXPECT(wd.written(), at, gfx3dstate_gs);
  at += c::gfx3dstate_gs::kLength;
  EXPECT(wd.written(), at, gfx3dstate_streamout);
  at += c::gfx3dstate_streamout::kLength;
  CHECK(wd.count() == at);
  for (uint64_t i = 1; i < hs.size(); ++i) CHECK(hs[i] == 0);
  for (uint64_t i = 1; i < gs.size(); ++i) CHECK(gs[i] == 0);

  // PS, PS_EXTRA, WM.
  IclPsState ps;
  ps.kernel_offset = 0x2000;
  ps.binding_entries = 9;
  ps.grf_start = 6;
  ps.push_constants = true;
  ps.barycentric_modes = 1;
  ps.attributes = true;
  ps.kills = true;
  IntelMemCommandWriter wp = writer();
  CHECK(emit_ps(wp, ps) == MemStatus::Ok);
  const auto pp = EXPECT(wp.written(), 0, gfx3dstate_ps);
  CHECK(fv(pp, c::gfx3dstate_ps::kKernelStartPointer0) == 0x2000 >> 6);
  CHECK(fv(pp, c::gfx3dstate_ps::kBindingTableEntryCount) == 9);
  CHECK(fv(pp, c::gfx3dstate_ps::k8PixelDispatchEnable) == 1 && fv(pp, c::gfx3dstate_ps::kPushConstantEnable) == 1);
  CHECK(fv(pp, c::gfx3dstate_ps::kMaximumNumberOfThreadsPerPsd) == kPsMaxThreadsPerPsd - 1);
  CHECK(fv(pp, c::gfx3dstate_ps::kDispatchGrfStartRegisterForConstantSetupData0) == 6);
  const auto px = EXPECT(wp.written(), c::gfx3dstate_ps::kLength, gfx3dstate_ps_extra);
  CHECK(fv(px, c::gfx3dstate_ps_extra::kPixelShaderValid) == 1 && fv(px, c::gfx3dstate_ps_extra::kAttributeEnable) == 1);
  CHECK(fv(px, c::gfx3dstate_ps_extra::kPixelShaderKillsPixel) == 1 && fv(px, c::gfx3dstate_ps_extra::kPixelShaderDoesNotWriteToRt) == 0);
  const auto wm = EXPECT(wp.written(), c::gfx3dstate_ps::kLength + c::gfx3dstate_ps_extra::kLength, gfx3dstate_wm);
  CHECK(fv(wm, c::gfx3dstate_wm::kBarycentricInterpolationMode) == 1 && fv(wm, c::gfx3dstate_wm::kStatisticsEnable) == 1);
  CHECK(fv(wm, c::gfx3dstate_wm::kPointRasterizationRule) == c::gfx3dstate_wm::kPointRasterizationRule_RastruleUpperRight);
  CHECK(wp.count() == c::gfx3dstate_ps::kLength + c::gfx3dstate_ps_extra::kLength + c::gfx3dstate_wm::kLength);
  ps.writes_render_target = false;
  IntelMemCommandWriter wp2 = writer();
  CHECK(emit_ps(wp2, ps) == MemStatus::Ok);
  CHECK(fv(wp2.written().subview(c::gfx3dstate_ps::kLength), c::gfx3dstate_ps_extra::kPixelShaderDoesNotWriteToRt) == 1);
  IclPsState bp = ps;
  bp.barycentric_modes = 64;
  IntelMemCommandWriter wb = writer();
  CHECK(emit_ps(wb, bp) == MemStatus::BadArgument && wb.count() == 0 && untouched());
  IntelMemCommandWriter wsp = writer(c::gfx3dstate_ps::kLength + 1);
  CHECK(emit_ps(wsp, ps) == MemStatus::NoSpace && wsp.count() == 0 && untouched());
}

static void test_sbe() {
  const IclSbeInput inputs[3] = {{2, false}, {-1, false}, {4, true}};
  IntelMemCommandWriter w = writer();
  CHECK(emit_sbe(w, ArrayView<const IclSbeInput>(inputs), 5) == MemStatus::Ok);
  const auto sbe = EXPECT(w.written(), 0, gfx3dstate_sbe);
  CHECK(fv(sbe, c::gfx3dstate_sbe::kNumberOfSfOutputAttributes) == 3);
  CHECK(fv(sbe, c::gfx3dstate_sbe::kAttributeSwizzleEnable) == 1);
  CHECK(fv(sbe, c::gfx3dstate_sbe::kVertexUrbEntryReadOffset) == 1);
  CHECK(fv(sbe, c::gfx3dstate_sbe::kVertexUrbEntryReadLength) == 2);   // slots 2..4
  CHECK(fv(sbe, c::gfx3dstate_sbe::kConstantInterpolationEnable) == 4);
  const auto swiz = EXPECT(w.written(), c::gfx3dstate_sbe::kLength, gfx3dstate_sbe_swiz);
  const uint32_t a0 = swiz[1] & 0xFFFF, a1 = swiz[1] >> 16, a2 = swiz[2] & 0xFFFF;
  namespace d = st::sf_output_attribute_detail;
  CHECK(ex(d::kSourceAttribute, a0) == 0 && ex(d::kComponentOverrideX, a0) == 0);
  CHECK(ex(d::kComponentOverrideX, a1) == 1 && ex(d::kComponentOverrideW, a1) == 1 &&
        ex(d::kConstantSource, a1) == d::kConstantSource_Const0000);
  CHECK(ex(d::kSourceAttribute, a2) == 2);
  CHECK(w.count() == c::gfx3dstate_sbe::kLength + c::gfx3dstate_sbe_swiz::kLength);
  // Refusals: a slot past the VUE, the position, too many inputs.
  const IclSbeInput past[1] = {{5, false}};
  const IclSbeInput pos[1] = {{1, false}};
  IclSbeInput many[kSbeMaxInputs + 1];
  IntelMemCommandWriter w1 = writer();
  CHECK(emit_sbe(w1, ArrayView<const IclSbeInput>(past), 5) == MemStatus::BadArgument && untouched());
  CHECK(emit_sbe(w1, ArrayView<const IclSbeInput>(pos), 5) == MemStatus::BadArgument && untouched());
  CHECK(emit_sbe(w1, ArrayView<const IclSbeInput>(many), 5) == MemStatus::BadArgument && untouched());
  // No inputs is fine.
  CHECK(emit_sbe(w1, ArrayView<const IclSbeInput>(), 2) == MemStatus::Ok);
}

static void test_raster() {
  IclRasterState r;
  r.cull = IclCull::Back;
  IntelMemCommandWriter w = writer();
  CHECK(emit_raster(w, r) == MemStatus::Ok);
  const auto clip = EXPECT(w.written(), 0, gfx3dstate_clip);
  CHECK(fv(clip, c::gfx3dstate_clip::kClipEnable) == 1 && fv(clip, c::gfx3dstate_clip::kApiMode) == c::gfx3dstate_clip::kApiMode_ApimodeD3d);
  CHECK(fv(clip, c::gfx3dstate_clip::kGuardbandClipTestEnable) == 1 && fv(clip, c::gfx3dstate_clip::kViewportXyClipTestEnable) == 1);
  CHECK(fv(clip, c::gfx3dstate_clip::kTriangleStripListProvokingVertexSelect) == 0);
  CHECK(fv(clip, c::gfx3dstate_clip::kTriangleFanProvokingVertexSelect) == 1);
  const auto sf = EXPECT(w.written(), c::gfx3dstate_clip::kLength, gfx3dstate_sf);
  CHECK(fv(sf, c::gfx3dstate_sf::kViewportTransformEnable) == 1 && fv(sf, c::gfx3dstate_sf::kLineWidth) == 128);
  CHECK(fv(sf, c::gfx3dstate_sf::kPointWidth) == 8);
  const auto rs = EXPECT(w.written(), c::gfx3dstate_clip::kLength + c::gfx3dstate_sf::kLength, gfx3dstate_raster);
  CHECK(fv(rs, c::gfx3dstate_raster::kCullMode) == c::gfx3dstate_raster::kCullMode_Back);
  CHECK(fv(rs, c::gfx3dstate_raster::kFrontWinding) == c::gfx3dstate_raster::kFrontWinding_CounterClockwise);
  CHECK(fv(rs, c::gfx3dstate_raster::kScissorRectangleEnable) == 1 && fv(rs, c::gfx3dstate_raster::kViewportZNearClipTestEnable) == 1);
  CHECK(fv(rs, c::gfx3dstate_raster::kApiMode) == c::gfx3dstate_raster::kApiMode_Dx101);
  r.cull = IclCull::Front;
  r.provoking_last = true;
  r.front_ccw = false;
  r.depth_clip = false;
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_raster(w2, r) == MemStatus::Ok);
  CHECK(fv(w2.written(), c::gfx3dstate_clip::kTriangleStripListProvokingVertexSelect) == 2);
  CHECK(fv(w2.written(), c::gfx3dstate_clip::kLineStripListProvokingVertexSelect) == 1);
  const auto rs2 = w2.written().subview(c::gfx3dstate_clip::kLength + c::gfx3dstate_sf::kLength);
  CHECK(fv(rs2, c::gfx3dstate_raster::kCullMode) == c::gfx3dstate_raster::kCullMode_Front);
  CHECK(fv(rs2, c::gfx3dstate_raster::kFrontWinding) == c::gfx3dstate_raster::kFrontWinding_Clockwise);
  CHECK(fv(rs2, c::gfx3dstate_raster::kViewportZFarClipTestEnable) == 0);
  r.cull = IclCull::None;
  IntelMemCommandWriter w3 = writer();
  CHECK(emit_raster(w3, r) == MemStatus::Ok);
  CHECK(fv(w3.written().subview(c::gfx3dstate_clip::kLength + c::gfx3dstate_sf::kLength), c::gfx3dstate_raster::kCullMode) ==
        c::gfx3dstate_raster::kCullMode_None);
  IntelMemCommandWriter ws = writer(5);
  CHECK(emit_raster(ws, r) == MemStatus::NoSpace && untouched());
}

static void test_viewport_scissor() {
  uint32_t v[16];
  IclViewport vp{10, 20, 640, 480, 0.25f, 0.75f};
  CHECK(build_sf_clip_viewport(vp, ArrayView<uint32_t>(v)));
  namespace s = st::sf_clip_viewport;
  CHECK(v[s::kViewportMatrixElementM00.dword] == fbits(320.0f) && v[s::kViewportMatrixElementM11.dword] == fbits(240.0f));
  CHECK(v[s::kViewportMatrixElementM22.dword] == fbits(0.5f) && v[s::kViewportMatrixElementM32.dword] == fbits(0.25f));
  CHECK(v[s::kViewportMatrixElementM30.dword] == fbits(330.0f) && v[s::kViewportMatrixElementM31.dword] == fbits(260.0f));
  CHECK(v[s::kXMinClipGuardband.dword] == fbits((-16384.0f - 330.0f) / 320.0f));
  CHECK(v[s::kYMaxClipGuardband.dword] == fbits((16384.0f - 260.0f) / 240.0f));
  CHECK(v[s::kXMinViewport.dword] == fbits(10.0f) && v[s::kXMaxViewport.dword] == fbits(649.0f) && v[s::kYMaxViewport.dword] == fbits(499.0f));
  // Negative origins clamp the extents to the drawing area.
  CHECK(build_sf_clip_viewport(IclViewport{-50, -50, 100, 100, 0, 1}, ArrayView<uint32_t>(v)));
  CHECK(v[s::kXMinViewport.dword] == fbits(0.0f) && v[s::kYMaxViewport.dword] == fbits(49.0f));
  // Refusals.
  CHECK(!build_sf_clip_viewport(IclViewport{0, 0, 0, 10, 0, 1}, ArrayView<uint32_t>(v)));
  CHECK(!build_sf_clip_viewport(IclViewport{0, 0, __builtin_nanf(""), 10, 0, 1}, ArrayView<uint32_t>(v)));
  CHECK(!build_sf_clip_viewport(IclViewport{0, 0, 10, __builtin_inff(), 0, 1}, ArrayView<uint32_t>(v)));
  CHECK(!build_sf_clip_viewport(vp, ArrayView<uint32_t>(v, 15)));
  uint32_t cc[2];
  CHECK(build_cc_viewport(IclViewport{0, 0, 1, 1, 0.9f, 0.1f}, ArrayView<uint32_t>(cc)));
  CHECK(cc[0] == fbits(0.1f) && cc[1] == fbits(0.9f));
  CHECK(!build_cc_viewport(vp, ArrayView<uint32_t>(cc, 1)));
  uint32_t sc[2];
  namespace r = st::scissor_rect;
  CHECK(build_scissor(5, 6, 10, 20, ArrayView<uint32_t>(sc)));
  CHECK(ex(r::kScissorRectangleXMin, sc[0]) == 5 && ex(r::kScissorRectangleYMin, sc[0]) == 6);
  CHECK(ex(r::kScissorRectangleXMax, sc[1]) == 14 && ex(r::kScissorRectangleYMax, sc[1]) == 25);
  CHECK(build_scissor(-5, -5, 3, 3, ArrayView<uint32_t>(sc)));   // entirely off screen: empty
  CHECK(ex(r::kScissorRectangleXMin, sc[0]) == 1 && ex(r::kScissorRectangleXMax, sc[1]) == 0);
  CHECK(build_scissor(0, 0, 0, 10, ArrayView<uint32_t>(sc)));
  CHECK(ex(r::kScissorRectangleXMin, sc[0]) > ex(r::kScissorRectangleXMax, sc[1]));
  CHECK(build_scissor(16000, 0, 1000, 1, ArrayView<uint32_t>(sc)));
  CHECK(ex(r::kScissorRectangleXMax, sc[1]) == 16383);
  CHECK(!build_scissor(0, 0, 1, 1, ArrayView<uint32_t>(sc, 1)));

  IntelMemCommandWriter w = writer();
  CHECK(emit_viewport_pointers(w, 0x40, 0x80, 0xC0) == MemStatus::Ok && w.count() == 6);
  const auto a = EXPECT(w.written(), 0, gfx3dstate_viewport_state_pointers_sf_clip);
  CHECK(fv(a, c::gfx3dstate_viewport_state_pointers_sf_clip::kSfClipViewportPointer) == 0x40 >> 6);
  const auto b = EXPECT(w.written(), 2, gfx3dstate_viewport_state_pointers_cc);
  CHECK(fv(b, c::gfx3dstate_viewport_state_pointers_cc::kCcViewportPointer) == 0x80 >> 5);
  const auto sp = EXPECT(w.written(), 4, gfx3dstate_scissor_state_pointers);
  CHECK(fv(sp, c::gfx3dstate_scissor_state_pointers::kScissorRectPointer) == 0xC0 >> 5);
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_viewport_pointers(w2, 0x20, 0x80, 0xC0) == MemStatus::BadArgument && untouched());
}

static void test_blend() {
  namespace bf = enums::gfx3d_color_buffer_blend_factor;
  namespace fn = enums::gfx3d_color_buffer_blend_function;
  IclBlendTarget t[2];
  t[0].enable = true;
  t[0].src_color = bf::kSrcAlpha;
  t[0].dst_color = bf::kInvSrcAlpha;
  t[0].src_alpha = bf::kOne;
  t[0].dst_alpha = bf::kInvSrcAlpha;
  t[0].color_op = fn::kAdd;
  t[0].alpha_op = fn::kAdd;
  t[1].src_color = t[1].dst_color = t[1].src_alpha = t[1].dst_alpha = bf::kOne;
  t[1].write_mask = 0x5;
  uint32_t b[5];
  CHECK(build_blend_state(ArrayView<const IclBlendTarget>(t), ArrayView<uint32_t>(b)));
  namespace e = st::blend_state_entry;
  CHECK(ex(st::blend_state::kIndependentAlphaBlendEnable, b[0]) == 1);
  CHECK(ex(e::kColorBufferBlendEnable, b[1]) == 1 && ex(e::kSourceBlendFactor, b[1]) == bf::kSrcAlpha);
  CHECK(ex(e::kDestinationBlendFactor, b[1]) == bf::kInvSrcAlpha && ex(e::kSourceAlphaBlendFactor, b[1]) == bf::kOne);
  CHECK(ex(e::kWriteDisableRed, b[1]) == 0 && ex(e::kWriteDisableAlpha, b[1]) == 0);
  CHECK(ex(e::kColorBufferBlendEnable, b[3]) == 0);
  CHECK(ex(e::kWriteDisableRed, b[3]) == 0 && ex(e::kWriteDisableGreen, b[3]) == 1 && ex(e::kWriteDisableBlue, b[3]) == 0 &&
        ex(e::kWriteDisableAlpha, b[3]) == 1);
  CHECK(ex(e::kPreBlendColorClampEnable, b[2]) == 1 && ex(e::kPostBlendColorClampEnable, b[2]) == 1);
  // The same factors for colour and alpha: no independent alpha.
  t[0].src_alpha = t[0].src_color;
  CHECK(build_blend_state(ArrayView<const IclBlendTarget>(t), ArrayView<uint32_t>(b)));
  CHECK(ex(st::blend_state::kIndependentAlphaBlendEnable, b[0]) == 0);
  // Refusals: a factor of 0, a hole in the factor numbering, too little room.
  IclBlendTarget bad = t[0];
  bad.src_color = 0;
  CHECK(!build_blend_state(ArrayView<const IclBlendTarget>(&bad, 1), ArrayView<uint32_t>(b)));
  bad.src_color = 22;
  CHECK(!build_blend_state(ArrayView<const IclBlendTarget>(&bad, 1), ArrayView<uint32_t>(b)));
  bad = t[0];
  bad.color_op = 5;
  CHECK(!build_blend_state(ArrayView<const IclBlendTarget>(&bad, 1), ArrayView<uint32_t>(b)));
  CHECK(!build_blend_state(ArrayView<const IclBlendTarget>(t), ArrayView<uint32_t>(b, 4)));

  uint32_t cc[6];
  const float k[4] = {0.1f, 0.2f, 0.3f, 0.4f};
  CHECK(build_color_calc_state(k, ArrayView<uint32_t>(cc)));
  CHECK(cc[st::color_calc_state::kBlendConstantColorRed.dword] == fbits(0.1f));
  CHECK(cc[st::color_calc_state::kBlendConstantColorAlpha.dword] == fbits(0.4f));

  IntelMemCommandWriter w = writer();
  CHECK(emit_blend(w, 0x100, 0x140, t[0], true) == MemStatus::Ok);
  const auto bp = EXPECT(w.written(), 0, gfx3dstate_blend_state_pointers);
  CHECK(fv(bp, c::gfx3dstate_blend_state_pointers::kBlendStatePointer) == 0x100 >> 6);
  CHECK(fv(bp, c::gfx3dstate_blend_state_pointers::kBlendStatePointerValid) == 1);
  const auto cp = EXPECT(w.written(), 2, gfx3dstate_cc_state_pointers);
  CHECK(fv(cp, c::gfx3dstate_cc_state_pointers::kColorCalcStatePointer) == 0x140 >> 6);
  const auto pb = EXPECT(w.written(), 4, gfx3dstate_ps_blend);
  CHECK(fv(pb, c::gfx3dstate_ps_blend::kColorBufferBlendEnable) == 1);
  CHECK(fv(pb, c::gfx3dstate_ps_blend::kSourceBlendFactor) == bf::kSrcAlpha);
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_blend(w2, 0x100, 0x140, t[0], false) == MemStatus::Ok);
  CHECK(fv(w2.written().subview(4), c::gfx3dstate_ps_blend::kColorBufferBlendEnable) == 0);
  IntelMemCommandWriter w3 = writer();
  CHECK(emit_blend(w3, 0x101, 0x140, t[0], true) == MemStatus::BadArgument && untouched());
}

static void test_depth() {
  IclDepthState d;
  d.address = 0x10000;
  d.pitch = 1024;
  d.width = 256;
  d.height = 128;
  d.mocs = 4;
  d.test = d.write = true;
  d.compare = enums::gfx3d_compare_function::kLess;
  IntelMemCommandWriter w = writer();
  CHECK(emit_depth(w, d) == MemStatus::Ok);
  namespace db = c::gfx3dstate_depth_buffer;
  const auto p = EXPECT(w.written(), 0, gfx3dstate_depth_buffer);
  CHECK(fv(p, db::kSurfaceType) == db::kSurfaceType_Surftype2d && fv(p, db::kSurfaceFormat) == db::kSurfaceFormat_D32Float);
  CHECK(fv(p, db::kSurfacePitch) == 1023 && fv(p, db::kWidth) == 255 && fv(p, db::kHeight) == 127);
  CHECK(fv(p, db::kSurfaceBaseAddress) == 0x10000 && fv(p, db::kDepthWriteEnable) == 1 && fv(p, db::kMocs) == 4);
  uint64_t at = db::kLength;
  EXPECT(w.written(), at, gfx3dstate_hier_depth_buffer);
  at += c::gfx3dstate_hier_depth_buffer::kLength;
  EXPECT(w.written(), at, gfx3dstate_stencil_buffer);
  at += c::gfx3dstate_stencil_buffer::kLength;
  EXPECT(w.written(), at, gfx3dstate_clear_params);
  at += c::gfx3dstate_clear_params::kLength;
  const auto ds = EXPECT(w.written(), at, gfx3dstate_wm_depth_stencil);
  CHECK(fv(ds, c::gfx3dstate_wm_depth_stencil::kDepthTestEnable) == 1);
  CHECK(fv(ds, c::gfx3dstate_wm_depth_stencil::kDepthTestFunction) == enums::gfx3d_compare_function::kLess);
  CHECK(w.count() == at + c::gfx3dstate_wm_depth_stencil::kLength);
  // No depth buffer: the null surface, no test.
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_depth(w2, IclDepthState{}) == MemStatus::Ok);
  CHECK(fv(w2.written(), db::kSurfaceType) == db::kSurfaceType_SurftypeNull);
  // Refusals.
  IclDepthState bad = d;
  bad.pitch = 1000;
  IntelMemCommandWriter w3 = writer();
  CHECK(emit_depth(w3, bad) == MemStatus::BadArgument && untouched());
  bad = d;
  bad.address = 0x10040;
  CHECK(emit_depth(w3, bad) == MemStatus::BadArgument && untouched());
  IclDepthState none;
  none.test = true;
  CHECK(emit_depth(w3, none) == MemStatus::BadArgument && untouched());
  IntelMemCommandWriter w4 = writer(db::kLength + 2);
  CHECK(emit_depth(w4, d) == MemStatus::NoSpace && untouched());
}

static void test_surfaces() {
  IclSurface s;
  s.address = 0x200000;
  s.format = format::kB8G8R8A8_UNORM;
  s.width = 300;
  s.height = 200;
  s.pitch = 1216;
  s.levels = 4;
  s.mocs = 4;
  uint32_t d[16];
  CHECK(build_surface_state(s, ArrayView<uint32_t>(d)));
  namespace r = st::render_surface_state;
  const ArrayView<const uint32_t> v(d, 16);
  CHECK(fv(v, r::kSurfaceType) == r::kSurfaceType_Surftype2d && fv(v, r::kSurfaceFormat) == format::kB8G8R8A8_UNORM);
  CHECK(fv(v, r::kWidth) == 299 && fv(v, r::kHeight) == 199 && fv(v, r::kSurfacePitch) == 1215);
  CHECK(fv(v, r::kMipCountLod) == 3 && fv(v, r::kSurfaceBaseAddress) == 0x200000 && fv(v, r::kMocs) == 4);
  CHECK(fv(v, r::kTileMode) == r::kTileMode_Linear);
  CHECK(fv(v, r::kSurfaceHorizontalAlignment) == r::kSurfaceHorizontalAlignment_Halign4);
  CHECK(fv(v, r::kShaderChannelSelectRed) == enums::shader_channel_select::kRed);
  CHECK(fv(v, r::kShaderChannelSelectAlpha) == enums::shader_channel_select::kAlpha);
  // A render target: one level only.
  s.render_target = true;
  CHECK(!build_surface_state(s, ArrayView<uint32_t>(d)));
  s.levels = 1;
  CHECK(build_surface_state(s, ArrayView<uint32_t>(d)));
  CHECK(fv(v, r::kMipCountLod) == 0);
  // Y tiles: pitch a multiple of 128, address page aligned.
  s.tile = IclTile::Y;
  CHECK(!build_surface_state(s, ArrayView<uint32_t>(d)));
  s.pitch = 1280;
  CHECK(build_surface_state(s, ArrayView<uint32_t>(d)));
  CHECK(fv(v, r::kTileMode) == r::kTileMode_Ymajor);
  // Refusals.
  IclSurface bad = s;
  bad.format = 0x1FF;   // not a format
  CHECK(!build_surface_state(bad, ArrayView<uint32_t>(d)));
  bad = s;
  bad.width = 0;
  CHECK(!build_surface_state(bad, ArrayView<uint32_t>(d)));
  CHECK(!build_surface_state(s, ArrayView<uint32_t>(d, 15)));
  build_null_surface_state(ArrayView<uint32_t>(d));
  CHECK(fv(v, r::kSurfaceType) == r::kSurfaceType_SurftypeNull && d[8] == 0);
  uint32_t entry = 0;
  CHECK(build_binding_entry(0x1240, &entry) && entry == 0x1240);
  CHECK(!build_binding_entry(0x1244, &entry));

  IclConstants k;
  k.vs_address = 0x300000;
  k.vs_length = 2;
  k.mocs = 4;
  IntelMemCommandWriter w = writer();
  CHECK(emit_constants_and_binding_tables(w, k, 0x40, 0x80) == MemStatus::Ok);
  // Wa_1604061319: the five constant packets before each pointer packet.
  const ArrayView<const uint32_t> s2 = w.written();
  CHECK(w.count() == 2 * (5 * c::gfx3dstate_constant_vs::kLength + 2));
  const auto vs = EXPECT(s2, 0, gfx3dstate_constant_vs);
  CHECK(vs[1] == 2 && vs[3] == 0x300000 && vs[4] == 0);
  CHECK(fv(vs, c::gfx3dstate_constant_vs::kMocs) == 4);
  EXPECT(s2, 11, gfx3dstate_constant_hs);
  EXPECT(s2, 22, gfx3dstate_constant_ds);
  EXPECT(s2, 33, gfx3dstate_constant_gs);
  const auto ps = EXPECT(s2, 44, gfx3dstate_constant_ps);
  CHECK(ps[1] == 0 && ps[3] == 0);
  const auto vp = EXPECT(s2, 55, gfx3dstate_binding_table_pointers_vs);
  CHECK(vp[1] == 0x40);
  const auto pp = EXPECT(s2, 57 + 55, gfx3dstate_binding_table_pointers_ps);
  CHECK(pp[1] == 0x80);
  IclConstants bad_k = k;
  bad_k.vs_address = 0;
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_constants_and_binding_tables(w2, bad_k, 0x40, 0x80) == MemStatus::BadArgument && untouched());
  CHECK(emit_constants_and_binding_tables(w2, k, 0x10000, 0x80) == MemStatus::BadArgument && untouched());
  IntelMemCommandWriter w3 = writer(100);
  CHECK(emit_constants_and_binding_tables(w3, k, 0x40, 0x80) == MemStatus::NoSpace && untouched());
}

static void test_samplers() {
  IclSampler s;
  s.linear_min = s.linear_mag = true;
  s.mip = st::sampler_state::kMipModeFilter_Linear;
  s.address_u = enums::texture_coordinate_mode::kWrap;
  s.address_v = enums::texture_coordinate_mode::kClamp;
  s.address_w = enums::texture_coordinate_mode::kClampBorder;
  s.min_lod = 1.5f;
  s.max_lod = 10.0f;
  s.lod_bias = -2.5f;
  s.border_offset = 0x1C0;
  uint32_t d[4];
  CHECK(build_sampler(s, ArrayView<uint32_t>(d)));
  namespace m = st::sampler_state;
  const ArrayView<const uint32_t> v(d, 4);
  CHECK(fv(v, m::kMinModeFilter) == m::kMinModeFilter_Linear && fv(v, m::kMagModeFilter) == m::kMagModeFilter_Linear);
  CHECK(fv(v, m::kMipModeFilter) == m::kMipModeFilter_Linear);
  CHECK(fv(v, m::kMinLod) == 384 && fv(v, m::kMaxLod) == 2560);
  CHECK(fv(v, m::kTextureLodBias) == (static_cast<uint32_t>(-640) & 0x1FFF));
  CHECK(fv(v, m::kBorderColorPointer) == 0x1C0 >> 6);
  CHECK(fv(v, m::kTcxAddressControlMode) == enums::texture_coordinate_mode::kWrap);
  CHECK(fv(v, m::kTcyAddressControlMode) == enums::texture_coordinate_mode::kClamp);
  CHECK(fv(v, m::kTczAddressControlMode) == enums::texture_coordinate_mode::kClampBorder);
  CHECK(fv(v, m::kUAddressMinFilterRoundingEnable) == 1 && fv(v, m::kRAddressMagFilterRoundingEnable) == 1);
  s.linear_min = s.linear_mag = false;
  CHECK(build_sampler(s, ArrayView<uint32_t>(d)));
  CHECK(fv(v, m::kUAddressMinFilterRoundingEnable) == 0);
  // Refusals.
  IclSampler bad = s;
  bad.min_lod = 11.0f;
  CHECK(!build_sampler(bad, ArrayView<uint32_t>(d)));
  bad = s;
  bad.border_offset = 0x1C4;
  CHECK(!build_sampler(bad, ArrayView<uint32_t>(d)));
  bad = s;
  bad.address_u = 9;
  CHECK(!build_sampler(bad, ArrayView<uint32_t>(d)));
  bad = s;
  bad.lod_bias = __builtin_nanf("");
  CHECK(!build_sampler(bad, ArrayView<uint32_t>(d)));
  bad = s;
  bad.mip = 2;
  CHECK(!build_sampler(bad, ArrayView<uint32_t>(d)));
  CHECK(!build_sampler(s, ArrayView<uint32_t>(d, 3)));
  const float rgba[4] = {1.0f, 0.0f, 0.5f, 1.0f};
  CHECK(build_border_color(rgba, ArrayView<uint32_t>(d)));
  CHECK(d[0] == fbits(1.0f) && d[2] == fbits(0.5f));
  IntelMemCommandWriter w = writer();
  CHECK(emit_ps_samplers(w, 0x2E0) == MemStatus::Ok && w.count() == 2);
  CHECK(fv(EXPECT(w.written(), 0, gfx3dstate_sampler_state_pointers_ps), c::gfx3dstate_sampler_state_pointers_ps::kPointerToPsSamplerState) ==
        0x2E0 >> 5);
  IntelMemCommandWriter w2 = writer();
  CHECK(emit_ps_samplers(w2, 0x2E4) == MemStatus::BadArgument && untouched());
}

static void test_vertex_fetch() {
  const IclVertexBuffer vb[2] = {{0, 0x400000, 4096, 16, 4}, {3, 0x500000, 64, 0, 4}};
  IntelMemCommandWriter w = writer();
  CHECK(emit_vertex_buffers(w, ArrayView<const IclVertexBuffer>(vb)) == MemStatus::Ok);
  CHECK(w.count() == 9);
  const ArrayView<const uint32_t> s = w.written();
  CHECK((s[0] & 0xFFFF0000u) == c::gfx3dstate_vertex_buffers::kHeader && (s[0] & 0xFF) == 7);
  namespace b = st::vertex_buffer_state;
  const auto e0 = s.subview(1, 4), e1 = s.subview(5, 4);
  CHECK(fv(e0, b::kVertexBufferIndex) == 0 && fv(e0, b::kBufferPitch) == 16 && fv(e0, b::kBufferStartingAddress) == 0x400000);
  CHECK(fv(e0, b::kBufferSize) == 4096 && fv(e0, b::kAddressModifyEnable) == 1 && fv(e0, b::kMocs) == 4);
  CHECK(fv(e1, b::kVertexBufferIndex) == 3 && fv(e1, b::kBufferPitch) == 0 && fv(e1, b::kNullVertexBuffer) == 0);
  const IclVertexBuffer badvb[1] = {{33, 0x400000, 16, 16, 4}};
  IntelMemCommandWriter w1 = writer();
  CHECK(emit_vertex_buffers(w1, ArrayView<const IclVertexBuffer>(badvb)) == MemStatus::BadArgument && untouched());
  CHECK(emit_vertex_buffers(w1, ArrayView<const IclVertexBuffer>()) == MemStatus::BadArgument && untouched());
  IntelMemCommandWriter w2 = writer(8);
  CHECK(emit_vertex_buffers(w2, ArrayView<const IclVertexBuffer>(vb)) == MemStatus::NoSpace && untouched());

  namespace vc = enums::gfx3d_vertex_component_control;
  IclVertexElement el[2];
  el[0].buffer = 0;
  el[0].format = format::kR32G32_FLOAT;
  el[0].offset = 8;
  el[0].components[0] = vc::kStoreSrc;
  el[0].components[1] = vc::kStoreSrc;
  el[0].components[2] = vc::kStore0;
  el[0].components[3] = vc::kStore1Fp;
  el[1].valid = false;
  el[1].per_instance = true;
  el[1].step_rate = 3;
  for (uint32_t& comp : el[1].components) comp = vc::kStore0;
  IntelMemCommandWriter w3 = writer();
  CHECK(emit_vertex_elements(w3, ArrayView<const IclVertexElement>(el)) == MemStatus::Ok);
  const ArrayView<const uint32_t> s3 = w3.written();
  CHECK(w3.count() == 5 + 2 * c::gfx3dstate_vf_instancing::kLength);
  CHECK((s3[0] & 0xFFFF0000u) == c::gfx3dstate_vertex_elements::kHeader && (s3[0] & 0xFF) == 3);
  namespace ve = st::vertex_element_state;
  const auto ve0 = s3.subview(1, 2);
  CHECK(fv(ve0, ve::kValid) == 1 && fv(ve0, ve::kSourceElementFormat) == format::kR32G32_FLOAT && fv(ve0, ve::kSourceElementOffset) == 8);
  CHECK(fv(ve0, ve::kComponent0Control) == vc::kStoreSrc && fv(ve0, ve::kComponent3Control) == vc::kStore1Fp);
  const auto i0 = EXPECT(s3, 5, gfx3dstate_vf_instancing);
  CHECK(fv(i0, c::gfx3dstate_vf_instancing::kVertexElementIndex) == 0 && fv(i0, c::gfx3dstate_vf_instancing::kInstancingEnable) == 0);
  const auto i1 = EXPECT(s3, 8, gfx3dstate_vf_instancing);
  CHECK(fv(i1, c::gfx3dstate_vf_instancing::kVertexElementIndex) == 1 && fv(i1, c::gfx3dstate_vf_instancing::kInstancingEnable) == 1);
  CHECK(fv(i1, c::gfx3dstate_vf_instancing::kInstanceDataStepRate) == 3);
  // Refusals: a source component without a source, a format the VF cannot read, a step rate of 0.
  IclVertexElement bad = el[1];
  bad.components[0] = vc::kStoreSrc;
  IntelMemCommandWriter w4 = writer();
  CHECK(emit_vertex_elements(w4, ArrayView<const IclVertexElement>(&bad, 1)) == MemStatus::BadArgument && untouched());
  bad = el[0];
  bad.format = format::kB8G8R8X8_UNORM;
  CHECK(emit_vertex_elements(w4, ArrayView<const IclVertexElement>(&bad, 1)) == MemStatus::BadArgument && untouched());
  bad = el[1];
  bad.step_rate = 0;
  CHECK(emit_vertex_elements(w4, ArrayView<const IclVertexElement>(&bad, 1)) == MemStatus::BadArgument && untouched());

  IntelMemCommandWriter w5 = writer();
  CHECK(emit_sgvs(w5, 2, 0, 1) == MemStatus::Ok);
  const auto sg = EXPECT(w5.written(), 0, gfx3dstate_vf_sgvs);
  CHECK(fv(sg, c::gfx3dstate_vf_sgvs::kVertexidEnable) == 1 && fv(sg, c::gfx3dstate_vf_sgvs::kVertexidElementOffset) == 2);
  CHECK(fv(sg, c::gfx3dstate_vf_sgvs::kInstanceidEnable) == 1 && fv(sg, c::gfx3dstate_vf_sgvs::kInstanceidComponentNumber) == 1);
  IntelMemCommandWriter w6 = writer();
  CHECK(emit_sgvs(w6, 0, kSgvNone, kSgvNone) == MemStatus::Ok && w6.written()[1] == 0);
  CHECK(emit_sgvs(w6, 0, 4, kSgvNone) == MemStatus::BadArgument);

  IntelMemCommandWriter w7 = writer();
  CHECK(emit_index_buffer(w7, 0x600000, 600, false, 4) == MemStatus::Ok);
  const auto ib = EXPECT(w7.written(), 0, gfx3dstate_index_buffer);
  CHECK(fv(ib, c::gfx3dstate_index_buffer::kIndexFormat) == c::gfx3dstate_index_buffer::kIndexFormat_Word);
  CHECK(fv(ib, c::gfx3dstate_index_buffer::kBufferStartingAddress) == 0x600000 && fv(ib, c::gfx3dstate_index_buffer::kBufferSize) == 600);
  IntelMemCommandWriter w8 = writer();
  CHECK(emit_index_buffer(w8, 0x600002, 600, true, 4) == MemStatus::BadArgument && untouched());
  CHECK(emit_index_buffer(w8, 0x600001, 600, false, 4) == MemStatus::BadArgument && untouched());

  IclDraw d;
  d.topology = enums::gfx3d_prim_topo_type::kTrilist;
  d.indexed = true;
  d.count = 36;
  d.first = 6;
  d.base_vertex = -4;
  d.instances = 2;
  d.first_instance = 1;
  IntelMemCommandWriter w9 = writer();
  CHECK(emit_draw(w9, d) == MemStatus::Ok);
  const auto t = EXPECT(w9.written(), 0, gfx3dstate_vf_topology);
  CHECK(fv(t, c::gfx3dstate_vf_topology::kPrimitiveTopologyType) == enums::gfx3d_prim_topo_type::kTrilist);
  const auto p = EXPECT(w9.written(), 2, gfx3dprimitive);
  CHECK(fv(p, c::gfx3dprimitive::kVertexAccessType) == c::gfx3dprimitive::kVertexAccessType_Random);
  CHECK(fv(p, c::gfx3dprimitive::kVertexCountPerInstance) == 36 && fv(p, c::gfx3dprimitive::kStartVertexLocation) == 6);
  CHECK(fv(p, c::gfx3dprimitive::kInstanceCount) == 2 && fv(p, c::gfx3dprimitive::kStartInstanceLocation) == 1);
  CHECK(fv(p, c::gfx3dprimitive::kBaseVertexLocation) == 0xFFFFFFFCu);
  d.instances = 0;
  IntelMemCommandWriter w10 = writer();
  CHECK(emit_draw(w10, d) == MemStatus::BadArgument && untouched());
}

static void test_static() {
  IntelMemCommandWriter w = writer();
  CHECK(emit_static_3d(w) == MemStatus::Ok);
  const ArrayView<const uint32_t> s = w.written();
  uint64_t at = 0;
  const auto ms = EXPECT(s, at, gfx3dstate_multisample);
  CHECK(fv(ms, c::gfx3dstate_multisample::kNumberOfMultisamples) == 0);
  at += c::gfx3dstate_multisample::kLength;
  const auto sm = EXPECT(s, at, gfx3dstate_sample_mask);
  CHECK(fv(sm, c::gfx3dstate_sample_mask::kSampleMask) == 1);
  at += c::gfx3dstate_sample_mask::kLength;
  EXPECT(s, at, gfx3dstate_vf);
  at += c::gfx3dstate_vf::kLength;
  CHECK(s[at] == (c::gfx3dstate_vf_statistics::kHeader | 1u));
  at += 1;
  EXPECT(s, at, gfx3dstate_wm_hz_op);
  at += c::gfx3dstate_wm_hz_op::kLength;
  EXPECT(s, at, gfx3dstate_aa_line_parameters);
  at += c::gfx3dstate_aa_line_parameters::kLength;
  EXPECT(s, at, gfx3dstate_wm_chromakey);
  at += c::gfx3dstate_wm_chromakey::kLength;
  CHECK(w.count() == at);
  IntelMemCommandWriter w2 = writer(static_cast<uint32_t>(at - 1));
  CHECK(emit_static_3d(w2) == MemStatus::NoSpace && untouched() && !w2.ok());
}

static void test_formats() {
  // The generated table is sorted and its look-up finds every entry; values outside it have no capabilities.
  for (uint32_t i = 1; i < format::kFormatCount; ++i) CHECK(format::kFormats[i - 1].value < format::kFormats[i].value);
  for (const format::FormatInfo& f : format::kFormats) CHECK(format::caps_of(f.value) == f.caps);
  CHECK(format::caps_of(0x1FF) == 0 && format::caps_of(0xFFFFFFFFu) == 0);
  CHECK((format::caps_of(format::kB8G8R8A8_UNORM) & format::kCapRenderTarget) != 0);
  CHECK((format::caps_of(format::kR32G32B32A32_FLOAT) & format::kCapVertex) != 0);
  CHECK((format::caps_of(format::kB8G8R8X8_UNORM) & format::kCapVertex) == 0);
}

int main() {
  test_urb();
  test_vs_ps();
  test_sbe();
  test_raster();
  test_viewport_scissor();
  test_blend();
  test_depth();
  test_surfaces();
  test_samplers();
  test_vertex_fetch();
  test_static();
  test_formats();
  if (g_failed == 0) printf("IntelIcl3dTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
