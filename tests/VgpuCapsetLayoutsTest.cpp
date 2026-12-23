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

// The capset layouts (VgpuCapsetLayouts) of docs/Hardware/Virtual/VirtioGpu.md sections 10 and 11 and the VirglCaps / NativeContext
// companions: union virgl_caps v1 and v2 (fields, capability bits, the format masks, the renderer string, video caps), the Venus capset
// (the requirements of section 10 step 2 and the extension mask), the DRM capset (msm, amdgpu, i915 parts, other context types), every
// truncated prefix and every single-bit flip, and the fetch helpers against tests/FakeVgpuDevice.hpp (capset 2 preferred over 1, at its
// max_version; Venus and DRM at version 0; data the layout refuses).
//
// The blobs are written here by hand at the offsets the companion tables give (typed in as numbers, not taken from the generated header),
// so a generator mistake shows up as a mismatch.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using R = VgpuCapsets::Result;

void put32(std::vector<uint8_t>& b, size_t o, uint32_t v) { memcpy(&b[o], &v, 4); }
void put64(std::vector<uint8_t>& b, size_t o, uint64_t v) { memcpy(&b[o], &v, 8); }
ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }
bool same(StringView a, const char* b) { return a.size() == strlen(b) && memcmp(a.data(), b, a.size()) == 0; }

// A virgl_caps_v2 blob (VirglCaps companion, struct virgl_caps_v2).
std::vector<uint8_t> virgl_v2() {
  std::vector<uint8_t> b(1408, 0);
  put32(b, 0x000, 2);              // max_version
  put32(b, 0x004 + 4, 1u << 3);    // sampler: format 35 (word 1 bit 3)
  put32(b, 0x044, 0x6);            // render: formats 1, 2
  put32(b, 0x084 + 60, 1u << 31);  // depthstencil: format 511
  put32(b, 0x0c4, 0x1);            // vertexbuffer: format 0 bit
  put32(b, 0x104, (1u << 24) | 1u);  // bset: indep_blend_enable, has_tessellation_shaders
  put32(b, 0x108, 450);            // glsl_level
  put32(b, 0x110, 4);              // max_streamout_buffers
  put32(b, 0x118, 8);              // max_render_targets
  put32(b, 0x11c, 4);              // max_samples
  put32(b, 0x12c, 16);             // max_viewports
  put32(b, 0x138, 0x42000000);     // max_aliased_point_size 32.0f
  put32(b, 0x164, 16);             // max_vertex_attribs
  put32(b, 0x188, (1u << 17) | (1u << 1));   // capability_bits: TRANSFER, TEXTURE_VIEW
  put32(b, 0x1e4, 16384);          // max_texture_2d_size
  put32(b, 0x22c, 21);             // host_feature_check_version
  put32(b, 0x230 + 8, 1u << 1);    // supported_readback_formats: format 65
  put32(b, 0x270, 1u << 2);        // scanout: format 2
  put32(b, 0x2b0, 1u << 7);        // capability_bits_v2: COPY_TRANSFER_BOTH_DIRECTIONS
  put32(b, 0x2b4, 4096);           // max_video_memory
  memcpy(&b[0x2b8], "virgl (test renderer)", 21);
  put32(b, 0x2fc, 16);             // max_texture_samplers
  put32(b, 0x300 + 4, 1u << 0);    // supported_multisample_formats: format 32
  put32(b, 0x358, 2);              // num_video_caps
  // video_caps[0]: profile 5, entrypoint 1, max_level 51, stacked 2; 4096x2304; format 0x30, 8160 macroblocks; npot, progressive, 3 layers.
  put32(b, 0x35c + 0, 5u | (1u << 8) | (51u << 16) | (2u << 24));
  put32(b, 0x35c + 4, 4096u | (2304u << 16));
  put32(b, 0x35c + 8, 0x30u | (8160u << 16));
  put32(b, 0x35c + 12, 1u | 2u | (3u << 4));
  put32(b, 0x35c + 16, 7u);        // video_caps[1].profile
  return b;
}

std::vector<uint8_t> v1_part() {
  std::vector<uint8_t> b = virgl_v2();
  b.resize(308);
  return b;
}

void test_virgl() {
  const std::vector<uint8_t> v2 = virgl_v2();
  VgpuVirglCaps caps;
  CHECK(caps.parse(2, view(v2)) == VgpuCapsetParse::Ok);
  CHECK(caps.capset_id() == 2 && caps.received() == 1408);
  CHECK(caps.max_version() == 2 && caps.glsl_level() == 450 && caps.max_render_targets() == 8 && caps.max_samples() == 4);
  CHECK(caps.max_viewports() == 16 && caps.max_streamout_buffers() == 4 && caps.max_vertex_attribs() == 16);
  CHECK(caps.max_texture_2d_size() == 16384 && caps.host_feature_check_version() == 21 && caps.max_video_memory() == 4096);
  CHECK(caps.float_bits(wire::virgl_caps::CapsV2::kMaxAliasedPointSize) == 0x42000000);
  CHECK(caps.bool_cap(wire::virgl_caps::CapsBoolSet1::kIndepBlendEnableField));
  CHECK(caps.bool_cap(wire::virgl_caps::CapsBoolSet1::kHasTessellationShadersField));
  CHECK(!caps.bool_cap(wire::virgl_caps::CapsBoolSet1::kHasFp64Field));
  CHECK(caps.has(wire::virgl_caps::kCapTransfer) && caps.has(wire::virgl_caps::kCapTextureView));
  CHECK(!caps.has(wire::virgl_caps::kCapCopyTransfer) && !caps.has(0));
  CHECK(caps.has_v2(wire::virgl_caps::kCapV2CopyTransferBothDirections) && !caps.has_v2(wire::virgl_caps::kCapV2Meminfo));
  using M = VgpuVirglCaps::Mask;
  CHECK(caps.format_supported(M::Sampler, 35) && !caps.format_supported(M::Sampler, 34));
  CHECK(caps.format_supported(M::Render, 1) && caps.format_supported(M::Render, 2) && !caps.format_supported(M::Render, 3));
  CHECK(caps.format_supported(M::DepthStencil, 511) && !caps.format_supported(M::DepthStencil, 512));
  CHECK(caps.format_supported(M::VertexBuffer, 0));
  CHECK(caps.format_supported(M::Readback, 65) && caps.format_supported(M::Scanout, 2) && caps.format_supported(M::Multisample, 32));
  CHECK(!caps.format_supported(static_cast<M>(7), 1));
  CHECK(same(caps.renderer(), "virgl (test renderer)"));
  CHECK(caps.u32(wire::virgl_caps::CapsV2::kMaxTextureSamplers) == 16);
  CHECK(caps.u32(1406) == 0 && caps.u32(1408) == 0 && caps.u32(~0u) == 0);   // outside the union
  CHECK(caps.video_caps_count() == 2);
  const Optional<VgpuVirglVideoCaps> video = caps.video_caps(0);
  CHECK(video.has_value());
  if (video.has_value()) {
    const VgpuVirglVideoCaps& v = *video.get();
    CHECK(v.profile == 5 && v.entrypoint == 1 && v.max_level == 51 && v.stacked_frames == 2);
    CHECK(v.max_width == 4096 && v.max_height == 2304 && v.preferred_format == 0x30 && v.max_macroblocks == 8160);
    CHECK(v.npot_texture && v.supports_progressive && !v.supports_interlaced && !v.prefers_interlaced && v.max_temporal_layers == 3);
  }
  CHECK(caps.video_caps(1).has_value() && caps.video_caps(1).get()->profile == 7);
  CHECK(!caps.video_caps(2).has_value());

  // A renderer without NUL: all 64 bytes.
  std::vector<uint8_t> full = v2;
  memset(&full[0x2b8], 'r', 64);
  CHECK(caps.parse(2, view(full)) == VgpuCapsetParse::Ok && caps.renderer().size() == 64);
  // num_video_caps beyond 32: 32.
  put32(full, 0x358, 1000);
  CHECK(caps.parse(2, view(full)) == VgpuCapsetParse::Ok && caps.video_caps_count() == 32 && caps.video_caps(31).has_value());
  // Longer data than the union: the rest ignored.
  full.resize(3000, 0xff);
  CHECK(caps.parse(2, view(full)) == VgpuCapsetParse::Ok && caps.received() == 1408);

  // Capset 1: only the v1 part counts, whatever the host sends after it.
  CHECK(caps.parse(1, view(v2)) == VgpuCapsetParse::Ok && caps.capset_id() == 1 && caps.received() == 308);
  CHECK(caps.glsl_level() == 450 && caps.format_supported(M::Render, 1));
  CHECK(caps.capability_bits() == 0 && caps.capability_bits_v2() == 0 && !caps.has(wire::virgl_caps::kCapTransfer));
  CHECK(caps.renderer().empty() && caps.video_caps_count() == 0 && !caps.format_supported(M::Scanout, 2));

  // Refused: other capsets, short data.
  CHECK(caps.parse(4, view(v2)) == VgpuCapsetParse::WrongCapset && caps.capset_id() == 0 && caps.received() == 0);
  CHECK(caps.glsl_level() == 0);
  CHECK(caps.parse(2, view(v2).first(307)) == VgpuCapsetParse::Short && caps.capset_id() == 0 && caps.glsl_level() == 0);
  CHECK(caps.parse(1, ConstByteView()) == VgpuCapsetParse::Short);

  // Every truncated prefix of the v2 blob: Short below the v1 size; otherwise the fields that were sent and zeros after.
  for (size_t n = 0; n <= v2.size(); ++n) {
    const VgpuCapsetParse p = caps.parse(2, view(v2).first(n));
    CHECK((p == VgpuCapsetParse::Ok) == (n >= 308));
    if (p != VgpuCapsetParse::Ok) continue;
    CHECK(caps.received() == n);
    CHECK(caps.capability_bits() == (n >= 0x18c ? ((1u << 17) | (1u << 1)) : 0u));
    CHECK(caps.video_caps_count() == (n >= 0x35c + 32 ? 2u : n >= 0x35c + 16 ? 1u : 0u));
    CHECK(caps.renderer().size() <= 64);
    for (uint32_t i = 0; i < caps.video_caps_count(); ++i) CHECK(caps.video_caps(i).has_value());
  }
  // Every single-bit flip: parsed, and every accessor stays inside the data.
  for (size_t bit = 0; bit < v2.size() * 8; ++bit) {
    std::vector<uint8_t> f = v2;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(caps.parse(2, view(f)) == VgpuCapsetParse::Ok);
    uint32_t sum = caps.renderer().size();
    for (uint32_t i = 0; i < caps.video_caps_count(); ++i) sum += caps.video_caps(i).has_value();
    for (uint32_t m = 0; m < 7; ++m) sum += caps.format_supported(static_cast<M>(m), bit % 600);
    CHECK(caps.video_caps_count() <= 32 && sum < 1000);
  }
}

std::vector<uint8_t> venus() {
  std::vector<uint8_t> b(160, 0);
  put32(b, 0x00, 1);            // wire_format_version
  put32(b, 0x04, 0x00403000);   // vk_xml_version
  put32(b, 0x08, 1);
  put32(b, 0x0c, 3);
  put32(b, 0x10, 1);            // supports_blob_id_0
  put32(b, 0x14, 1u | (1u << 5));           // mask given (bit 0), extension 5
  put32(b, 0x14 + 4 * 31, 1u << 31);        // extension 1023
  put32(b, 0x94, 1);            // allow_vk_wait_syncs
  put32(b, 0x98, 1);            // supports_multiple_timelines
  put32(b, 0x9c, 1);            // use_guest_vram
  return b;
}

void test_venus() {
  const std::vector<uint8_t> v = venus();
  VgpuVenusCapset caps;
  CHECK(caps.parse(4, view(v)) == VgpuCapsetParse::Ok && caps.received() == 160);
  CHECK(caps.wire_format_version() == 1 && caps.vk_xml_version() == 0x00403000);
  CHECK(caps.vk_ext_command_serialization_spec_version() == 1 && caps.vk_mesa_venus_protocol_spec_version() == 3);
  CHECK(caps.supports_blob_id_0() && caps.allow_vk_wait_syncs() && caps.supports_multiple_timelines() && caps.use_guest_vram());
  const char* why = "unset";
  CHECK(caps.usable(&why) && why == nullptr);
  CHECK(caps.extension_supported(0) && caps.extension_supported(5) && !caps.extension_supported(6));
  CHECK(caps.extension_supported(1023) && !caps.extension_supported(1022) && !caps.extension_supported(1024));
  // Without bit 0 of word 0 the mask is not provided: every extension.
  std::vector<uint8_t> f = v;
  put32(f, 0x14, 1u << 5);
  CHECK(caps.parse(4, view(f)) == VgpuCapsetParse::Ok && caps.extension_supported(6) && caps.extension_supported(5000));
  // Each requirement of section 10 step 2.
  const size_t fields[] = {0x00, 0x10, 0x94, 0x98};
  const char* reasons[] = {"wire_format_version 0", "no supports_blob_id_0", "no allow_vk_wait_syncs", "no supports_multiple_timelines"};
  for (size_t i = 0; i < 4; ++i) {
    f = v;
    put32(f, fields[i], 0);
    CHECK(caps.parse(4, view(f)) == VgpuCapsetParse::Ok);
    CHECK(!caps.usable(&why) && why != nullptr && strcmp(why, reasons[i]) == 0);
    CHECK(!caps.usable());
  }
  // An older host that stops after allow_vk_wait_syncs: the later fields read 0, and the capset is not usable.
  CHECK(caps.parse(4, view(v).first(0x98)) == VgpuCapsetParse::Ok && caps.allow_vk_wait_syncs() && !caps.supports_multiple_timelines());
  CHECK(!caps.usable(&why) && strcmp(why, "no supports_multiple_timelines") == 0);
  // Refused.
  CHECK(caps.parse(2, view(v)) == VgpuCapsetParse::WrongCapset && !caps.usable(&why) && strcmp(why, "no Venus capset") == 0);
  CHECK(caps.parse(4, view(v).first(19)) == VgpuCapsetParse::Short && caps.received() == 0 && caps.wire_format_version() == 0);
  for (size_t n = 0; n <= v.size(); ++n) {
    const VgpuCapsetParse p = caps.parse(4, view(v).first(n));
    CHECK((p == VgpuCapsetParse::Ok) == (n >= 20));
    if (p == VgpuCapsetParse::Ok) CHECK(caps.usable() == (n >= 0x9c));
  }
  for (size_t bit = 0; bit < v.size() * 8; ++bit) {
    f = v;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(caps.parse(4, view(f)) == VgpuCapsetParse::Ok);
    uint32_t n = 0;
    for (uint32_t e = 0; e < 1100; e += 7) n += caps.extension_supported(e);
    CHECK(n <= 158);
    (void)caps.usable();
  }
}

void test_drm() {
  VgpuDrmCapset caps;
  // msm.
  std::vector<uint8_t> m(592, 0);
  put32(m, 0x00, 1);    // wire_format_version
  put32(m, 0x04, 1);
  put32(m, 0x08, 12);
  put32(m, 0x0c, 0);
  put32(m, 0x10, 1);    // msm
  put32(m, 0x18, 1);    // has_cached_coherent
  put32(m, 0x1c, 3);    // priorities
  put64(m, 0x20, 0x100000000ull);   // va_start
  put64(m, 0x28, 0xfff00000ull);    // va_size
  put32(m, 0x30, 690);  // gpu_id
  put32(m, 0x34, 0x180000);
  put64(m, 0x40, 0x06090000ull);    // chip_id
  put64(m, 0x68, 0x1fffffffff000ull);   // uche_trap_base
  CHECK(caps.parse(6, view(m)) == VgpuCapsetParse::Ok && caps.received() == 592);
  CHECK(caps.wire_format_version() == 1 && caps.version_major() == 1 && caps.version_minor() == 12 && caps.version_patchlevel() == 0);
  CHECK(caps.context_type() == wire::native::kDrmContextMsm && caps.driver_part_complete());
  namespace D = wire::native::CapsetDrm;
  CHECK(caps.u32(D::kUMsmHasCachedCoherent) == 1 && caps.u32(D::kUMsmPriorities) == 3);
  CHECK(caps.u64(D::kUMsmVaStart) == 0x100000000ull && caps.u64(D::kUMsmVaSize) == 0xfff00000ull);
  CHECK(caps.u32(D::kUMsmGpuId) == 690 && caps.u32(D::kUMsmGmemSize) == 0x180000 && caps.u64(D::kUMsmChipId) == 0x06090000ull);
  CHECK(caps.u64(D::kUMsmUcheTrapBase) == 0x1fffffffff000ull);
  // An older msm host that ends before uche_trap_base: the part is incomplete and the field reads 0.
  CHECK(caps.parse(6, view(m).first(0x68)) == VgpuCapsetParse::Ok && !caps.driver_part_complete() && caps.u64(D::kUMsmUcheTrapBase) == 0);
  CHECK(caps.parse(6, view(m).first(0x70)) == VgpuCapsetParse::Ok && caps.driver_part_complete());

  // amdgpu.
  std::vector<uint8_t> a(592, 0);
  put32(a, 0x10, 2);
  put32(a, 0x18, 0xffff8000u);      // address32_hi
  put32(a, 0x1c, 1);                // has_vm_always_valid
  put64(a, 0x20, 4096);             // alignments.size_local
  put32(a, 0x30 + 0x00, 0x744c);    // gpu_info.asic_id
  put32(a, 0x30 + 0x0c, 143);       // family_id
  put64(a, 0x30 + 0x18, 2500000);   // max_engine_clk
  put32(a, 0x30 + 0x19c, 0xc8);     // pci_rev_id
  memcpy(&a[0x1d0], "AMD Radeon RX 7900 XTX", 22);
  CHECK(caps.parse(6, view(a)) == VgpuCapsetParse::Ok && caps.context_type() == 2 && caps.driver_part_complete());
  CHECK(caps.u32(D::kUAmdgpuAddress32Hi) == 0xffff8000u && caps.amdgpu_has_vm_always_valid());
  CHECK(caps.u64(D::kUAmdgpuAlignments) == 4096);
  namespace G = wire::native::AmdgpuGpuInfo;
  CHECK(caps.amdgpu_gpu_info_u32(G::kAsicId) == 0x744c && caps.amdgpu_gpu_info_u32(G::kFamilyId) == 143);
  CHECK(caps.amdgpu_gpu_info_u64(G::kMaxEngineClk) == 2500000 && caps.amdgpu_gpu_info_u32(G::kPciRevId) == 0xc8);
  CHECK(same(caps.amdgpu_marketing_name(), "AMD Radeon RX 7900 XTX"));
  put32(a, 0x1c, 2);   // only bit 0 is the flag
  CHECK(caps.parse(6, view(a)) == VgpuCapsetParse::Ok && !caps.amdgpu_has_vm_always_valid());
  CHECK(caps.parse(6, view(a).first(591)) == VgpuCapsetParse::Ok && !caps.driver_part_complete());

  // i915.
  std::vector<uint8_t> i(0x30, 0);
  put32(i, 0x10, 3);
  put32(i, 0x18, 0);
  put32(i, 0x1c, 2);
  put32(i, 0x2c, 0x56a0);
  CHECK(caps.parse(6, view(i)) == VgpuCapsetParse::Ok && caps.driver_part_complete());
  CHECK(caps.u32(D::kUIntelPciDev) == 2 && caps.u32(D::kUIntelPciDeviceId) == 0x56a0 && caps.u32(D::kUAmdgpuMarketingName) == 0);
  // asahi, panfrost, panthor, unknown: header only.
  for (uint32_t type : {4u, 5u, 6u, 0u, 99u}) {
    put32(m, 0x10, type);
    CHECK(caps.parse(6, view(m)) == VgpuCapsetParse::Ok && caps.context_type() == type && !caps.driver_part_complete());
  }
  // Refused.
  CHECK(caps.parse(4, view(m)) == VgpuCapsetParse::WrongCapset && caps.received() == 0);
  CHECK(caps.parse(6, view(m).first(23)) == VgpuCapsetParse::Short && caps.context_type() == 0);
  for (size_t n = 0; n <= a.size(); ++n) {
    const VgpuCapsetParse p = caps.parse(6, view(a).first(n));
    CHECK((p == VgpuCapsetParse::Ok) == (n >= 24));
    if (p == VgpuCapsetParse::Ok) CHECK(caps.driver_part_complete() == (n == 592) && caps.amdgpu_marketing_name().size() <= 128);
  }
  for (size_t bit = 0; bit < a.size() * 8; ++bit) {
    std::vector<uint8_t> f = a;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(caps.parse(6, view(f)) == VgpuCapsetParse::Ok);
    CHECK(caps.amdgpu_marketing_name().size() <= 128);
    (void)caps.driver_part_complete();
  }
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  VgpuDevice device{mmio, settings()};
  VgpuDevice::Settings settings() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    return s;
  }
  bool start() {
    fake.offered |= Fake::kVirgl;
    return mmio.probe() == VgpuMmioTransport::Probe::Ok && device.start();
  }
  uint32_t asked_version(size_t nth) {
    const auto raw = fake.raw(wire::kCmdGetCapset);
    uint32_t v = ~0u;
    if (nth < raw.size()) memcpy(&v, &raw[nth][28], 4);
    return v;
  }
  uint32_t asked_id(size_t nth) {
    const auto raw = fake.raw(wire::kCmdGetCapset);
    uint32_t v = ~0u;
    if (nth < raw.size()) memcpy(&v, &raw[nth][24], 4);
    return v;
  }
};

void test_fetch() {
  {
    // Capset 2 preferred, at its max_version.
    Rig rig;
    rig.fake.capsets.push_back({1, 1, v1_part()});
    rig.fake.capsets.push_back({2, 2, virgl_v2()});
    rig.fake.capsets.push_back({4, 0, venus()});
    std::vector<uint8_t> d(0x30, 0);
    put32(d, 0x10, 3);
    rig.fake.capsets.push_back({6, 0, d});
    CHECK(rig.start());
    VgpuCapsets capsets(rig.device, rig.memory);
    VgpuVirglCaps virgl;
    CHECK(vgpu_read_virgl_caps(capsets, virgl) == R::Ok && virgl.capset_id() == 2 && virgl.received() == 1408);
    CHECK(rig.asked_id(0) == 2 && rig.asked_version(0) == 2);
    CHECK(virgl.has(wire::virgl_caps::kCapTransfer) && same(virgl.renderer(), "virgl (test renderer)"));
    VgpuVenusCapset ven;
    CHECK(vgpu_read_venus_capset(capsets, ven) == R::Ok && ven.usable());
    CHECK(rig.asked_id(1) == 4 && rig.asked_version(1) == 0);
    VgpuDrmCapset drm;
    CHECK(vgpu_read_drm_capset(capsets, drm) == R::Ok && drm.context_type() == 3 && drm.driver_part_complete() && drm.received() == 0x30);
    CHECK(rig.asked_id(2) == 6 && rig.asked_version(2) == 0);
    // From the cache the second time.
    CHECK(vgpu_read_virgl_caps(capsets, virgl) == R::Ok && rig.fake.count(wire::kCmdGetCapset) == 3);
    CHECK(rig.fake.violations().empty());
    rig.device.stop();
  }
  {
    // Only capset 1 (at its max_version 1); no Venus or DRM capset.
    Rig rig;
    rig.fake.capsets.push_back({1, 1, v1_part()});
    CHECK(rig.start());
    VgpuCapsets capsets(rig.device, rig.memory);
    VgpuVirglCaps virgl;
    CHECK(vgpu_read_virgl_caps(capsets, virgl) == R::Ok && virgl.capset_id() == 1 && virgl.glsl_level() == 450);
    CHECK(rig.asked_id(0) == 1 && rig.asked_version(0) == 1);
    VgpuVenusCapset ven;
    CHECK(vgpu_read_venus_capset(capsets, ven) == R::Unknown && !ven.usable());
    VgpuDrmCapset drm;
    CHECK(vgpu_read_drm_capset(capsets, drm) == R::Unknown);
    rig.device.stop();
  }
  {
    // Data the layouts refuse: a 100-byte VIRGL2 capset, an 8-byte Venus capset; no virgl capset at all.
    Rig rig;
    rig.fake.capsets.push_back({2, 2, std::vector<uint8_t>(100, 1)});
    rig.fake.capsets.push_back({4, 0, std::vector<uint8_t>(8, 1)});
    CHECK(rig.start());
    VgpuCapsets capsets(rig.device, rig.memory);
    VgpuVirglCaps virgl;
    CHECK(vgpu_read_virgl_caps(capsets, virgl) == R::DeviceError && virgl.capset_id() == 0);
    VgpuVenusCapset ven;
    CHECK(vgpu_read_venus_capset(capsets, ven) == R::DeviceError);
    rig.device.stop();
    // Section 16: capset 2 unreadable (short) with capset 1 also listed: capset 1 is read instead, with the v1 size.
    Rig fallback;
    fallback.fake.capsets.push_back({1, 1, v1_part()});
    fallback.fake.capsets.push_back({2, 2, std::vector<uint8_t>(100, 1)});
    CHECK(fallback.start());
    VgpuCapsets both(fallback.device, fallback.memory);
    VgpuVirglCaps v1;
    CHECK(vgpu_read_virgl_caps(both, v1) == R::Ok && v1.capset_id() == 1 && v1.received() == 308 && v1.glsl_level() == 450);
    CHECK(fallback.asked_id(0) == 2 && fallback.asked_id(1) == 1 && fallback.asked_version(1) == 1);
    fallback.device.stop();
    Rig none;
    none.fake.capsets.push_back({6, 0, std::vector<uint8_t>(24, 0)});
    CHECK(none.start());
    VgpuCapsets other(none.device, none.memory);
    CHECK(vgpu_read_virgl_caps(other, virgl) == R::Unknown);
    none.device.stop();
  }
  {
    // Memory running out at every allocation of a fetch.
    for (uint32_t n = 0; n < 12; ++n) {
      Rig rig;
      rig.fake.capsets.push_back({2, 2, virgl_v2()});
      CHECK(rig.start());
      VgpuCapsets capsets(rig.device, rig.memory);
      VgpuVirglCaps virgl;
      rig.memory.fail_after(n);
      const R r = vgpu_read_virgl_caps(capsets, virgl);
      rig.memory.fail_after(~0u);
      CHECK(r == R::Ok || r == R::OutOfMemory);
      if (r == R::Ok) CHECK(virgl.received() == 1408);
      CHECK(vgpu_read_virgl_caps(capsets, virgl) == R::Ok && virgl.glsl_level() == 450);
      rig.device.stop();
      capsets.device_reset(true);
      CHECK(rig.memory.live_device_allocations() == 0);
    }
  }
}

}  // namespace

int main() {
  test_virgl();
  test_venus();
  test_drm();
  test_fetch();
  if (g_failed) {
    printf("VgpuCapsetLayoutsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuCapsetLayoutsTest: all passed\n");
  return 0;
}
