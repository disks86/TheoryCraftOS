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

// The user-mode facts of AdrenoA8xx.md sections 9, 11 and 17: Mesa's device table joined to the Linux catalog through the chip id with the slice
// nibble (GMEM of every slice configuration agrees between the two tables), the family properties, VPC cache sizes, the stream preamble, the
// kernel-owned registers, the LRZ layout worked out by hand, the private-memory doubling, and every msm parameter with its A8xx value.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"

using namespace hardware::adreno_a8xx;
namespace cs = hardware::adreno_cs::uapi;
namespace g = reg::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(Chip which) {
  for (const ChipInfo& c : chip_catalog())
    if (c.chip == which) return c;
  return chip_catalog()[0];
}

void test_devices_against_catalog() {
  struct Case {
    Chip chip;
    uint32_t mask;
    uint32_t expected_id;
    const char* name;
  };
  const Case cases[] = {
      {Chip::A810, 0x1, 0x44010000, "A810/A812"},       {Chip::A830, 0x7, 0x44050001, "A830/A831"},
      {Chip::A840, 0x7, 0x44050a31, "A840 (3 slices)"}, {Chip::A840, 0x3, 0x44050a21, "A840 (2 slices)"},
      {Chip::X2, 0x7, 0x44070031, "X2-85"},             {Chip::X2, 0xf, 0x44070041, "X2-90"},
      {Chip::X285, 0x7, 0x44060030, "X2-85"},           {Chip::X285, 0x3, 0x44060020, "X2-45"},
  };
  for (const Case& c : cases) {
    const ChipInfo& info = chip(c.chip);
    const uint32_t id = chip_id_with_slices(info, info.chip_id, c.mask);
    CHECK(id == c.expected_id);
    const UserDevice* device = user_device(id);
    CHECK(device != nullptr);
    if (device == nullptr) continue;
    CHECK(StringView(device->name) == StringView(c.name));
    // Both documents' GMEM for the configuration, and the slice count.
    CHECK(device->gmem_bytes == gmem_bytes(info, c.mask));
    CHECK(device->slices == slice_count(c.mask & all_slices(info)));
    CHECK((device->family == MesaFamily::Gen2) == info.gen2);
  }
  // No Mesa entry for the A845 and A850.
  CHECK(user_device(chip(Chip::A845).chip_id | 0x30) == nullptr && user_device(chip(Chip::A850).chip_id | 0x30) == nullptr);
  CHECK(user_device(0) == nullptr && user_device(0x44050002) == nullptr);
  // The A831 and the A812 share their entries.
  CHECK(user_device(0x44050100) == user_device(0x44050000) && user_device(0x44010200) == user_device(0x44010000));
  // Per-device columns.
  const UserDevice* a810 = user_device(0x44010000);
  CHECK(a810 && !a810->raytracing && !a810->fs_texture_prefetch && a810->vpc == VpcClass::Small && a810->tile_align_w == 32 &&
        a810->tile_align_h == 16 && a810->ccus == 1);
  const UserDevice* a825 = user_device(0x44030000);
  CHECK(a825 && a825->fs_texture_prefetch && a825->vpc == VpcClass::Medium && a825->gmem_bytes == 2432 * 1024);
  const UserDevice* a829 = user_device(0x44030a20);
  CHECK(a829 && a829->family == MesaFamily::Gen2 && a829->max_waves == 32 && a829->max_workgroup_waves == 16 && a829->shading_rate_matches_vulkan);
  const UserDevice* a830 = user_device(0x44050001);
  CHECK(a830 && a830->qctdd11454083 && a830->max_tile_width == 16416 && a830->tile_align_w == 96 && a830->ccus == 6);
  const UserDevice* x290 = user_device(0x44070041);
  CHECK(x290 && x290->tile_align_w == 64 && x290->tile_align_h == 64 && x290->ccus == 8 && x290->max_tile_width == 16384);
  for (const UserDevice& d : user_devices()) {
    CHECK(d.gmem_bytes != 0 && d.slices >= 1 && d.slices <= 4 && d.chip_ids[0] != 0);
    // GEN2 parts have no FS texture prefetch; GEN1 parts have it except A810/A812.
    if (d.family == MesaFamily::Gen2) CHECK(!d.fs_texture_prefetch);
  }
}

void test_family_and_common() {
  const FamilyProperties& gen1 = family_properties(MesaFamily::Gen1);
  const FamilyProperties& gen2 = family_properties(MesaFamily::Gen2);
  CHECK(gen1.register_file_vec4 == 96 && gen2.register_file_vec4 == 128);
  CHECK(gen1.sysmem_depth.kib == 256 && gen1.sysmem_depth.fraction == CcuFraction::Full);
  CHECK(gen2.sysmem_depth.kib == 192 && gen2.sysmem_depth.fraction == CcuFraction::ThreeQuarter);
  CHECK(gen1.gmem_color.kib == 16 && gen1.gmem_color.fraction == CcuFraction::Eighth && gen2.gmem_color.kib == 16 && gen2.gmem_depth.kib == 256);
  CHECK(gen1.double_private_memory && !gen2.double_private_memory && gen1.fs_texture_prefetch && !gen2.fs_texture_prefetch);
  CHECK(kCommon.fibers_per_sp == 4096 && kCommon.vsc_pipes == 32 && kCommon.compute_shared_bytes == 32768 && kCommon.max_tile_height == 16384);
  CHECK(kCommon.texel_buffer_range == 0x1fffffff && kCommon.storage_buffer_range == 0x7fffffff && kCommon.wave_granularity == 2);
  // VPC sizes.
  const VpcCacheSizes large = vpc_cache_sizes(VpcClass::Large), medium = vpc_cache_sizes(VpcClass::Medium), small = vpc_cache_sizes(VpcClass::Small);
  CHECK(large.sysmem_attribute == 128 && large.sysmem_position == 64 && large.sysmem_bv_position == 32 && large.gmem_attribute == 48 &&
        large.gmem_position == 24 && large.gmem_bv_position == 32);
  CHECK(medium.sysmem_position == 48 && medium.sysmem_bv_position == 24 && medium.gmem_bv_position == 24);
  CHECK(small.sysmem_attribute == 32 && small.sysmem_position == 12 && small.sysmem_bv_position == 20 && small.gmem_attribute == 16);
}

void test_preamble_and_owned() {
  const ArrayView<const RegisterValue> p = stream_preamble();
  CHECK(p.size() == 22);
  if (p.size() == 22) {
    for (uint32_t i = 0; i < 6; ++i) CHECK(p[i].reg == 0x08228 + i && p[i].value == 0);
    for (uint32_t i = 0; i < 7; ++i) CHECK(p[6 + i].reg == 0x08818 + i && p[6 + i].value == 0);
    CHECK(p[13].reg == 0x08899 && p[14].reg == 0x088f1 && p[14].value == 1);
    CHECK(p[15].reg == 0x0ab01 && p[16].reg == 0x0ab02 && p[17].reg == 0x0ab23);
    CHECK(p[18].reg == 0x0b182 && p[18].value == 4 && p[19].reg == 0x0b183 && p[19].value == 0);
    CHECK(p[20].reg == 0x0980b && p[20].value == 0x00800280 && p[21].reg == 0x09b00 && p[21].value == 0x3f00);
  }
  CHECK(kernel_owned(g::kSpUpdateCntl) && kernel_owned(g::kSpNcModeCntl2) && kernel_owned(g::kVpcLbModeCntl) &&
        kernel_owned(g::kPcContextSwitchGfxPreemptionMode));
  CHECK(!kernel_owned(g::kPcModeCntl) && !kernel_owned(0));
}

void test_lrz() {
  // Block sizes.
  CHECK(lrz_block(1, 1).value().width == 64 && lrz_block(1, 1).value().height == 128);
  CHECK(lrz_block(3, 4).value().width == 96 && lrz_block(3, 4).value().height == 64);
  CHECK(lrz_block(4, 1).value().width == 128 && lrz_block(4, 1).value().height == 256);
  CHECK(lrz_block(4, 8).value().width == 64 && lrz_block(4, 8).value().height == 64);
  CHECK(!lrz_block(0, 1).has_value() && !lrz_block(5, 1).has_value() && !lrz_block(2, 3).has_value() && !lrz_block(2, 16).has_value());
  // 1920 x 1080, three slices, one sample (worked by hand): blocks 10 x 9, pitch align(80, 32) = 96, slice pitch 9 * 16 * 96 * 2 = 27648,
  // fast-clear slice pitch align(216, 256) / 8 = 32, layer pitch align(96, 64) = 128.
  const Optional<LrzLayout> hd = lrz_layout(3, 1, 1920, 1080, 1);
  CHECK(hd.has_value());
  if (hd.has_value()) {
    const LrzLayout& l = hd.value();
    CHECK(l.blocks_w == 10 && l.blocks_h == 9 && l.pitch == 96 && l.slice_pitch == 27648 && l.layer_size == 82944 && l.data_bytes == 82944);
    CHECK(l.fc_slice_pitch == 32 && l.fc_layer_pitch == 128 && l.fast_clear_slices == 3);
    CHECK(l.fast_clear_offset == 82944 && l.metadata_offset == 82944 + 8192 && l.total_bytes == 82944 + 4096 * 4 + 16192);
    CHECK(l.lrz_height == 432 && l.usable);
  }
  // 16384 x 16384, one slice: the fast-clear bits (8 KiB) do not fit the flag RAM; eight layers are the most one clear blit covers.
  const Optional<LrzLayout> big = lrz_layout(1, 1, 16384, 16384, 8);
  CHECK(big.has_value() && big.value().blocks_w == 256 && big.value().blocks_h == 128 && big.value().pitch == 2048 &&
        big.value().slice_pitch == 8388608 && big.value().fc_slice_pitch == 8192 && big.value().fast_clear_slices == 0 &&
        big.value().lrz_height == 2048 && big.value().usable);
  CHECK(lrz_layout(1, 1, 16384, 16384, 9).has_value() && !lrz_layout(1, 1, 16384, 16384, 9).value().usable);
  // Some slices fit, others not: two slices with 1200-byte fast-clear pitches.
  const Optional<LrzLayout> part = lrz_layout(2, 1, 128 * 75, 128 * 64, 1);
  CHECK(part.has_value());
  if (part.has_value()) CHECK(part.value().fc_slice_pitch * 2 > kLrzFlagRamBytes && part.value().fast_clear_slices == 1);
  CHECK(!lrz_layout(3, 1, 0, 10, 1).has_value() && !lrz_layout(3, 1, 10, 0, 1).has_value() && !lrz_layout(3, 1, 10, 10, 0).has_value());
  // Sizes that would wrap 64 bits.
  CHECK(!lrz_layout(1, 1, 0xffffffffu, 0xffffffffu, 0xffffffffu).has_value());
  // Metadata records.
  CHECK(lrz_metadata_offset(LrzMetadataBlock::Buffer0, 0) == 0 && lrz_metadata_offset(LrzMetadataBlock::Buffer1, 2) == 1024 + 128 &&
        lrz_metadata_offset(LrzMetadataBlock::BrCurrent, 3) == 3072 + 192);
  CHECK(kLrzFastClearBufferBytes == 4096 + 4096 + 4096 + 4096 + 16192);
}

void test_private_memory() {
  // GEN1 in per-wave mode: 100 bytes -> 512 per fiber, 2 MiB per SP, doubled, two SPs.
  CHECK(private_memory_bytes(MesaFamily::Gen1, 100, true, 2).value() == 8ull << 20);
  CHECK(private_memory_bytes(MesaFamily::Gen1, 100, false, 2).value() == 4ull << 20);
  CHECK(private_memory_bytes(MesaFamily::Gen2, 100, true, 2).value() == 4ull << 20);
  CHECK(private_memory_bytes(MesaFamily::Gen2, 513, false, 1).value() == 1024ull * 4096);
  CHECK(private_memory_bytes(MesaFamily::Gen2, 1500, false, 1).value() == 2048ull * 4096);
  CHECK(private_memory_bytes(MesaFamily::Gen2, 2048, false, 3).value() == 2048ull * 4096 * 3);
  CHECK(!private_memory_bytes(MesaFamily::Gen1, 0, true, 2).has_value() && !private_memory_bytes(MesaFamily::Gen1, 64, true, 0).has_value());
  CHECK(!private_memory_bytes(MesaFamily::Gen1, 0xffffffffu, true, 0xffffffffu).has_value());
}

struct Source final : cs::IParamSource {
  bool read_always_on(uint64_t* value) override {
    if (!powered) return false;
    *value = counter;
    return true;
  }
  uint64_t global_faults() override { return 3; }
  uint64_t suspends() override { return 5; }
  bool powered = true;
  uint64_t counter = 0x123456789ull;
};

uint64_t param(const ParamInputs& in, cs::Param p, cs::Err* err, Source* source = nullptr) {
  Source local;
  cs::ParamArgs args;
  args.pipe = cs::kPipe3d0;
  args.param = static_cast<uint32_t>(p);
  cs::FileState file;
  uint64_t value = 0xdead;
  *err = get_param(args, in, file, source ? *source : local, &value);
  return value;
}

void test_params() {
  const UbwcPlatform sm8750{5, 0, 16, true, true, false};
  ParamInputs in;
  in.chip = &chip(Chip::A840);
  in.device_chip_id = 0x44050a01;
  in.slice_mask = 0x3;
  in.speed_bin = 2;
  in.max_freq_hz = 1'200'000'000;
  in.rings = 4;
  in.raytracing = true;
  in.aqe_loaded = true;
  in.has_prr = true;
  in.ubwc = &sm8750;
  cs::Err err;
  CHECK(param(in, cs::Param::GpuId, &err) == 0 && err == cs::Err::Ok);
  CHECK(param(in, cs::Param::ChipId, &err) == (uint64_t{2} << 32 | 0x44050a21) && err == cs::Err::Ok);
  CHECK(param(in, cs::Param::GmemSize, &err) == 12ull << 20);
  CHECK(param(in, cs::Param::GmemBase, &err) == 0x4000000 && err == cs::Err::Ok);
  CHECK(param(in, cs::Param::UcheTrapBase, &err) == 0x0001fffffffff000ull);
  CHECK(param(in, cs::Param::Raytracing, &err) == 1 && param(in, cs::Param::Aqe, &err) == 1 && param(in, cs::Param::HasPrr, &err) == 1);
  CHECK(param(in, cs::Param::Priorities, &err) == 12 && param(in, cs::Param::MaxFreq, &err) == 1'200'000'000);
  CHECK(param(in, cs::Param::HighestBankBit, &err) == 16 && err == cs::Err::Ok);
  CHECK(param(in, cs::Param::UbwcSwizzle, &err) == 6 && param(in, cs::Param::MacrotileMode, &err) == 1);
  Source source;
  CHECK(param(in, cs::Param::Timestamp, &err, &source) == 0x123456789ull && err == cs::Err::Ok);
  source.powered = false;
  (void)param(in, cs::Param::Timestamp, &err, &source);
  CHECK(err == cs::Err::Inval);
  CHECK(param(in, cs::Param::Suspends, &err) == 5);
  // AQE needs preemption; ray tracing follows the fuse.
  in.rings = 1;
  in.raytracing = false;
  CHECK(param(in, cs::Param::Aqe, &err) == 0 && param(in, cs::Param::Raytracing, &err) == 0 && param(in, cs::Param::Priorities, &err) == 3);
  // GEN1: the chip id keeps its nibble, all of GMEM.
  ParamInputs a830 = in;
  a830.chip = &chip(Chip::A830);
  a830.device_chip_id = 0x44050001;
  a830.slice_mask = 0x7;
  CHECK(param(a830, cs::Param::ChipId, &err) == (uint64_t{2} << 32 | 0x44050001) && param(a830, cs::Param::GmemSize, &err) == 12ull << 20);
  // No UBWC data: ENOENT for the three UBWC parameters only.
  in.ubwc = nullptr;
  (void)param(in, cs::Param::HighestBankBit, &err);
  CHECK(err == cs::Err::NoEnt);
  (void)param(in, cs::Param::UbwcSwizzle, &err);
  CHECK(err == cs::Err::NoEnt);
  (void)param(in, cs::Param::MacrotileMode, &err);
  CHECK(err == cs::Err::NoEnt);
  CHECK(param(in, cs::Param::GmemBase, &err) == 0x4000000 && err == cs::Err::Ok);
  // Swizzle and macrotile from the platform data.
  const UbwcPlatform glymur{5, 0, 16, false, false, false};
  CHECK(ubwc_swizzle_param(glymur, false) == 0 && ubwc_swizzle_param(glymur, true) == 1 && macrotile_param(glymur) == 1);
  CHECK(macrotile_param(UbwcPlatform{3, 0, 16, true, true, false}) == 0 && macrotile_param(UbwcPlatform{3, 1, 16, true, true, false}) == 1);
  // Another pipe, an unknown parameter, a write-only one, no chip.
  cs::ParamArgs args;
  args.pipe = 0x11;
  args.param = static_cast<uint32_t>(cs::Param::GmemBase);
  cs::FileState file;
  uint64_t value = 0;
  CHECK(get_param(args, in, file, source, &value) == cs::Err::Inval);
  args.pipe = cs::kPipe3d0;
  args.param = 0x99;
  CHECK(get_param(args, in, file, source, &value) == cs::Err::Inval);
  args.param = static_cast<uint32_t>(cs::Param::Sysprof);
  CHECK(get_param(args, in, file, source, &value) == cs::Err::Inval);
  ParamInputs none;
  args.param = static_cast<uint32_t>(cs::Param::GmemBase);
  CHECK(get_param(args, none, file, source, &value) == cs::Err::Inval);
}

}  // namespace

int main() {
  test_devices_against_catalog();
  test_family_and_common();
  test_preamble_and_owned();
  test_lrz();
  test_private_memory();
  test_params();
  if (g_failed != 0) {
    printf("AdrenoA8xxUserInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxUserInfoTest: all passed\n");
  return 0;
}
