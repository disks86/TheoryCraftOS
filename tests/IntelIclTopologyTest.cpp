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

// The Gen11 topology (docs/Hardware/Intel/Gen11IceLake.md 7.3, 6.2, 11.1-11.3, 15.4): fuse decoding of full and cut-down parts, the SFC
// rule, the fuse reads through intel_mem's uncore with their failures, intel_mem's steering fed from the topology, the R_PWR_CLK_STATE
// values, the L3/URB sizes and the pixel-pipe hash table with its packing and commands.
#include <stdio.h>
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;

static IclFuses fuses(uint32_t vv, uint32_t slice, uint32_t ss_disable, uint32_t eu_disable, uint32_t fuse3) {
  IclFuses f;
  f.vebox_vdbox_disable = vv;
  f.slice_enable = slice;
  f.subslice_disable = ss_disable;
  f.eu_disable = eu_disable;
  f.mirror_fuse3 = fuse3;
  return f;
}

static void test_decode_full_icl() {
  IclTopology t;
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0, 0, 0), &t) == MemStatus::Ok);
  CHECK(t.engines == 0x1F && t.vdbox_mask == 0x5 && t.vebox_mask == 0x1);
  CHECK(t.vdbox_sfc_mask == 0x1);   // vcs0 logical 0 has SFC, vcs2 logical 1 has none
  CHECK(t.subslices == 8 && t.subslice_mask == 0xFF && t.eus_per_subslice == 8 && t.eu_total() == 64);
  CHECK(t.l3_banks == 8 && t.l3_bank_pair_mask == 0xF);
  CHECK(t.hardware_threads() == 448 && t.compute_threads_per_subslice() == 56 && t.vfe_max_threads() == 512);
  CHECK(t.pixel_pipe0_subslices == 4 && t.pixel_pipe1_subslices == 4 && !needs_pixel_hash(t));
  CHECK(l3_way_kib(t) == 32 && urb_kib(t) == 1024);
  CHECK(default_steering_subslice(t) == 0 && default_steering_value(t, 0x80000003) == 0x80000003);
  CHECK(!l3_bank_reads_need_steering(t));
  const intel_mem::MediaEngineMask media = media_engines(t);
  CHECK(media.video == 0x5 && media.video_enhance == 0x1);
}

static void test_decode_cut_down() {
  IclTopology t;
  // GT1-like: subslices 0, 1, 4, 5 present; EUs 7 of 8 alive; one L3 pair gone; VCS0 fused off (VCS2 then is logical 0 and has SFC).
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0x1, 1, 0xCC, 0x80, 0x8), &t) == MemStatus::Ok);
  CHECK(t.vdbox_mask == 0x4 && !t.has(IclEngine::Vcs0) && t.has(IclEngine::Vcs2) && t.vdbox_sfc_mask == 0x4);
  CHECK(t.subslices == 4 && t.subslice_mask == 0x33 && t.eus_per_subslice == 7 && t.l3_banks == 6);
  CHECK(t.pixel_pipe0_subslices == 2 && t.pixel_pipe1_subslices == 2 && !needs_pixel_hash(t));
  // Subslice 0 fused: steering goes to the lowest live one.
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0x0, 1, 0x07, 0x00, 0x0), &t) == MemStatus::Ok);
  CHECK(default_steering_subslice(t) == 3 && default_steering_value(t, 0xFF000000) == 0x83000000);
  CHECK(!l3_bank_reads_need_steering(t));   // subslice 3 is live and so is L3 bank 3
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0x0, 1, 0x07, 0x00, 0x8), &t) == MemStatus::Ok);
  CHECK(l3_bank_reads_need_steering(t));    // bank 3 fused: 6.2 rule 3
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0x0, 1, 0x07, 0x00, 0x0), &t) == MemStatus::Ok);
  CHECK(t.pixel_pipe0_subslices == 1 && t.pixel_pipe1_subslices == 4 && needs_pixel_hash(t));
  // VEBOX fused off.
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0x10000, 1, 0, 0, 0), &t) == MemStatus::Ok && !t.has(IclEngine::Vecs0));
  CHECK(t.vebox_mask == 0 && media_engines(t).video_enhance == 0);
}

static void test_decode_ehl() {
  IclTopology t;
  // Elkhart Lake: no VCS2 whatever the fuse says; 4 subslices at most (bits above 3 ignored).
  CHECK(decode_topology(IclPlatform::ElkhartLake, fuses(0, 1, 0xF0, 0x00, 0xC), &t) == MemStatus::Ok);
  CHECK(t.engines == (engine_bit(IclEngine::Rcs0) | engine_bit(IclEngine::Bcs0) | engine_bit(IclEngine::Vcs0) | engine_bit(IclEngine::Vecs0)));
  CHECK(t.vdbox_mask == 0x1 && t.vdbox_sfc_mask == 0x1);
  CHECK(t.subslices == 4 && t.subslice_mask == 0x0F && t.l3_banks == 4);
  CHECK(t.pixel_pipe0_subslices == 4 && t.pixel_pipe1_subslices == 0 && needs_pixel_hash(t));
  CHECK(decode_topology(IclPlatform::JasperLake, fuses(0, 1, 0x0C, 0x30, 0x0), &t) == MemStatus::Ok);
  CHECK(t.subslices == 2 && t.eus_per_subslice == 6 && t.eu_total() == 12);
}

static void test_decode_invalid() {
  IclTopology t;
  t.subslices = 99;
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 0, 0, 0, 0), &t) == MemStatus::Invalid);   // no slice
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 3, 0, 0, 0), &t) == MemStatus::Invalid);   // two slices
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0xFF, 0, 0), &t) == MemStatus::Invalid);
  CHECK(decode_topology(IclPlatform::ElkhartLake, fuses(0, 1, 0x0F, 0, 0), &t) == MemStatus::Invalid);
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0, 0xFF, 0), &t) == MemStatus::Invalid);
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0, 0, 0xF), &t) == MemStatus::Invalid);
  CHECK(t.subslices == 99);   // out untouched on failure
}

static void test_read_fuses() {
  {
    drivertest::FakeIntelIclGt gt(intel_mem::Platform::IceLake);
    gt.fuses(0x1, 1, 0xC0, 0x01, 0x8);
    IclTopology t;
    CHECK(read_topology(gt.rig.uncore, IclPlatform::IceLake, &t) == MemStatus::Ok);
    CHECK(t.subslices == 6 && t.eus_per_subslice == 7 && t.l3_banks == 6 && !t.has(IclEngine::Vcs0));
    CHECK(gt.regs().read_count(0x9118) == 1 && gt.regs().read_count(0x9140) == 1 && gt.regs().violations().empty());
  }
  {
    drivertest::FakeIntelIclGt gt(intel_mem::Platform::IceLake);
    gt.fuses(0, 1, 0, 0, 0);
    gt.regs().set_dead(true);
    IclFuses f;
    f.subslice_disable = 0x55;
    CHECK(read_fuses(gt.rig.uncore, &f) != MemStatus::Ok);
    CHECK(f.subslice_disable == 0x55);
  }
  {
    drivertest::FakeIntelIclGt gt(intel_mem::Platform::IceLake);
    gt.fuses(0, 1, 0, 0, 0);
    gt.regs().define(0x913C).reset_value(0xFFFFFFFFu).read_only();
    IclFuses f;
    CHECK(read_fuses(gt.rig.uncore, &f) == MemStatus::Dead);
  }
  {
    drivertest::FakeIntelIclGt gt(intel_mem::Platform::IceLake);
    gt.fuses(0, 1, 0, 0, 0);
    gt.wedge(intel_mem::Domain::Gt);
    IclFuses f;
    CHECK(read_fuses(gt.rig.uncore, &f) == MemStatus::NoWake);
  }
}

// intel_mem's steering with the topology: default steering at start(), and steered reads that land on a live subslice / L3 bank.
static void test_steering() {
  drivertest::FakeIntelIclGt gt(intel_mem::Platform::IceLake);
  gt.fuses(0, 1, 0x03, 0, 0x1);   // subslices 0 and 1 fused, L3 pair 0 fused
  gt.multicast(0x9524);
  gt.multicast(0xB118, true);
  gt.regs().poke(0x9524, 0x1234);
  gt.regs().poke(0xB118, 0x40);
  IclFuses f;
  IclTopology t;
  CHECK(read_fuses(gt.rig.uncore, &f) == MemStatus::Ok && decode_topology(IclPlatform::IceLake, f, &t) == MemStatus::Ok);
  intel_mem::IntelMemMcr mcr(gt.rig.uncore, steer_topology(t, f));
  CHECK(mcr.start() == MemStatus::Ok);
  CHECK((gt.regs().peek(kMcrSelector) & kMcrSliceSubsliceMask) == (2u << 24));
  CHECK(gt.regs().peek(kMcrSelector) == default_steering_value(t, 0));
  uint32_t v = 0;
  CHECK(mcr.read(0x9524, &v) == MemStatus::Ok && v == 0x1234);
  CHECK(gt.steered_reads(0x9524).back() == 2);
  CHECK(mcr.read(0xB118, &v) == MemStatus::Ok && v == 0x40);
  CHECK(gt.steered_reads(0xB118).back() == 1);
  CHECK(gt.regs().peek(kMcrSelector) == (2u << 24));   // restored after the steered read
  // Subslices 6 and 7 are slice 0 (one slice of 8): only 7 present -> instance 7, group 0.
  drivertest::FakeIntelIclGt gt2(intel_mem::Platform::IceLake);
  gt2.fuses(0, 1, 0x7F, 0, 0);
  gt2.multicast(0x9524);
  gt2.regs().poke(0x9524, 0x77);
  CHECK(read_fuses(gt2.rig.uncore, &f) == MemStatus::Ok && decode_topology(IclPlatform::IceLake, f, &t) == MemStatus::Ok);
  intel_mem::IntelMemMcr mcr2(gt2.rig.uncore, steer_topology(t, f));
  CHECK(mcr2.start() == MemStatus::Ok && gt2.regs().peek(kMcrSelector) == (7u << 24));
  CHECK(mcr2.read(0x9524, &v) == MemStatus::Ok && v == 0x77 && gt2.steered_reads(0x9524).back() == 7);
}

static void test_rpcs() {
  IclTopology full;
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0, 0, 0), &full) == MemStatus::Ok);
  uint32_t v = 0xDEAD;
  CHECK(rpcs_value(full, {8, 0}, &v) == MemStatus::Ok && v == 0);
  CHECK(rpcs_value(full, {8, 8}, &v) == MemStatus::Ok && v == (kRpcsEnable | kRpcsSliceRequest | kRpcsSliceCount.place(2) | 0x88u));
  CHECK(rpcs_value(full, {4, 0}, &v) == MemStatus::Ok);
  CHECK(v == (kRpcsEnable | kRpcsSliceRequest | kRpcsSliceCount.place(1) | kRpcsSubsliceRequest | kRpcsSubsliceCount.place(4)));
  CHECK(rpcs_value(full, {1, 0}, &v) == MemStatus::Ok && kRpcsSubsliceCount.take(v) == 1 && kRpcsSliceCount.take(v) == 1);
  CHECK(rpcs_value(full, {6, 0}, &v) == MemStatus::Ok && kRpcsSliceCount.take(v) == 2 && (v & kRpcsSubsliceRequest) == 0);
  v = 0xDEAD;
  CHECK(rpcs_value(full, {5, 0}, &v) == MemStatus::BadArgument && v == 0xDEAD);
  CHECK(rpcs_value(full, {7, 0}, &v) == MemStatus::BadArgument);
  CHECK(rpcs_value(full, {0, 0}, &v) == MemStatus::BadArgument);
  CHECK(rpcs_value(full, {9, 0}, &v) == MemStatus::BadArgument);
  CHECK(rpcs_value(full, {8, 9}, &v) == MemStatus::BadArgument);
  CHECK(rpcs_value(full, {2, 3}, &v) == MemStatus::Ok && kRpcsEuMax.take(v) == 3 && kRpcsEuMin.take(v) == 3);
  IclTopology six;
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0xC0, 0, 0), &six) == MemStatus::Ok);
  CHECK(rpcs_value(six, {3, 0}, &v) == MemStatus::Ok && kRpcsSubsliceCount.take(v) == 3);   // min(4, 6/2) = 3
  CHECK(rpcs_value(six, {5, 0}, &v) == MemStatus::BadArgument);
  CHECK(rpcs_value(six, {4, 0}, &v) == MemStatus::Ok && kRpcsSliceCount.take(v) == 2);
}

static void test_hash() {
  IclTopology t;
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0x07, 0, 0), &t) == MemStatus::Ok);   // pipe 0: 1, pipe 1: 4
  uint8_t table[256];
  pixel_hash_table(t, table);
  // flip = 1: (k & 1) ^ 1 with k = (i + j) mod 3.
  CHECK(table[0] == 1 && table[1] == 0 && table[2] == 1 && table[3] == 1 && table[16] == 0 && table[17] == 1 && table[255] == 1);
  uint32_t dwords[kSliceHashTableDwords];
  pack_slice_hash_table(table, dwords);
  // Row 0: entries 1,0,1,1,0,1,1,0 in nibbles.
  CHECK(dwords[0] == 0x01101101u);
  for (uint32_t index = 0; index < 256; ++index) CHECK(((dwords[index / 8] >> (4 * (index % 8))) & 0xFu) == table[index]);
  IclTopology rev;
  CHECK(decode_topology(IclPlatform::IceLake, fuses(0, 1, 0x70, 0, 0), &rev) == MemStatus::Ok);   // pipe 0: 4, pipe 1: 1
  uint8_t table2[256];
  pixel_hash_table(rev, table2);
  for (uint32_t index = 0; index < 256; ++index) CHECK(table2[index] == (table[index] ^ 1u));
  uint32_t cmd[2] = {0, 0};
  CHECK(emit_slice_table_pointers(0x1040, cmd) && cmd[0] == 0x79200000 && cmd[1] == 0x1041);
  CHECK(!emit_slice_table_pointers(0x1044, cmd) && cmd[1] == 0x1041);
  emit_3d_mode_slice_hashing(cmd);
  CHECK(cmd[0] == 0x791E0000 && cmd[1] == 0x00400040);
  CHECK(context_pages(IclEngine::Rcs0) == 14 && context_pages(IclEngine::Vecs0) == 2);
  CHECK(urb_first_start_chunk(true) == 4 && urb_first_start_chunk(false) == 0);
}

static void test_engine_info() {
  CHECK(engine_info(IclEngine::Rcs0).base == 0x2000 && engine_info(IclEngine::Bcs0).base == 0x22000);
  CHECK(engine_info(IclEngine::Vcs0).base == 0x1C0000 && engine_info(IclEngine::Vcs2).base == 0x1D0000 && engine_info(IclEngine::Vcs2).instance == 2);
  CHECK(engine_info(IclEngine::Vecs0).base == 0x1C8000 && engine_info(IclEngine::Vecs0).engine_class == intel_mem::EngineClass::VideoEnhance);
}

int main() {
  test_decode_full_icl();
  test_decode_cut_down();
  test_decode_ehl();
  test_decode_invalid();
  test_read_fuses();
  test_steering();
  test_rpcs();
  test_hash();
  test_engine_info();
  if (g_failed) {
    printf("IntelIclTopologyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclTopologyTest: all passed\n");
  return 0;
}
