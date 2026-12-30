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

// Host test of what a GC 11 device reports to user space (Navi3x.md 17.1) and the 16.5 queue settings: the amdgpu_user_queue modes and
// the user-queue engine mask; the queue work areas; the gc_info cache fields of a discovery binary (v1 and v2 table lists, every
// gc_info version, truncation at every length and bit flips); the MALL size rules; the GC 11 DEV_INFO fields, checked byte by byte
// through AmdCore's build_device_info, and their refusals.
#include <stdio.h>
#include <string.h>
#include <utility>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfo.hpp"

using namespace hardware::amd_navi3x;
namespace amd_core = hardware::amd_core;
namespace f = hardware::amd_core::uapi::drm::drm_amdgpu_info_device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get32(const std::vector<uint8_t>& b, size_t at) {
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v |= uint32_t{b[at + i]} << (8 * i);
  return v;
}
uint64_t get64(const std::vector<uint8_t>& b, size_t at) { return get32(b, at) | uint64_t{get32(b, at + 4)} << 32; }

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

constexpr uint32_t kGcSizes[] = {88, 100, 132, 164, 164, 184};

// A discovery binary with a GC table of gc_info v<major>.<minor> at 0x100; `list_v2` puts the table list after a count (binary v2).
std::vector<uint8_t> binary(uint16_t gc_major, uint16_t gc_minor, bool list_v2 = false, uint32_t gc_size = 0) {
  const uint32_t size = gc_size != 0 ? gc_size : gc_major == 1 ? kGcSizes[gc_minor] : 108;
  std::vector<uint8_t> b(0x100 + size, 0);
  put32(b, 0, amd_core::kDiscoveryBinarySignature);
  put16(b, 4, list_v2 ? 2 : 1);
  put16(b, 10, static_cast<uint16_t>(b.size()));
  const size_t list = list_v2 ? 0x10 : 0x0C;
  if (list_v2) put16(b, 0x0C, 4);
  put16(b, list + 8 * 1, 0x100);   // table 1: GC
  put32(b, 0x100, amd_core::kGcTableId);
  put16(b, 0x104, gc_major);
  put16(b, 0x106, gc_minor);
  put32(b, 0x108, size);
  if (gc_major == 1 && gc_minor >= 2) {
    put32(b, 0x100 + 0x68, 32);   // TCP L1 KiB
    put32(b, 0x100 + 0x6C, 1);
    put32(b, 0x100 + 0x70, 32);
    put32(b, 0x100 + 0x74, 16);
    put32(b, 0x100 + 0x78, 4);
    put32(b, 0x100 + 0x7C, 64);
    put32(b, 0x100 + 0x80, 6144);
  }
  return b;
}

void test_queue_modes() {
  CHECK(queue_mode_from_setting(-1).value_or(QueueMode::kUserOnly) == QueueMode::kKernelOnly);
  CHECK(queue_mode_from_setting(0).value_or(QueueMode::kUserOnly) == QueueMode::kKernelOnly);
  CHECK(queue_mode_from_setting(1).value_or(QueueMode::kKernelOnly) == QueueMode::kKernelAndUser);
  CHECK(queue_mode_from_setting(2).value_or(QueueMode::kKernelOnly) == QueueMode::kUserOnly);
  CHECK(!queue_mode_from_setting(3) && !queue_mode_from_setting(-2));
  CHECK(kernel_queues_enabled(QueueMode::kKernelOnly) && kernel_queues_enabled(QueueMode::kKernelAndUser) &&
        !kernel_queues_enabled(QueueMode::kUserOnly));
  CHECK(!user_queues_enabled(QueueMode::kKernelOnly) && user_queues_enabled(QueueMode::kKernelAndUser) &&
        user_queues_enabled(QueueMode::kUserOnly));
  CHECK(userq_ip_mask(QueueMode::kKernelOnly, true) == 0);
  CHECK(userq_ip_mask(QueueMode::kKernelAndUser, true) == 0x7 && userq_ip_mask(QueueMode::kUserOnly, true) == 0x7);
  CHECK(userq_ip_mask(QueueMode::kUserOnly, false) == 0);   // user queues are MES queues
  // The kernel rings user space may submit to: none in the user-queues-only mode.
  CHECK(submission_rings(QueueMode::kKernelOnly, 2) == 2 && submission_rings(QueueMode::kKernelAndUser, 4) == 4);
  CHECK(submission_rings(QueueMode::kUserOnly, 1) == 0 && submission_rings(QueueMode::kKernelOnly, 0) == 0);
}

void test_work_areas() {
  const amd_core::AmdInfoGfxShadow s = gfx_shadow_info();
  CHECK(s.shadow_size == 73728 && s.shadow_alignment == 256 && s.csa_size == 484 && s.csa_alignment == 256);
  CHECK(s.eop_size == 2048 && s.eop_alignment == 256);
  const amd_core::AmdInfoSdmaCsa c = sdma_csa_info();
  CHECK(c.size == 32 && c.alignment == 4);
}

void test_cache_info() {
  for (const bool v2 : {false, true}) {
    for (uint16_t minor = 2; minor <= 5; ++minor) {
      const std::vector<uint8_t> b = binary(1, minor, v2);
      GcCacheInfo c;
      CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kOk);
      CHECK(c.version_major == 1 && c.version_minor == minor && c.tcp_l1_size == 32 && c.num_sqc_per_wgp == 1 &&
            c.sqc_inst_cache_size == 32 && c.sqc_data_cache_size == 16 && c.gl1c_per_sa == 4 && c.gl1c_size_per_instance == 64 &&
            c.gl2c_per_gpu == 6144);
    }
  }
  // Versions without the cache fields; an unknown v1 minor.
  for (const auto& [major, minor] : {std::pair<uint16_t, uint16_t>{1, 0}, {1, 1}, {2, 0}, {2, 1}}) {
    const std::vector<uint8_t> b = binary(major, minor);
    GcCacheInfo c;
    c.tcp_l1_size = 99;
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kAbsent && c.tcp_l1_size == 0 && c.version_major == major);
  }
  {
    std::vector<uint8_t> b = binary(1, 5);
    put16(b, 0x106, 6);
    GcCacheInfo c;
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kAbsent);
  }
  // No GC table: offset 0, size 0, or a v2 list too short to have one.
  {
    std::vector<uint8_t> b = binary(1, 2);
    put16(b, 0x0C + 8, 0);
    GcCacheInfo c;
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kAbsent);
    b = binary(1, 2);
    put32(b, 0x108, 0);
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kAbsent);
    b = binary(1, 2, true);
    put16(b, 0x0C, 1);
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kAbsent);
  }
  // Bad layouts: signature, table id, a table shorter than its version.
  {
    GcCacheInfo c;
    std::vector<uint8_t> b = binary(1, 3);
    b[0] ^= 1;
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kBadLayout);
    b = binary(1, 3);
    put32(b, 0x100, 0x1234);
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kBadLayout);
    b = binary(1, 3, false, 160);
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kBadLayout);
  }
  // A table that claims to run past the binary; a binary_size past the bytes given.
  {
    GcCacheInfo c;
    std::vector<uint8_t> b = binary(1, 2);
    put32(b, 0x108, 4096);
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kTruncated);
    b = binary(1, 2);
    put16(b, 10, static_cast<uint16_t>(b.size() + 1));
    CHECK(read_gc_cache_info(view(b), &c) == CacheInfoStatus::kTruncated);
  }
  // Truncation at every length: never kOk before the whole binary, never out of bounds (ASan).
  {
    const std::vector<uint8_t> whole = binary(1, 5);
    for (size_t n = 0; n < whole.size(); ++n) {
      std::vector<uint8_t> part(whole.begin(), whole.begin() + static_cast<long>(n));
      GcCacheInfo c;
      CHECK(read_gc_cache_info(view(part), &c) != CacheInfoStatus::kOk);
    }
  }
  // Every single-bit flip of the header, the table list and the GC table header: no crash, and a result that is one of the statuses.
  {
    const std::vector<uint8_t> whole = binary(1, 4, true);
    uint32_t ok = 0;
    for (size_t byte = 0; byte < 0x110; ++byte) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> b = whole;
        b[byte] ^= static_cast<uint8_t>(1u << bit);
        GcCacheInfo c;
        const CacheInfoStatus s = read_gc_cache_info(view(b), &c);
        ok += s == CacheInfoStatus::kOk;
        CHECK(s == CacheInfoStatus::kOk || (c.tcp_l1_size == 0 && c.gl2c_per_gpu == 0));
      }
    }
    CHECK(ok > 0);   // flips of unused bytes leave the table readable
  }
}

void test_mall() {
  const ChipInfo& navi31 = chip_info(Chip::kNavi31);
  const ChipInfo& halo = chip_info(Chip::kStrixHalo);
  CHECK(navi31.mall && halo.mall);
  amd_core::MallInfo m;
  m.state = amd_core::OptionalTableState::kValid;
  m.version_major = 1;
  m.size_per_channel_kib = 4096;
  m.channels_present = 0b0001;   // channel 0 doubled
  m.half_use = 0b0110;           // channels 1 and 2 halved
  CHECK(mall_size(m, 4, navi31) == 8192 + 2048 + 2048 + 4096);
  m.half_use = 0b0011;           // present wins over half use on channel 0
  CHECK(mall_size(m, 2, navi31) == 8192 + 2048);
  CHECK(mall_size(m, 0, navi31) == 0);
  CHECK(mall_size(m, 33, navi31) == 0);
  m.version_major = 2;
  CHECK(mall_size(m, 16, navi31) == 4096ull * 16);
  CHECK(mall_size(m, 16, halo) == 4096ull * 16 * 2);   // 7.6: Strix Halo doubles the MALL
  m.version_major = 3;
  CHECK(mall_size(m, 16, navi31) == 0);
  m.version_major = 2;
  m.state = amd_core::OptionalTableState::kBadChecksum;
  CHECK(mall_size(m, 16, navi31) == 0);
  m.state = amd_core::OptionalTableState::kValid;
  for (uint32_t i = 0; i < kChipCount; ++i) {
    const ChipInfo& chip = chip_info(static_cast<Chip>(i));
    if (!chip.mall) CHECK(mall_size(m, 16, chip) == 0);   // a chip without a MALL reports none
  }
}

ActiveUnits navi31_units() {
  ActiveUnits u;
  u.rb_mask = 0x00FFFFFF;   // 6 SEs x 4 backends
  u.rb_count = 24;
  u.sa_mask = 0xFFF;
  for (uint32_t se = 0; se < 6; ++se) {
    for (uint32_t sa = 0; sa < 2; ++sa) u.wgp_mask[se][sa] = 0x1F;
  }
  for (uint32_t se = 0; se < 6; ++se) {
    for (uint32_t sa = 0; sa < 2; ++sa) u.cu_bitmap[se % 4][(se / 4) * 2 + sa] = 0x3FF;
  }
  u.cu_count = 96;
  return u;
}

DeviceInfoInputs navi31_inputs(const ActiveUnits& units) {
  DeviceInfoInputs in;
  in.chip = &chip_info(Chip::kNavi31);
  in.device_id = 0x744C;
  in.pci_rev = 0xC8;
  in.silicon_rev = 0;
  in.limits = GcLimits{6, 2, 4, 10};
  in.units = &units;
  in.tcc_disabled = 0x0003;
  in.truncate_coord = true;
  in.wave_size = 32;
  in.gprs = 1536;
  in.gl2c_count = 24;
  (void)read_gc_cache_info(view(binary(1, 3)), &in.cache);
  in.mall = 98304;
  in.queue_mode = QueueMode::kKernelAndUser;
  in.mes_running = true;
  in.mcbp = true;
  return in;
}

void test_device_state() {
  const ActiveUnits units = navi31_units();
  const DeviceInfoInputs in = navi31_inputs(units);
  amd_core::AmdInfoDeviceState s;
  s.xclk_10khz = 10000;   // common state the caller filled: left alone
  s.vram_type = 9;
  CHECK(fill_device_state(in, &s));
  uint8_t external = 0;
  CHECK(external_revision(chip_info(Chip::kNavi31), 0, &external));
  CHECK(s.device_id == 0x744C && s.chip_rev == 0 && s.external_rev == external && s.pci_rev == 0xC8 && s.family == 145 && !s.apu);
  CHECK(s.max_shader_engines == 6 && s.max_sh_per_se == 2 && s.max_backends_per_se == 4 && s.max_cu_per_sh == 10);
  CHECK(s.backend_enable_mask == 0x00FFFFFF && s.max_hw_contexts == 8 && s.cu_active_number == 96);
  CHECK(s.cu_bitmap[0 * 4 + 0] == 0x3FF && s.cu_bitmap[1 * 4 + 2] == 0x3FF && s.cu_bitmap[3 * 4 + 2] == 0);
  CHECK(s.wave_front_size == 32 && s.max_gprs == 1536 && s.max_texture_channel_caches == 24 && s.tcc_disabled_mask == 3);
  CHECK(s.trunc_coord && s.pa_sc_tile_steering_override == 0 && s.mcbp && !s.tmz);
  CHECK(s.tcp_cache_size == 32 && s.num_sqc_per_wgp == 1 && s.sqc_data_cache_size == 16 && s.sqc_inst_cache_size == 32);
  CHECK(s.gl1c_size_per_instance == 64 && s.gl1c_per_sa == 4 && s.gl2c_per_gpu == 6144 && s.mall_size == 98304);
  CHECK(s.userq_ip_mask == 0x7);
  CHECK(s.xclk_10khz == 10000 && s.vram_type == 9);

  // Through AmdCore's DEV_INFO layout.
  std::vector<uint8_t> reply(f::kSize, 0xEE);
  amd_core::build_device_info(s, gfx_shadow_info(), ByteView(reply.data(), reply.size()));
  CHECK(get32(reply, f::device_id.offset) == 0x744C && get32(reply, f::external_rev.offset) == external);
  CHECK(get32(reply, f::family.offset) == 145 && get32(reply, f::num_shader_engines.offset) == 6);
  CHECK(get32(reply, f::enabled_rb_pipes_mask.offset) == 0x00FFFFFF && get32(reply, f::num_rb_pipes.offset) == 24);
  CHECK(get32(reply, f::enabled_rb_pipes_mask_hi.offset) == 0);
  CHECK(get32(reply, f::num_hw_gfx_contexts.offset) == 8 && get32(reply, f::cu_active_number.offset) == 96);
  CHECK(get32(reply, f::cu_bitmap.offset + 4 * (1 * 4 + 2)) == 0x3FF);
  CHECK(get32(reply, f::wave_front_size.offset) == 32 && get32(reply, f::num_shader_visible_vgprs.offset) == 1536);
  CHECK(get32(reply, f::num_tcc_blocks.offset) == 24 && get64(reply, f::tcc_disabled_mask.offset) == 3);
  CHECK(get32(reply, f::tcp_cache_size.offset) == 32 && get32(reply, f::num_sqc_per_wgp.offset) == 1);
  CHECK(get32(reply, f::sqc_data_cache_size.offset) == 16 && get32(reply, f::sqc_inst_cache_size.offset) == 32);
  CHECK(get32(reply, f::gl1c_cache_size.offset) == 64 * 4 && get32(reply, f::gl2c_cache_size.offset) == 6144);
  CHECK(get64(reply, f::mall_size.offset) == 98304);
  CHECK(get32(reply, f::shadow_size.offset) == 73728 && get32(reply, f::shadow_alignment.offset) == 256);
  CHECK(get32(reply, f::csa_size.offset) == 484 && get32(reply, f::csa_alignment.offset) == 256);
  CHECK(get32(reply, f::userq_ip_mask.offset) == 0x7);
  CHECK(get32(reply, f::pa_sc_tile_steering_override.offset) == 0);

  // No VGPR count in gc_info: the chip's physical count (16.3: Mesa's 768 / 512 limit when the kernel reports none).
  {
    DeviceInfoInputs n = in;
    n.gprs = 0;
    amd_core::AmdInfoDeviceState t;
    CHECK(fill_device_state(n, &t) && t.max_gprs == chip_info(Chip::kNavi31).vgprs_per_simd);
    n.chip = &chip_info(Chip::kNavi33);
    CHECK(fill_device_state(n, &t) && t.max_gprs == chip_info(Chip::kNavi33).vgprs_per_simd && t.family == chip_info(Chip::kNavi33).family);
    // 16.3: the Navi 33 cache override is Mesa's: the kernel reports the discovery sizes unchanged.
    CHECK(t.tcp_cache_size == 32 && t.gl1c_size_per_instance == 64);
  }
  // An APU: the fixed hardware context count, the APU flag; kernel-only queues report no user-queue engines.
  {
    DeviceInfoInputs a = in;
    a.chip = &chip_info(Chip::kPhoenix1);
    a.queue_mode = QueueMode::kKernelOnly;
    amd_core::AmdInfoDeviceState t;
    CHECK(fill_device_state(a, &t) && t.apu && t.max_hw_contexts == 8 && t.userq_ip_mask == 0);
  }
  // Refusals leave `out` unchanged.
  {
    amd_core::AmdInfoDeviceState t;
    t.device_id = 0x1234;
    DeviceInfoInputs bad = in;
    bad.chip = nullptr;
    CHECK(!fill_device_state(bad, &t) && t.device_id == 0x1234);
    bad = in;
    bad.units = nullptr;
    CHECK(!fill_device_state(bad, &t) && t.device_id == 0x1234);
    bad = in;
    bad.silicon_rev = 16;   // no external revision
    CHECK(!fill_device_state(bad, &t) && t.device_id == 0x1234);
    ActiveUnits wide = units;
    wide.rb_mask = 0x1'00000000ull | 0xFF;   // a backend in the high word (R6)
    wide.rb_count = 9;
    bad = in;
    bad.units = &wide;
    CHECK(!fill_device_state(bad, &t) && t.device_id == 0x1234);
    ActiveUnits odd = units;
    odd.rb_count = 23;   // count and mask disagree
    bad = in;
    bad.units = &odd;
    CHECK(!fill_device_state(bad, &t) && t.device_id == 0x1234);
  }
}

}  // namespace

int main() {
  test_queue_modes();
  test_work_areas();
  test_cache_info();
  test_mall();
  test_device_state();
  if (g_failed) {
    printf("AmdNavi3xInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xInfoTest: all passed\n");
  return 0;
}
