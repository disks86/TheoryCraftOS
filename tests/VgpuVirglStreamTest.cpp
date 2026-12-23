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

// The virgl command-stream encoder (VgpuVirglStream) of docs/Hardware/Virtual/VirtioGpu.md section 11 and the VirglProtocol companion:
// the header dword, SET_SUB_CTX at the start of every buffer, the 1024-dword transfer area with END_TRANSFERS, the empty-buffer rule, golden
// dwords of the typed commands (worked out here from the section 11 opcode table, not from the generated header), the shader packets with
// continuations, stream outputs and the BARRIER token rule, the capability gating, every shape and limit check, a full buffer, the
// validator (host rules 1-3) on every truncation and every bit flip of a finished buffer, and SUBMIT_3D through VgpuContexts against
// tests/FakeVgpuDevice.hpp (inline and from DMA memory, the double buffer, a submission that never completes).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglStream.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using S = VgpuVirglStatus;
using Fake = FakeVgpuDevice;

constexpr uint32_t hdr(uint32_t op, uint32_t obj, uint32_t len) { return op | (obj << 8) | (len << 16); }

// Capability bits (VirglCaps companion): TRANSFER 1<<17, TEXTURE_VIEW 1<<1, COPY_TRANSFER 1<<26, FB_NO_ATTACH 1<<8, COMPUTE 1<<7, ...
constexpr uint32_t kTransfer = 1u << 17, kTextureView = 1u << 1, kCopyTransfer = 1u << 26, kFbNoAttach = 1u << 8, kCompute = 1u << 7;
constexpr uint32_t kMinSamples = 1u << 2, kMemoryBarrier = 1u << 6, kTextureBarrier = 1u << 12, kQbo = 1u << 16, kTweaks = 1u << 28;
constexpr uint32_t kClearTexture = 1u << 30;
constexpr uint32_t kV2StringMarker = 1u << 4, kV2BothDirections = 1u << 7, kV2Meminfo = 1u << 3, kV2Untyped = 1u << 1;
constexpr uint32_t kV2Layout = 1u << 18, kV2Modifier = 1u << 19;
constexpr uint32_t kAll = kTransfer | kTextureView | kCopyTransfer | kFbNoAttach | kCompute | kMinSamples | kMemoryBarrier |
                          kTextureBarrier | kQbo | kTweaks | kClearTexture;
constexpr uint32_t kAllV2 = kV2StringMarker | kV2BothDirections | kV2Meminfo | kV2Untyped | kV2Layout | kV2Modifier;

VgpuVirglCaps make_caps(uint32_t bits, uint32_t bits_v2, uint32_t video = 0, uint32_t max_render_targets = 8, uint32_t feature_version = 0) {
  std::vector<uint8_t> b(1408, 0);
  auto put = [&](size_t o, uint32_t v) { memcpy(&b[o], &v, 4); };
  put(0x000, 2);
  put(0x118, max_render_targets);
  put(0x12c, 16);                  // max_viewports
  put(0x110, 4);                   // max_streamout_buffers
  put(0x164, 16);                  // max_vertex_attribs
  put(0x188, bits);
  put(0x2b0, bits_v2);
  put(0x2fc, 16);                  // max_texture_samplers
  put(0x358, video);
  put(0x22c, feature_version);    // host_feature_check_version
  VgpuVirglCaps caps;
  if (caps.parse(2, ConstByteView(b.data(), b.size())) != VgpuCapsetParse::Ok) ++g_failed;
  return caps;
}

std::vector<uint32_t> copy(ArrayView<const uint32_t> w) { return std::vector<uint32_t>(w.begin(), w.end()); }

// The normal part (after the transfer area, if any) of a finished buffer.
std::vector<uint32_t> normal(VgpuVirglStream& s) {
  const ArrayView<const uint32_t> w = s.finish(true);
  const uint32_t base = s.transfer_area() ? 1024 : 0;
  std::vector<uint32_t> out;
  for (uint64_t i = base; i < w.size(); ++i) out.push_back(w[i]);
  return out;
}

// The commands after SET_SUB_CTX.
std::vector<uint32_t> body(VgpuVirglStream& s) {
  std::vector<uint32_t> n = normal(s);
  if (n.size() < 2) return {};
  return std::vector<uint32_t>(n.begin() + 2, n.end());
}

void test_layout() {
  DmaArena memory;
  {
    const VgpuVirglCaps caps = make_caps(0, 0);
    VgpuVirglStream s(memory, caps, 7);
    CHECK(s.initialize() && !s.transfer_area() && s.empty());
    CHECK(s.finish(false).empty());   // nothing, no fence: not submitted
    const std::vector<uint32_t> w = copy(s.finish(true));
    CHECK(w.size() == 2 && w[0] == hdr(28, 0, 1) && w[1] == 7);   // SET_SUB_CTX 7
    CHECK(s.queue_transfer(VgpuVirglTransfer()) == S::Unsupported);
    CHECK(s.set_sample_mask(0xffff) == S::Ok && !s.empty() && s.command_dwords() == 2);
    const std::vector<uint32_t> w2 = copy(s.finish(false));
    CHECK(w2.size() == 4 && w2[2] == hdr(24, 0, 1) && w2[3] == 0xffff);
    s.discard();
    CHECK(s.empty() && s.finish(false).empty());
  }
  {
    const VgpuVirglCaps caps = make_caps(kTransfer, 0);
    VgpuVirglStream s(memory, caps, 3);
    CHECK(s.initialize() && s.transfer_area());
    std::vector<uint32_t> w = copy(s.finish(true));
    CHECK(w.size() == 1026 && w[0] == hdr(44, 0, 1023) && w[1024] == hdr(28, 0, 1) && w[1025] == 3);
    CHECK(VgpuVirglStream::check(ArrayView<const uint32_t>(w.data(), w.size())).ok);
    // One transfer: TRANSFER3D at dword 0, END_TRANSFERS covering the rest of the area.
    VgpuVirglTransfer t;
    t.resource = 9;
    t.level = 0;
    t.usage = 2;
    t.stride = 256;
    t.box = {1, 2, 0, 64, 32, 1};
    t.offset = 0x400;
    CHECK(s.queue_transfer(t) == S::Ok && !s.empty() && s.transfers() == 1);
    CHECK(s.finish(false).size() == 1026);   // transfers alone are submitted
    w = copy(s.finish(false));
    const uint32_t want[14] = {hdr(43, 0, 13), 9, 0, 2, 256, 0, 1, 2, 0, 64, 32, 1, 0x400, 1};
    CHECK(memcmp(w.data(), want, sizeof(want)) == 0);
    CHECK(w[14] == hdr(44, 0, 1024 - 14 - 1));
    // From the host.
    t.to_host = false;
    CHECK(s.queue_transfer(t) == S::Ok);
    w = copy(s.finish(false));
    CHECK(w[14] == hdr(43, 0, 13) && w[27] == 2 && w[28] == hdr(44, 0, 1024 - 28 - 1));
    // Up to 73 transfers fit (1022 dwords); then END_TRANSFERS with length 1; the 74th does not fit.
    s.discard();
    uint32_t queued = 0;
    while (s.queue_transfer(t) == S::Ok) ++queued;
    CHECK(queued == 73 && s.queue_transfer(t) == S::Full);
    w = copy(s.finish(false));
    CHECK(w.size() == 1026 && w[1022] == hdr(44, 0, 1) && w[1023] == 0);
    CHECK(VgpuVirglStream::check(ArrayView<const uint32_t>(w.data(), w.size())).ok);
    CHECK(VgpuVirglStream::check(ArrayView<const uint32_t>(w.data(), w.size())).commands == 75);
    // Stride and layer-stride rules (section 11): an explicit stride only at level 0 with depth 1, never a layer stride.
    s.discard();
    VgpuVirglTransfer bad = t;
    bad.layer_stride = 4096;
    CHECK(s.queue_transfer(bad) == S::BadArgument);
    bad = t;
    bad.level = 1;
    CHECK(s.queue_transfer(bad) == S::BadArgument);
    bad.stride = 0;
    CHECK(s.queue_transfer(bad) == S::Ok);
    bad = t;
    bad.box.d = 2;
    CHECK(s.queue_transfer(bad) == S::BadArgument);
    bad = t;
    bad.resource = 0;
    CHECK(s.queue_transfer(bad) == S::BadArgument);
    bad = t;
    bad.box.w = 0;
    CHECK(s.queue_transfer(bad) == S::BadArgument);
  }
  // Allocation failure.
  for (uint32_t n = 0; n < 3; ++n) {
    const VgpuVirglCaps caps = make_caps(0, 0);
    VgpuVirglStream s(memory, caps, 1);
    memory.fail_after(n);
    const bool ok = s.initialize();
    memory.fail_after(~0u);
    CHECK(ok == (n >= 2));
    if (!ok) {
      CHECK(s.set_sample_mask(1) == S::NotReady && s.finish(true).empty());
      CHECK(memory.live_device_allocations() == 0);
    }
  }
}

void test_commands() {
  DmaArena memory;
  const VgpuVirglCaps caps = make_caps(kAll, kAllV2, 1);
  VgpuVirglStream s(memory, caps, 1);
  CHECK(s.initialize());

  // Objects.
  CHECK(s.create_surface(5, 9, 2, 1, 0, 3) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(1, 8, 5), 5, 9, 2, 1, 0x30000}));
  s.discard();
  CHECK(s.create_surface(5, 9, 2, 0, 0, 0, 4) == S::Ok);   // MSAA surface: object 11, 6 dwords
  CHECK(body(s) == (std::vector<uint32_t>{hdr(1, 11, 6), 5, 9, 2, 0, 0, 4}));
  s.discard();
  CHECK(s.create_surface(0, 9, 2, 0, 0, 0) == S::BadArgument && s.create_surface(5, 0, 2, 0, 0, 0) == S::BadArgument);
  CHECK(s.create_surface(5, 9, 0, 0, 0, 0) == S::BadArgument && s.create_surface(5, 9, 485, 0, 0, 0) == S::BadArgument);
  CHECK(s.create_surface(5, 9, 2, 0, 3, 1) == S::BadArgument && s.create_surface(5, 9, 2, 0, 0, 0x10000) == S::BadArgument);
  CHECK(s.empty());

  VgpuVirglSamplerView v;
  v.handle = 6;
  v.resource = 9;
  v.format = 1;
  v.target = 2;
  v.first_layer = 0;
  v.last_layer = 5;
  v.first_level = 1;
  v.last_level = 3;
  CHECK(s.create_sampler_view(v) == S::Ok);
  const uint32_t swizzle = 0 | (1 << 3) | (2 << 6) | (3 << 9);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(1, 6, 6), 6, 9, 1 | (2u << 24), 0x50000, 1 | (3 << 8), swizzle}));
  s.discard();
  v.buffer = true;
  v.first_element = 4;
  v.last_element = 99;
  CHECK(s.create_sampler_view(v) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(1, 6, 6), 6, 9, 1 | (2u << 24), 4, 99, swizzle}));
  s.discard();
  v.first_element = 100;
  CHECK(s.create_sampler_view(v) == S::BadArgument);
  v.buffer = false;
  v.first_level = 4;
  CHECK(s.create_sampler_view(v) == S::BadArgument);
  v.first_level = 0;
  v.swizzle_a = 8;
  CHECK(s.create_sampler_view(v) == S::BadArgument);
  {
    // Without TEXTURE_VIEW only the format goes in that dword.
    const VgpuVirglCaps plain = make_caps(0, 0);
    VgpuVirglStream p(memory, plain, 1);
    CHECK(p.initialize());
    v.swizzle_a = 3;
    CHECK(p.create_sampler_view(v) == S::Ok);
    CHECK(body(p)[3] == 1);
  }

  const VgpuVirglVertexElement elements[2] = {{0, 0, 0, 31}, {12, 1, 1, 30}};
  CHECK(s.create_vertex_elements(4, ArrayView<const VgpuVirglVertexElement>(elements, 2)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(1, 5, 9), 4, 0, 0, 0, 31, 12, 1, 1, 30}));
  s.discard();
  std::vector<VgpuVirglVertexElement> many(17);
  CHECK(s.create_vertex_elements(4, ArrayView<const VgpuVirglVertexElement>(many.data(), many.size())) == S::BadArgument);   // above 16

  const uint32_t blend[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  CHECK(s.create_object(1, 2, ArrayView<const uint32_t>(blend, 10)) == S::Ok);   // BLEND: 11 dwords
  CHECK(s.create_object(1, 2, ArrayView<const uint32_t>(blend, 9)) == S::BadArgument);
  CHECK(s.create_object(2, 2, ArrayView<const uint32_t>(blend, 8)) == S::Ok);    // RASTERIZER: 9
  CHECK(s.create_object(3, 2, ArrayView<const uint32_t>(blend, 4)) == S::Ok);    // DSA: 5
  CHECK(s.create_object(7, 2, ArrayView<const uint32_t>(blend, 8)) == S::Ok);    // SAMPLER_STATE: 9
  CHECK(s.create_object(9, 2, ArrayView<const uint32_t>(blend, 3)) == S::Ok);    // QUERY: 4
  CHECK(s.create_object(10, 2, ArrayView<const uint32_t>(blend, 3)) == S::Ok);   // STREAMOUT_TARGET: 4
  CHECK(s.create_object(8, 2, ArrayView<const uint32_t>(blend, 4)) == S::BadArgument);   // SURFACE: typed only
  CHECK(s.create_object(1, 0, ArrayView<const uint32_t>(blend, 10)) == S::BadArgument);
  CHECK(s.bind_object(1, 2) == S::Ok && s.destroy_object(1, 2) == S::Ok);
  CHECK(s.bind_object(0, 2) == S::BadArgument && s.bind_object(12, 2) == S::BadArgument && s.destroy_object(3, 0) == S::BadArgument);
  std::vector<uint32_t> b = body(s);
  CHECK(b.size() == 12 + 10 + 6 + 10 + 5 + 5 + 4);
  CHECK(b[0] == hdr(1, 1, 11) && b[1] == 2 && b[2] == 1 && b[12] == hdr(1, 2, 9) && b[22] == hdr(1, 3, 5));
  CHECK(b[b.size() - 4] == hdr(2, 1, 1) && b[b.size() - 2] == hdr(3, 1, 1) && b.back() == 2);
  s.discard();

  // State.
  const uint32_t cbufs[3] = {11, 12, 13};
  CHECK(s.set_framebuffer_state(10, ArrayView<const uint32_t>(cbufs, 3)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(5, 0, 5), 3, 10, 11, 12, 13}));
  s.discard();
  const uint32_t nine[9] = {};
  CHECK(s.set_framebuffer_state(0, ArrayView<const uint32_t>(nine, 9)) == S::BadArgument);
  CHECK(s.set_framebuffer_state_no_attach(1920, 1080, 1, 4) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(38, 0, 2), 1920 | (1080u << 16), 1 | (4u << 16)}));
  s.discard();
  CHECK(s.set_framebuffer_state_no_attach(0x10000, 1, 1, 1) == S::BadArgument && s.set_framebuffer_state_no_attach(1, 1, 1, 256) == S::BadArgument);

  VgpuVirglViewport vp[2];
  for (uint32_t i = 0; i < 3; ++i) {
    vp[0].scale[i] = 0x10 + i;
    vp[0].translate[i] = 0x20 + i;
    vp[1].scale[i] = 0x30 + i;
    vp[1].translate[i] = 0x40 + i;
  }
  CHECK(s.set_viewport_states(1, ArrayView<const VgpuVirglViewport>(vp, 2)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(4, 0, 13), 1, 0x10, 0x11, 0x12, 0x20, 0x21, 0x22, 0x30, 0x31, 0x32, 0x40, 0x41, 0x42}));
  s.discard();
  CHECK(s.set_viewport_states(15, ArrayView<const VgpuVirglViewport>(vp, 2)) == S::BadArgument);
  CHECK(s.set_viewport_states(0, ArrayView<const VgpuVirglViewport>()) == S::BadArgument);

  const VgpuVirglScissor sc[1] = {{1, 2, 300, 400}};
  CHECK(s.set_scissor_states(0, ArrayView<const VgpuVirglScissor>(sc, 1)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(15, 0, 3), 0, 1 | (2u << 16), 300 | (400u << 16)}));
  s.discard();
  const VgpuVirglScissor wide[1] = {{0, 0, 0x10000, 1}};
  CHECK(s.set_scissor_states(0, ArrayView<const VgpuVirglScissor>(wide, 1)) == S::BadArgument);

  const VgpuVirglVertexBuffer vb[2] = {{16, 0, 3}, {8, 64, 4}};
  CHECK(s.set_vertex_buffers(ArrayView<const VgpuVirglVertexBuffer>(vb, 2)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(6, 0, 6), 16, 0, 3, 8, 64, 4}));
  s.discard();
  CHECK(s.set_index_buffer(0, 0, 0) == S::Ok && s.set_index_buffer(7, 2, 128) == S::Ok && s.set_index_buffer(7, 3, 0) == S::BadArgument);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(11, 0, 1), 0, hdr(11, 0, 3), 7, 2, 128}));
  s.discard();

  const uint32_t color[4] = {0x3f800000, 0, 0, 0x3f800000};
  CHECK(s.clear(7, color, 0x3ff0000000000000ull, 0x55) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(7, 0, 8), 7, 0x3f800000, 0, 0, 0x3f800000, 0, 0x3ff00000, 0x55}));
  s.discard();
  CHECK(s.clear_surface(1 | (2 << 1), 4, color, 10, 20, 30, 40) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(62, 0, 10), 5, 4, 0x3f800000, 0, 0, 0x3f800000, 10, 20, 30, 40}));
  s.discard();
  CHECK(s.clear_surface(0x10, 4, color, 0, 0, 1, 1) == S::BadArgument && s.clear_surface(0, 0, color, 0, 0, 1, 1) == S::BadArgument);
  const VgpuVirglBox box = {1, 2, 3, 4, 5, 6};
  CHECK(s.clear_texture(9, 1, box, color) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(47, 0, 12), 9, 1, 1, 2, 3, 4, 5, 6, 0x3f800000, 0, 0, 0x3f800000}));
  s.discard();

  VgpuVirglDraw d;
  d.start = 1;
  d.count = 3;
  d.mode = 4;
  d.instance_count = 2;
  d.max_index = 0xffffffff;
  CHECK(s.draw_vbo(d) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(8, 0, 12), 1, 3, 4, 0, 2, 0, 0, 0, 0, 0, 0xffffffff, 0}));
  s.discard();
  d.tess = true;
  d.vertices_per_patch = 3;
  d.drawid = 9;
  CHECK(s.draw_vbo(d) == S::Ok);
  b = body(s);
  CHECK(b.size() == 15 && b[0] == hdr(8, 0, 14) && b[13] == 3 && b[14] == 9);
  s.discard();
  d.indirect = true;
  CHECK(s.draw_vbo(d) == S::BadArgument);
  d.indirect_resource = 5;
  d.indirect_offset = 16;
  d.indirect_stride = 20;
  d.indirect_draw_count = 2;
  d.indirect_draw_count_offset = 4;
  d.indirect_draw_count_resource = 6;
  CHECK(s.draw_vbo(d) == S::Ok);
  b = body(s);
  CHECK(b.size() == 21 && b[0] == hdr(8, 0, 20) && b[15] == 5 && b[16] == 16 && b[17] == 20 && b[18] == 2 && b[19] == 4 && b[20] == 6);
  s.discard();

  VgpuVirglBlit bl;
  bl.mask = 0xf;
  bl.filter = 1;
  bl.scissor_enable = true;
  bl.alpha_blend = true;
  bl.scissor = {1, 2, 3, 4};
  bl.dst = {10, 0, 2, {0, 0, 0, 64, 32, 1}};
  bl.src = {11, 1, 1, {5, 6, 0, 64, 32, 1}};
  CHECK(s.blit(bl) == S::Ok);
  const uint32_t s0 = 0xf | (1u << 8) | (1u << 10) | (1u << 12);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(16, 0, 21), s0, 1 | (2u << 16), 3 | (4u << 16), 10, 0, 2, 0, 0, 0, 64, 32, 1, 11, 1, 1, 5, 6, 0, 64,
                                          32, 1}));
  s.discard();
  bl.filter = 4;
  CHECK(s.blit(bl) == S::BadArgument);
  CHECK(s.resource_copy_region(1, 0, 2, 3, 4, 5, 1, box) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(17, 0, 13), 1, 0, 2, 3, 4, 5, 1, 1, 2, 3, 4, 5, 6}));
  s.discard();

  const uint32_t views[2] = {6, 7};
  CHECK(s.set_sampler_views(1, 2, ArrayView<const uint32_t>(views, 2)) == S::Ok);
  CHECK(s.bind_sampler_states(0, 0, ArrayView<const uint32_t>(views, 2)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(10, 0, 4), 1, 2, 6, 7, hdr(18, 0, 4), 0, 0, 6, 7}));
  s.discard();
  CHECK(s.set_sampler_views(6, 0, ArrayView<const uint32_t>(views, 2)) == S::BadArgument);   // stage above COMPUTE
  CHECK(s.set_sampler_views(0, 31, ArrayView<const uint32_t>(views, 2)) == S::BadArgument);
  CHECK(s.bind_sampler_states(0, 15, ArrayView<const uint32_t>(views, 2)) == S::BadArgument);   // the host reports 16 samplers
  const uint32_t constants[3] = {1, 2, 3};
  CHECK(s.set_constant_buffer(1, 0, ArrayView<const uint32_t>(constants, 3)) == S::Ok);
  CHECK(s.set_uniform_buffer(2, 1, 256, 64, 9) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(12, 0, 5), 1, 0, 1, 2, 3, hdr(27, 0, 5), 2, 1, 256, 64, 9}));
  s.discard();
  CHECK(s.set_uniform_buffer(7, 1, 0, 0, 0) == S::BadArgument);
  CHECK(s.set_stencil_ref(0x12, 0x34) == S::Ok && s.set_stencil_ref(0x100, 0) == S::BadArgument);
  CHECK(s.set_blend_color(color) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(13, 0, 1), 0x3412, hdr(14, 0, 4), 0x3f800000, 0, 0, 0x3f800000}));
  s.discard();

  // Queries, render condition, streamout, shaders' binding.
  CHECK(s.begin_query(3) == S::Ok && s.end_query(3) == S::Ok && s.get_query_result(3, true) == S::Ok && s.get_query_result(0, true) == S::BadArgument);
  CHECK(s.get_query_result_qbo(3, 8, false, 1, 16, -1) == S::Ok);
  CHECK(s.set_render_condition(3, 1, 2) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(19, 0, 1), 3, hdr(20, 0, 1), 3, hdr(21, 0, 2), 3, 1, hdr(42, 0, 6), 3, 8, 0, 1, 16, 0xffffffff,
                                          hdr(26, 0, 3), 3, 1, 2}));
  s.discard();
  const uint32_t targets[5] = {1, 2, 3, 4, 5};
  CHECK(s.set_streamout_targets(1, ArrayView<const uint32_t>(targets, 2)) == S::Ok);
  CHECK(s.set_streamout_targets(0, ArrayView<const uint32_t>(targets, 5)) == S::BadArgument);
  CHECK(s.bind_shader(4, 1) == S::Ok && s.bind_shader(4, 6) == S::BadArgument);
  const uint32_t links[6] = {1, 2, 0, 0, 0, 0};
  CHECK(s.link_shader(links) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(25, 0, 3), 1, 1, 2, hdr(31, 0, 2), 4, 1, hdr(52, 0, 6), 1, 2, 0, 0, 0, 0}));
  s.discard();

  // Compute, barriers, buffers, images.
  const uint32_t block[3] = {8, 8, 1}, grid[3] = {4, 2, 1};
  CHECK(s.launch_grid(block, grid, 0, 0) == S::Ok && s.memory_barrier(0xff) == S::Ok && s.texture_barrier(1) == S::Ok);
  CHECK(s.set_min_samples(4) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(37, 0, 8), 8, 8, 1, 4, 2, 1, 0, 0, hdr(36, 0, 1), 0xff, hdr(39, 0, 1), 1, hdr(33, 0, 1), 4}));
  s.discard();
  const VgpuVirglBufferBinding bufs[2] = {{0, 64, 5}, {64, 32, 6}};
  CHECK(s.set_shader_buffers(5, 1, ArrayView<const VgpuVirglBufferBinding>(bufs, 2)) == S::Ok);
  CHECK(s.set_atomic_buffers(0, ArrayView<const VgpuVirglBufferBinding>(bufs, 1)) == S::Ok);
  const VgpuVirglImage images[2] = {{2, 3, 0x10000, 1, 9}, {7, 7, 7, 7, 0}};
  CHECK(s.set_shader_images(1, 0, ArrayView<const VgpuVirglImage>(images, 2)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(34, 0, 8), 5, 1, 0, 64, 5, 64, 32, 6, hdr(40, 0, 4), 0, 0, 64, 5, hdr(35, 0, 12), 1, 0, 2, 3,
                                          0x10000, 1, 9, 0, 0, 0, 0, 0}));
  s.discard();
  CHECK(s.set_shader_buffers(1, 31, ArrayView<const VgpuVirglBufferBinding>(bufs, 2)) == S::BadArgument);
  CHECK(s.set_shader_images(9, 0, ArrayView<const VgpuVirglImage>(images, 1)) == S::BadArgument);

  // Clip, stipple, tess.
  uint32_t planes[32], pattern[32];
  for (uint32_t i = 0; i < 32; ++i) planes[i] = pattern[i] = i;
  CHECK(s.set_clip_state(planes) == S::Ok && s.set_polygon_stipple(pattern) == S::Ok);
  const uint32_t outer[4] = {1, 2, 3, 4}, inner[2] = {5, 6};
  CHECK(s.set_tess_state(outer, inner) == S::Ok);
  b = body(s);
  CHECK(b.size() == 33 + 33 + 7 && b[0] == hdr(23, 0, 32) && b[32] == 31 && b[33] == hdr(22, 0, 32) && b[66] == hdr(32, 0, 6) && b[72] == 6);
  s.discard();

  // Strings: NUL-padded dwords; the marker carries its byte length.
  CHECK(s.emit_string_marker("hello") == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(51, 0, 3), 5, 0x6c6c6568, 0x6f}));
  s.discard();
  CHECK(s.emit_string_marker("") == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(51, 0, 2), 0, 0}));
  s.discard();
  CHECK(s.set_debug_flags("bgra") == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(41, 0, 2), 0x61726762, 0}));   // the NUL needs a second dword
  s.discard();
  CHECK(s.set_tweaks(1, 3) == S::Ok && s.set_tweaks(3, 0) == S::BadArgument);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(46, 0, 2), 1, 3}));
  s.discard();

  // Copies, types, layouts.
  VgpuVirglTransfer ct;
  ct.resource = 4;
  ct.box = {0, 0, 0, 16, 16, 1};
  ct.source = 8;
  ct.offset = 512;
  ct.synchronized = true;
  CHECK(s.copy_transfer3d(ct) == S::Ok);
  ct.to_host = false;
  CHECK(s.copy_transfer3d(ct) == S::Ok);
  b = body(s);
  CHECK(b.size() == 30 && b[0] == hdr(45, 0, 14) && b[1] == 4 && b[12] == 8 && b[13] == 512 && b[14] == 1 && b[29] == 3);
  s.discard();
  ct.source = 0;
  CHECK(s.copy_transfer3d(ct) == S::BadArgument);
  const uint32_t strides[2] = {256, 128}, offsets[2] = {0, 65536};
  CHECK(s.pipe_resource_set_type(3, 1, 2, 64, 64, 0, 0x0100000000000002ull, ArrayView<const uint32_t>(strides, 2),
                                 ArrayView<const uint32_t>(offsets, 2)) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(49, 0, 12), 3, 1, 2, 64, 64, 0, 2, 0x01000000, 256, 0, 128, 65536}));
  s.discard();
  CHECK(s.pipe_resource_set_type(3, 1, 2, 64, 64, 0, 0, ArrayView<const uint32_t>(strides, 2), ArrayView<const uint32_t>(offsets, 1)) ==
        S::BadArgument);
  CHECK(s.get_memory_info(5) == S::Ok && s.get_pipe_resource_layout(6, 7) == S::Ok && s.query_gbm_format_modifier(8) == S::Ok);
  CHECK(s.get_pipe_resource_layout(0, 7) == S::BadArgument);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(50, 0, 1), 5, hdr(63, 0, 2), 6, 7, hdr(64, 0, 1), 8}));
  s.discard();
  CHECK(s.create_sub_ctx(2) == S::Ok && s.destroy_sub_ctx(2) == S::Ok);
  CHECK(body(s) == (std::vector<uint32_t>{hdr(29, 0, 1), 2, hdr(30, 0, 1), 2}));
  s.discard();

  // PIPE_RESOURCE_CREATE as a CREATE_BLOB stream.
  VgpuVirglPipeResource pr;
  pr.target = 2;
  pr.format = 1;
  pr.bind = 2;
  pr.width = 4096;
  pr.height = 1;
  pr.flags = 2;
  pr.blob_id = 77;
  uint32_t out[12] = {};
  CHECK(VgpuVirglStream::pipe_resource_create(pr, ArrayView<uint32_t>(out, 12)));
  const uint32_t want[12] = {hdr(48, 0, 11), 2, 1, 2, 4096, 1, 1, 1, 0, 0, 2, 77};
  CHECK(memcmp(out, want, sizeof(want)) == 0);
  CHECK(!VgpuVirglStream::pipe_resource_create(pr, ArrayView<uint32_t>(out, 11)));
  pr.blob_id = 0;
  CHECK(!VgpuVirglStream::pipe_resource_create(pr, ArrayView<uint32_t>(out, 12)));
}

void test_generic_and_gating() {
  DmaArena memory;
  {
    const VgpuVirglCaps caps = make_caps(kAll, kAllV2, 1);
    VgpuVirglStream s(memory, caps, 1);
    CHECK(s.initialize());
    const uint32_t p[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    auto cmd = [&](uint32_t op, uint32_t obj, uint32_t n) { return s.command(op, obj, ArrayView<const uint32_t>(p, n)); };
    CHECK(cmd(0, 0, 5) == S::Ok);                     // NOP: any payload
    CHECK(cmd(65, 0, 1) == S::BadArgument);           // opcode at MAX_COMMANDS
    CHECK(cmd(43, 0, 13) == S::BadArgument && cmd(44, 0, 0) == S::BadArgument && cmd(28, 0, 1) == S::BadArgument);   // the encoder's own
    CHECK(cmd(58, 0, 0) == S::BadArgument);           // DECODE_MACROBLOCK: no payload defined
    CHECK(cmd(24, 0, 2) == S::BadArgument && cmd(24, 1, 1) == S::BadArgument && cmd(24, 0, 1) == S::Ok);
    CHECK(cmd(1, 12, 4) == S::BadArgument && cmd(1, 0, 4) == S::BadArgument && cmd(1, 9, 4) == S::Ok);
    const uint32_t zero_handle[3] = {0, 1, 1};
    CHECK(s.command(1, 9, ArrayView<const uint32_t>(zero_handle, 3)) == S::BadArgument);
    const uint32_t fb_bad[3] = {2, 1, 1};   // nr_cbufs 2 but only one colour buffer handle
    CHECK(s.command(5, 0, ArrayView<const uint32_t>(fb_bad, 3)) == S::BadArgument);
    const uint32_t fb_ok[3] = {1, 1, 1};
    CHECK(s.command(5, 0, ArrayView<const uint32_t>(fb_ok, 3)) == S::Ok);
    const uint32_t ib_bad[3] = {0, 2, 0};
    CHECK(s.command(11, 0, ArrayView<const uint32_t>(ib_bad, 3)) == S::BadArgument);
    const uint32_t marker_bad[2] = {5, 0};
    CHECK(s.command(51, 0, ArrayView<const uint32_t>(marker_bad, 2)) == S::BadArgument);
    const uint32_t stage_bad[2] = {6, 0};
    CHECK(s.command(10, 0, ArrayView<const uint32_t>(stage_bad, 2)) == S::BadArgument);
    const uint32_t video[7] = {1, 2, 3, 4, 5, 6, 7};
    const uint32_t video8[8] = {1, 2, 3, 4, 5, 6, 7, 16};
    CHECK(s.command(53, 0, ArrayView<const uint32_t>(video, 7)) == S::Ok);   // the host reports video caps; feature version 0 < 14
    CHECK(s.command(53, 0, ArrayView<const uint32_t>(video8, 8)) == S::BadArgument);   // section 16: no maximum reference count
    CHECK(s.command(53, 0, ArrayView<const uint32_t>(video, 6)) == S::BadArgument);
    std::vector<uint32_t> huge(65533, 0);
    CHECK(s.command(0, 0, ArrayView<const uint32_t>(huge.data(), huge.size())) == S::BadArgument);
    huge.resize(65532);
    CHECK(s.command(0, 0, ArrayView<const uint32_t>(huge.data(), huge.size())) == S::Full);   // behind the commands above
    CHECK(VgpuVirglStream::check(s.finish(false)).ok);
    s.discard();
    CHECK(s.command(0, 0, ArrayView<const uint32_t>(huge.data(), huge.size())) == S::Ok);    // the largest command fits an empty buffer
    const ArrayView<const uint32_t> w = s.finish(false);
    CHECK(VgpuVirglStream::check(w).ok);
  }
  {
    {
      const VgpuVirglCaps v14 = make_caps(0, 0, 1, 8, 14);
      VgpuVirglStream s14(memory, v14, 1);
      CHECK(s14.initialize());
      const uint32_t v7[7] = {1, 2, 3, 4, 5, 6, 7}, v8[8] = {1, 2, 3, 4, 5, 6, 7, 16};
      CHECK(s14.command(53, 0, ArrayView<const uint32_t>(v8, 8)) == S::Ok && s14.command(53, 0, ArrayView<const uint32_t>(v7, 7)) == S::BadArgument);
    }
  }
  {
    // Every optional command refused without its capability (section 11 "Capabilities"); nothing enters the buffer.
    const VgpuVirglCaps caps = make_caps(0, 0, 0);
    VgpuVirglStream s(memory, caps, 1);
    CHECK(s.initialize());
    const uint32_t block[3] = {1, 1, 1};
    const uint32_t c4[4] = {};
    VgpuVirglTransfer ct;
    ct.resource = 1;
    ct.source = 2;
    ct.box = {0, 0, 0, 1, 1, 1};
    const uint32_t one[1] = {0};
    CHECK(s.set_min_samples(2) == S::Unsupported && s.memory_barrier(1) == S::Unsupported && s.texture_barrier(1) == S::Unsupported);
    CHECK(s.launch_grid(block, block, 0, 0) == S::Unsupported && s.set_framebuffer_state_no_attach(1, 1, 1, 1) == S::Unsupported);
    CHECK(s.get_query_result_qbo(1, 2, true, 0, 0, 0) == S::Unsupported && s.copy_transfer3d(ct) == S::Unsupported);
    CHECK(s.set_tweaks(0, 1) == S::Unsupported && s.clear_texture(1, 0, VgpuVirglBox{0, 0, 0, 1, 1, 1}, c4) == S::Unsupported);
    CHECK(s.pipe_resource_set_type(1, 1, 1, 1, 1, 0, 0, ArrayView<const uint32_t>(one, 1), ArrayView<const uint32_t>(one, 1)) ==
          S::Unsupported);
    CHECK(s.get_memory_info(1) == S::Unsupported && s.emit_string_marker("x") == S::Unsupported);
    CHECK(s.get_pipe_resource_layout(1, 2) == S::Unsupported && s.query_gbm_format_modifier(1) == S::Unsupported);
    const uint32_t video[2] = {1, 2};
    CHECK(s.command(57, 0, ArrayView<const uint32_t>(video, 2)) == S::Unsupported);   // no video caps
    CHECK(s.empty());
    // COPY_TRANSFER without BOTH_DIRECTIONS: only to the host.
    const VgpuVirglCaps copy_only = make_caps(kCopyTransfer, 0);
    VgpuVirglStream c(memory, copy_only, 1);
    CHECK(c.initialize());
    CHECK(c.copy_transfer3d(ct) == S::Ok);
    ct.to_host = false;
    CHECK(c.copy_transfer3d(ct) == S::Unsupported);
    // A host with 4 render targets.
    const VgpuVirglCaps four = make_caps(0, 0, 0, 4);
    VgpuVirglStream f(memory, four, 1);
    CHECK(f.initialize());
    const uint32_t cb[5] = {1, 2, 3, 4, 5};
    CHECK(f.set_framebuffer_state(0, ArrayView<const uint32_t>(cb, 4)) == S::Ok);
    CHECK(f.set_framebuffer_state(0, ArrayView<const uint32_t>(cb, 5)) == S::BadArgument);
  }
}

std::string tgsi_text(size_t bytes) {
  std::string t = "COMP\nDCL TEMP[0]\n  0: BARRIER\n  1: MOV TEMP[0], IMM[0]\nBARRIERX\n 2:BARRIER\n";
  while (t.size() < bytes) t += "  3: ADD TEMP[0], TEMP[0], IMM[0]\n";
  t.resize(bytes);
  return t;
}

void test_shaders() {
  CHECK(VgpuVirglStream::barrier_count("  0: BARRIER\n  1: MOV TEMP[0], IN[0]\nBARRIERX\n 2:BARRIER\nX BARRIER\n") == 2);
  CHECK(VgpuVirglStream::barrier_count("BARRIER") == 1 && VgpuVirglStream::barrier_count("") == 0 && VgpuVirglStream::barrier_count("BARRIE") == 0);
  DmaArena memory;
  const VgpuVirglCaps caps = make_caps(kAll, 0);
  VgpuVirglStream s(memory, caps, 1);
  CHECK(s.initialize());
  // A small vertex shader with two stream outputs.
  const VgpuVirglStreamOutput outputs[2] = {{1, 0, 4, 0, 0, 0}, {2, 1, 3, 1, 16, 1}};
  VgpuVirglShader sh;
  sh.handle = 12;
  sh.stage = 0;
  sh.num_tokens = 40;
  sh.text = "VERT\nEND\n";   // 9 bytes + NUL = 10 -> 3 dwords
  sh.strides[0] = 16;
  sh.strides[1] = 12;
  sh.outputs = ArrayView<const VgpuVirglStreamOutput>(outputs, 2);
  uint32_t sent = 0;
  CHECK(s.create_shader(sh, &sent) == S::Ok && sent == 10);
  std::vector<uint32_t> b = body(s);
  const uint32_t header = 5 + 2 * 2 + 4;   // VIRGL_OBJ_SHADER_HDR_SIZE(2)
  CHECK(b.size() == 1 + header + 3 && b[0] == hdr(1, 4, header + 3));
  CHECK(b[1] == 12 && b[2] == 0 && b[3] == 10 && b[4] == 40 && b[5] == 2 && b[6] == 16 && b[7] == 12 && b[8] == 0 && b[9] == 0);
  CHECK(b[10] == (1u | (0u << 8) | (4u << 10) | (0u << 13) | (0u << 16)) && b[11] == 0);
  CHECK(b[12] == (2u | (1u << 8) | (3u << 10) | (1u << 13) | (16u << 16)) && b[13] == 1);
  CHECK(b[14] == 0x54524556 && b[15] == 0x444e450a && b[16] == 0x0000000a);   // "VERT" "\nEND" "\n\0\0\0"
  CHECK(s.create_shader(sh, &sent) == S::Ok);   // already complete
  s.discard();
  // Compute: the shared-memory size in that dword, no stream outputs allowed; BARRIERs add tokens.
  const std::string text = tgsi_text(300);
  sh.stage = 5;
  sh.text = StringView(text.data(), text.size());
  sh.compute_shared_memory = 4096;
  sh.outputs = ArrayView<const VgpuVirglStreamOutput>(outputs, 1);
  sent = 0;
  CHECK(s.create_shader(sh, &sent) == S::BadArgument);
  sh.outputs = ArrayView<const VgpuVirglStreamOutput>();
  CHECK(s.create_shader(sh, &sent) == S::Ok && sent == 301);
  b = body(s);
  CHECK(b[0] == hdr(1, 4, 5 + 76) && b[2] == 5 && b[3] == 301 && b[4] == 40 + 2 && b[5] == 4096);
  s.discard();
  // A shader longer than one command: packets of at most 65532 dwords; continuations carry offset | bit 31 and an output count of 0.
  const std::string big = tgsi_text(300000);
  sh.stage = 1;
  sh.text = StringView(big.data(), big.size());
  sh.outputs = ArrayView<const VgpuVirglStreamOutput>(outputs, 2);
  sent = 0;
  std::vector<uint32_t> all;   // the concatenated text dwords of every packet
  uint32_t packets = 0, flushes = 0;
  for (;;) {
    const S r = s.create_shader(sh, &sent);
    CHECK(r == S::Ok || r == S::Full);
    const std::vector<uint32_t> n = body(s);
    size_t at = 0;
    while (at < n.size()) {
      const uint32_t len = n[at] >> 16;
      CHECK((n[at] & 0xffff) == hdr(1, 4, 0));
      const bool first = packets == 0;
      const uint32_t h = first ? header : 5;
      CHECK(n[at + 1] == 12 && n[at + 2] == 1);
      CHECK(first ? n[at + 3] == 300001 : (n[at + 3] & 0x80000000u) != 0 && (n[at + 3] & 0x7fffffffu) == all.size() * 4);
      CHECK(n[at + 5] == (first ? 2u : 0u));
      for (uint32_t i = h; i < len; ++i) all.push_back(n[at + 1 + i]);
      ++packets;
      at += 1 + len;
    }
    CHECK(VgpuVirglStream::check(s.finish(false)).ok);
    if (r == S::Ok) break;
    s.discard();   // stands in for a flush
    if (++flushes > 10) break;
  }
  CHECK(sent == 300001 && packets == 2 && flushes == 1);   // 65519 text dwords in the first packet (65532 - 13), the rest in the next buffer
  CHECK(all.size() == (300001 + 3) / 4);
  bool text_ok = all.size() * 4 >= big.size() + 1;
  for (size_t i = 0; text_ok && i <= big.size(); ++i) {
    const uint8_t byte = static_cast<uint8_t>(all[i / 4] >> (8 * (i % 4)));
    text_ok = byte == (i < big.size() ? static_cast<uint8_t>(big[i]) : 0);
  }
  CHECK(text_ok);
  s.discard();
  // Bad shaders.
  sh.handle = 0;
  sent = 0;
  CHECK(s.create_shader(sh, &sent) == S::BadArgument);
  sh.handle = 1;
  sh.stage = 6;
  CHECK(s.create_shader(sh, &sent) == S::BadArgument);
  sh.stage = 0;
  sent = 3;   // not a packet boundary
  CHECK(s.create_shader(sh, &sent) == S::BadArgument);
  VgpuVirglStreamOutput wrong[1] = {{1, 0, 5, 0, 0, 0}};   // five components
  sh.outputs = ArrayView<const VgpuVirglStreamOutput>(wrong, 1);
  sent = 0;
  CHECK(s.create_shader(sh, &sent) == S::BadArgument);
  CHECK(s.empty());
}

void test_full_and_validator() {
  DmaArena memory;
  const VgpuVirglCaps caps = make_caps(kTransfer, 0);
  VgpuVirglStream s(memory, caps, 2);
  CHECK(s.initialize());
  std::vector<uint32_t> constants(1000, 0x3f800000);
  uint32_t n = 0;
  while (s.set_constant_buffer(0, n % 8, ArrayView<const uint32_t>(constants.data(), constants.size())) == S::Ok) ++n;
  CHECK(n == 65);   // (65536 - 2) / 1003
  CHECK(s.set_constant_buffer(0, 0, ArrayView<const uint32_t>(constants.data(), constants.size())) == S::Full);
  // What still fits goes in.
  const uint32_t left = 65536 - 2 - 65 * 1003;
  std::vector<uint32_t> rest(left - 3, 7);
  CHECK(s.set_constant_buffer(0, 0, ArrayView<const uint32_t>(rest.data(), rest.size())) == S::Ok);
  CHECK(s.set_sample_mask(1) == S::Full);
  const std::vector<uint32_t> w = copy(s.finish(false));
  CHECK(w.size() == VgpuVirglStream::kMaxBufferDwords);
  const VgpuVirglCheck c = VgpuVirglStream::check(ArrayView<const uint32_t>(w.data(), w.size()));
  CHECK(c.ok && c.commands == 1 + 1 + 66);

  // The validator on a mixed buffer: every prefix ends at a command boundary or fails at the command it cuts; every bit flip is walked.
  s.discard();
  const uint32_t color[4] = {1, 2, 3, 4};
  VgpuVirglTransfer t;
  t.resource = 1;
  t.box = {0, 0, 0, 4, 4, 1};
  CHECK(s.queue_transfer(t) == S::Ok);
  CHECK(s.clear(1, color, 0, 0) == S::Ok && s.set_sample_mask(3) == S::Ok && s.emit_string_marker("") == S::Unsupported);
  CHECK(s.set_stencil_ref(1, 2) == S::Ok && s.bind_shader(3, 2) == S::Ok);
  std::vector<uint32_t> m = copy(s.finish(false));
  std::vector<uint32_t> small(m.begin(), m.begin() + 14);
  small.insert(small.end(), m.begin() + 1024, m.end());   // a buffer without the skip, for the walk
  CHECK(VgpuVirglStream::check(ArrayView<const uint32_t>(small.data(), small.size())).ok);
  std::vector<size_t> boundaries = {0, 14, 16, 25, 27, 29, 32};
  for (size_t len = 0; len <= small.size(); ++len) {
    const VgpuVirglCheck r = VgpuVirglStream::check(ArrayView<const uint32_t>(small.data(), len));
    bool boundary = false;
    for (size_t bnd : boundaries) boundary |= bnd == len;
    CHECK(r.ok == boundary);
  }
  for (size_t bit = 0; bit < small.size() * 32; ++bit) {
    std::vector<uint32_t> f = small;
    f[bit / 32] ^= 1u << (bit % 32);
    const VgpuVirglCheck r = VgpuVirglStream::check(ArrayView<const uint32_t>(f.data(), f.size()));
    CHECK(r.ok || r.bad_dword < f.size());
    if (!r.ok) continue;
    // An accepted flip changed only a payload value, or turned a command into a shape that is still valid.
    CHECK(r.commands >= 1);
  }
  // Bad streams.
  const uint32_t bad_op[2] = {hdr(65, 0, 0), 0};
  CHECK(!VgpuVirglStream::check(ArrayView<const uint32_t>(bad_op, 2)).ok);
  const uint32_t past_end[2] = {hdr(24, 0, 2), 0};
  CHECK(!VgpuVirglStream::check(ArrayView<const uint32_t>(past_end, 2)).ok);
  const uint32_t bad_shape[3] = {hdr(24, 0, 1), 0, hdr(7, 0, 0)};
  const VgpuVirglCheck r = VgpuVirglStream::check(ArrayView<const uint32_t>(bad_shape, 3));
  CHECK(!r.ok && r.commands == 1 && r.bad_dword == 2);
  const uint32_t bad_stage[3] = {hdr(31, 0, 2), 1, 9};
  CHECK(!VgpuVirglStream::check(ArrayView<const uint32_t>(bad_stage, 3)).ok);
  CHECK(VgpuVirglStream::check(ArrayView<const uint32_t>()).ok);
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  Optional<VgpuDevice> device;
  Optional<VgpuContexts> contexts;
  Rig() {
    fake.offered |= Fake::kVirgl | Fake::kContextInit;
    fake.capsets.push_back({2, 2, std::vector<uint8_t>(1408)});
  }
  bool start() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    device.emplace(mmio, s);
    if (mmio.probe() != VgpuMmioTransport::Probe::Ok || !device.value().start()) return false;
    contexts.emplace(device.value(), memory);
    return true;
  }
  VgpuContexts& ctx() { return contexts.value(); }
};

std::vector<uint32_t> stream_words(const Fake::Submit& sub) {
  std::vector<uint32_t> w(sub.stream.size() / 4);
  if (!w.empty()) memcpy(w.data(), sub.stream.data(), w.size() * 4);
  return w;
}

void test_flush() {
  Rig rig;
  CHECK(rig.start());
  uint32_t ctx = 0;
  CHECK(rig.ctx().create(VgpuContextParams(), &ctx) == VgpuStatus::Ok);
  const VgpuVirglCaps caps = make_caps(kTransfer, 0);
  VgpuVirglStream s(rig.memory, caps, 1);
  CHECK(s.initialize());
  S status = S::NotReady;
  VgpuStatus device = VgpuStatus::NotRunning;
  // Nothing to submit.
  CHECK(s.flush(rig.ctx(), ctx, -1, false, &status, &device) == 0 && status == S::Ok && rig.fake.submits().empty());
  // A fence wanted with nothing in the buffer: the transfer area and SET_SUB_CTX go (4104 bytes: more than the slot holds, from DMA).
  const uint64_t f0 = s.flush(rig.ctx(), ctx, -1, true, &status, &device);
  CHECK(f0 != 0 && status == S::Ok && device == VgpuStatus::Ok);
  CHECK(rig.ctx().wait(f0, 1'000'000) == VgpuStatus::Ok);
  std::vector<Fake::Submit> subs = rig.fake.submits();
  CHECK(subs.size() == 1 && subs[0].ctx == ctx && subs[0].stream.size() == 1026 * 4);
  if (subs.size() == 1) {
    const std::vector<uint32_t> w = stream_words(subs[0]);
    CHECK(w[0] == hdr(44, 0, 1023) && w[1024] == hdr(28, 0, 1) && w[1025] == 1);
  }
  CHECK(s.empty());
  // A transfer and a clear: submitted from the second buffer.
  VgpuVirglTransfer t;
  t.resource = 5;
  t.box = {0, 0, 0, 8, 8, 1};
  const uint32_t color[4] = {1, 2, 3, 4};
  CHECK(s.queue_transfer(t) == S::Ok && s.clear(1, color, 0, 0) == S::Ok);
  const std::vector<uint32_t> expected = copy(s.finish(false));
  const uint64_t f1 = s.flush(rig.ctx(), ctx, -1, false, &status, &device);
  CHECK(f1 > f0 && status == S::Ok);
  CHECK(rig.ctx().wait(f1, 1'000'000) == VgpuStatus::Ok);
  subs = rig.fake.submits();
  CHECK(subs.size() == 2 && stream_words(subs[1]) == expected);
  // A third flush returns to the first buffer (its submission is done).
  CHECK(s.set_sample_mask(1) == S::Ok);
  const uint64_t f2 = s.flush(rig.ctx(), ctx, -1, false, &status, &device);
  CHECK(f2 > f1 && status == S::Ok);
  CHECK(rig.ctx().wait(f2, 1'000'000) == VgpuStatus::Ok);
  // Without the transfer area a small buffer is copied into the request slot (inline).
  const VgpuVirglCaps plain = make_caps(0, 0);
  VgpuVirglStream p(rig.memory, plain, 4);
  CHECK(p.initialize());
  CHECK(p.set_sample_mask(9) == S::Ok);
  const uint64_t f3 = p.flush(rig.ctx(), ctx, -1, false, &status, &device);
  CHECK(f3 != 0 && status == S::Ok);
  CHECK(rig.ctx().wait(f3, 1'000'000) == VgpuStatus::Ok);
  subs = rig.fake.submits();
  CHECK(subs.size() == 4 && stream_words(subs[3]) == (std::vector<uint32_t>{hdr(28, 0, 1), 4, hdr(24, 0, 1), 9}));
  // A refused submission (no such context): the content stays for another try.
  CHECK(p.set_sample_mask(2) == S::Ok);
  CHECK(p.flush(rig.ctx(), 99, -1, false, &status, &device) == 0 && status == S::SubmitFailed && device == VgpuStatus::BadRequest);
  CHECK(!p.empty());
  CHECK(p.flush(rig.ctx(), ctx, -1, false, &status, &device) != 0 && status == S::Ok && p.empty());
  // Submissions that never complete: the encoder waits 5 s for the buffer it comes back to, then reports Busy and takes nothing until a
  // later flush gets the buffer back.
  rig.fake.drop = true;
  CHECK(s.set_sample_mask(1) == S::Ok);
  const uint64_t lost1 = s.flush(rig.ctx(), ctx, -1, false, &status, &device);
  CHECK(lost1 != 0 && status == S::Ok);   // the other buffer was free
  CHECK(s.set_sample_mask(1) == S::Ok);
  const uint64_t lost2 = s.flush(rig.ctx(), ctx, -1, false, &status, &device);
  CHECK(lost2 != 0 && status == S::Busy);
  CHECK(s.set_sample_mask(1) == S::NotReady && s.queue_transfer(t) == S::NotReady);
  CHECK(s.flush(rig.ctx(), ctx, -1, false, &status, &device) == 0 && status == S::Busy);
}

}  // namespace

int main() {
  test_layout();
  test_commands();
  test_generic_and_gating();
  test_shaders();
  test_full_and_validator();
  test_flush();
  if (g_failed) {
    printf("VgpuVirglStreamTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuVirglStreamTest: all passed\n");
  return 0;
}
