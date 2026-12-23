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

// Compute dispatch (docs/Hardware/Nvidia/TuringAndLater.md 11.6, TuringAndLater.Qmd.md): the class-to-layout table, the shared memory
// configuration and scratch formulas worked out by hand, the QMD of every layout checked word by word against the bit numbers the
// companion prints (written here as literals, not taken from the generated header), every refusal, and the compute set-up and launch
// methods decoded with MemoryAndFifo's pushbuffer reader.
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCompute.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushCommand;
using hardware::nv_memfifo::NvMemFifoPushKind;
using hardware::nv_memfifo::NvMemFifoPushReader;
using hardware::nv_memfifo::NvMemFifoPushWriter;

namespace {

// Bits hi:lo of a word array, as the companion numbers them.
uint64_t bits(const uint32_t* w, uint32_t hi, uint32_t lo) {
  uint64_t v = 0;
  for (uint32_t b = hi + 1; b-- > lo;) v = (v << 1) | ((w[b / 32] >> (b % 32)) & 1u);
  return v;
}

const NvTuringOccupancy& occupancy(uint8_t sm) {
  const NvTuringOccupancy* o = nv_turing_occupancy(sm);
  CHECK(o != nullptr);
  return *o;
}

void versions() {
  CHECK(nv_turing_qmd_version(0xc5c0).value() == NvTuringQmdVersion::V02_02);
  CHECK(nv_turing_qmd_version(0xc6c0).value() == NvTuringQmdVersion::V03_00);
  CHECK(nv_turing_qmd_version(0xc7c0).value() == NvTuringQmdVersion::V03_00);
  CHECK(nv_turing_qmd_version(0xc9c0).value() == NvTuringQmdVersion::V03_00);
  CHECK(nv_turing_qmd_version(0xcbc0).value() == NvTuringQmdVersion::V04_00);
  CHECK(nv_turing_qmd_version(0xcdc0).value() == NvTuringQmdVersion::V05_00);
  CHECK(nv_turing_qmd_version(0xcec0).value() == NvTuringQmdVersion::V05_00);
  CHECK(!nv_turing_qmd_version(0xc3c0).has_value());
  CHECK(!nv_turing_qmd_version(0xc597).has_value());
  CHECK(nv_turing_qmd_words(NvTuringQmdVersion::V02_02) == 64 && nv_turing_qmd_words(NvTuringQmdVersion::V05_00) == 96);
  const NvTuringQmdGridOffsets g2 = nv_turing_qmd_grid_offsets(NvTuringQmdVersion::V02_02);
  CHECK(g2.width == 48 && g2.height == 52 && g2.depth == 56);   // CTA_RASTER_WIDTH 415:384, HEIGHT 431:416, DEPTH 463:448
  const NvTuringQmdGridOffsets g4 = nv_turing_qmd_grid_offsets(NvTuringQmdVersion::V04_00);
  CHECK(g4.width == 128 && g4.height == 132 && g4.depth == 136);  // GRID_WIDTH 1055:1024, HEIGHT 1071:1056, DEPTH 1103:1088
  const NvTuringQmdGridOffsets g5 = nv_turing_qmd_grid_offsets(NvTuringQmdVersion::V05_00);
  CHECK(g5.width == 156 && g5.height == 160 && g5.depth == 164);  // 1279:1248, 1295:1280, 1327:1312
}

void shared_config() {
  // SM 7.5: 32 warps per SM, configurations 32 and 64 KiB. 64 threads (2 warps) using 16 KiB: 16 workgroups would fit by warps, but
  // only 64 KiB / 16 KiB = 4 by shared memory. MIN: one workgroup needs 16 KiB -> 32. TARGET: 4 x 16 KiB -> 64. MAX: 64.
  NvTuringSharedConfig c;
  const uint32_t block[3] = {64, 1, 1};
  CHECK(nv_turing_shared_config(occupancy(75), block, 16384, &c));
  CHECK(c.min_kib == 32 && c.target_kib == 64 && c.max_kib == 64);
  CHECK(nv_turing_shared_config_encode(32) == 9 && nv_turing_shared_config_encode(64) == 17);
  // SM 8.6 (0, 8, 16, 32, 64, 100): no shared memory -> 0 for MIN and TARGET.
  CHECK(nv_turing_shared_config(occupancy(86), block, 0, &c));
  CHECK(c.min_kib == 0 && c.target_kib == 0 && c.max_kib == 100);
  // 1024 threads (32 warps) with 40 KiB on SM 8.6: 48 / 32 = 1 workgroup -> 64 for both.
  const uint32_t big[3] = {32, 32, 1};
  CHECK(nv_turing_shared_config(occupancy(86), big, 40 * 1024, &c));
  CHECK(c.min_kib == 64 && c.target_kib == 64);
  const uint32_t zero[3] = {0, 1, 1};
  CHECK(!nv_turing_shared_config(occupancy(86), zero, 0, &c));
  const uint32_t huge[3] = {0xffffffffu, 0xffffffffu, 0xffffffffu};
  CHECK(!nv_turing_shared_config(occupancy(86), huge, 0, &c));   // the thread count overflows 64 bits
}

void local_memory() {
  NvTuringLocalMemory m;
  // SM 7.5 (32 warps): 16 bytes per thread -> 512 per warp; 512 * 32 * 2 = 32 KiB per TPC; 36 TPCs -> 1152 KiB (a multiple of 128 KiB).
  CHECK(nv_turing_local_memory(occupancy(75), 16, 0, 36, &m));
  CHECK(m.bytes_per_warp == 0x200 && m.bytes_per_tpc == 0x8000 && m.buffer_bytes == 36u * 0x8000u);
  // 20 bytes + 0x40 CRS -> 704 -> 0x400 per warp; 0x400 * 48 * 2 = 0x18000 per TPC; 3 TPCs = 0x48000 -> 0x60000.
  CHECK(nv_turing_local_memory(occupancy(86), 20, 0x40, 3, &m));
  CHECK(m.bytes_per_warp == 0x400 && m.bytes_per_tpc == 0x18000 && m.buffer_bytes == 0x60000);
  CHECK(!nv_turing_local_memory(occupancy(86), 16, 0, 0, &m));
  CHECK(!nv_turing_local_memory(occupancy(86), 0xffffffffu, 0xffffffffu, 0xffffffffu, &m));   // overflows
}

NvTuringDispatch sample_dispatch() {
  NvTuringDispatch d;
  d.program_address = 0x1234567890ull;
  d.register_count = 40;
  d.barrier_count = 1;
  d.block[0] = 64; d.block[1] = 2; d.block[2] = 1;
  d.grid[0] = 100; d.grid[1] = 3; d.grid[2] = 2;
  d.shared_bytes = 1000;               // -> 0x400
  d.local_bytes_per_thread = 20;       // -> 32
  d.constant_buffers[0] = {true, 0x2000000040ull, 0x100};
  d.constant_buffers[3] = {true, 0x40000ull, 0x10000};
  return d;
}

void qmd_v02_02() {
  uint32_t q[64 + 4];
  for (uint32_t& w : q) w = 0xdeadbeef;
  NvTuringDispatch d = sample_dispatch();
  d.crs_bytes_per_warp = 0x210;        // -> 0x400
  d.releases[0] = {true, 0x10000010ull, 0x55, false, false, true};
  d.releases[1] = {true, 0x10000104ull, 0x66, true, false, false};
  d.dependent = true;
  d.dependent_qmd = 0x3300ull;
  CHECK(nv_turing_build_qmd(0xc5c0, occupancy(75), d, ArrayView<uint32_t>(q)) == NvTuringQmdStatus::Ok);
  CHECK(q[64] == 0xdeadbeef && q[67] == 0xdeadbeef);   // words past the layout untouched
  CHECK(bits(q, 583, 580) == 2 && bits(q, 579, 576) == 2);                  // QMD_MAJOR_VERSION, QMD_VERSION
  CHECK(bits(q, 134, 134) == 1);                                            // SM_GLOBAL_CACHING_ENABLE
  CHECK(bits(q, 378, 378) == 1 && bits(q, 382, 382) == 0);                  // API_VISIBLE_CALL_LIMIT NO_CHECK, SAMPLER_INDEX INDEPENDENTLY
  CHECK(bits(q, 1567, 1536) == 0x34567890 && bits(q, 1584, 1568) == 0x12);  // PROGRAM_ADDRESS_LOWER/UPPER
  CHECK(bits(q, 656, 648) == 40 && bits(q, 959, 955) == 1);                 // REGISTER_COUNT_V, BARRIER_COUNT
  CHECK(bits(q, 607, 592) == 64 && bits(q, 623, 608) == 2 && bits(q, 639, 624) == 1);
  CHECK(bits(q, 415, 384) == 100 && bits(q, 431, 416) == 3 && bits(q, 463, 448) == 2);
  CHECK(bits(q, 561, 544) == 0x400);                                        // SHARED_MEMORY_SIZE rounded to 256
  CHECK(bits(q, 951, 928) == 32 && bits(q, 983, 960) == 0);                 // SHADER_LOCAL_MEMORY_LOW/HIGH_SIZE
  CHECK(bits(q, 1015, 992) == 0x400);                                       // SHADER_LOCAL_MEMORY_CRS_SIZE rounded to 0x200
  // 128 threads with 1 KiB on SM 7.5: MIN 32 KiB (9), TARGET 32 KiB (8 workgroups x 1 KiB fits), MAX 64 KiB (17).
  CHECK(bits(q, 568, 562) == 9 && bits(q, 663, 657) == 9 && bits(q, 575, 569) == 17);
  CHECK(bits(q, 640, 640) == 1 && bits(q, 643, 643) == 1 && bits(q, 641, 641) == 0);   // CONSTANT_BUFFER_VALID(0), (3)
  CHECK(bits(q, 1055, 1024) == 0x40 && bits(q, 1072, 1056) == 0x20 && bits(q, 1087, 1075) == 0x10);
  CHECK(bits(q, 1055 + 192, 1024 + 192) == 0x40000 && bits(q, 1087 + 192, 1075 + 192) == 0x1000);
  CHECK(bits(q, 138, 138) == 1 && bits(q, 139, 139) == 1);                  // SEMAPHORE_RELEASE_ENABLE0/1
  CHECK(bits(q, 767, 736) == 0x10000010 && bits(q, 775, 768) == 0 && bits(q, 799, 799) == 0 && bits(q, 831, 800) == 0x55);
  CHECK(bits(q, 863, 832) == 0x10000104 && bits(q, 895, 895) == 1 && bits(q, 927, 896) == 0x66);
  CHECK(bits(q, 366, 366) == 1);                                            // RELEASE_MEMBAR_TYPE FE_SYSMEMBAR
  CHECK(bits(q, 141, 141) == 1 && bits(q, 142, 142) == 1 && bits(q, 143, 143) == 1 && bits(q, 511, 480) == 0x33);
}

void qmd_v03_00() {
  uint32_t q[64];
  NvTuringDispatch d = sample_dispatch();
  d.releases[1] = {true, 0x10000100ull, 0x1122334455ull, false, true, true};
  d.dependent = true;
  d.dependent_qmd = 0x4400ull;
  d.dependent_action = NvTuringDependentAction::DecrementDependence;
  d.dependence_counter = 7;
  CHECK(nv_turing_build_qmd(0xc7c0, occupancy(86), d, ArrayView<uint32_t>(q)) == NvTuringQmdStatus::Ok);
  CHECK(bits(q, 583, 580) == 3 && bits(q, 579, 576) == 0 && bits(q, 134, 134) == 1);
  CHECK(bits(q, 656, 648) == 40 && bits(q, 767, 763) == 1);                 // REGISTER_COUNT_V, BARRIER_COUNT (767:763)
  CHECK(bits(q, 759, 736) == 32);                                           // SHADER_LOCAL_MEMORY_LOW_SIZE
  CHECK(bits(q, 157, 142) == 7);                                            // DEPENDENCE_COUNTER
  // SM 8.6 (48 warps; 0 8 16 32 64 100): 4 warps with 1 KiB -> MIN 8 (3), TARGET 12 x 1 KiB -> 16 (5), MAX 100 (26).
  CHECK(bits(q, 567, 562) == 3 && bits(q, 662, 657) == 5 && bits(q, 574, 569) == 26);
  CHECK(bits(q, 823, 823) == 0 && bits(q, 951, 951) == 1);                  // RELEASE0_ENABLE off, RELEASE1_ENABLE on
  CHECK(bits(q, 927, 896) == 0x10000100 && bits(q, 935, 928) == 0);
  CHECK(bits(q, 959, 958) == 0 && bits(q, 947, 947) == 1 && bits(q, 957, 957) == 1);   // four words, FE_SYSMEMBAR, PAYLOAD64B
  CHECK(bits(q, 991, 960) == 0x22334455 && bits(q, 1023, 992) == 0x11);
  CHECK(bits(q, 512, 512) == 1 && bits(q, 515, 513) == 4 && bits(q, 511, 480) == 0x44);
  CHECK(bits(q, 1087, 1075) == 0x10 && bits(q, 1055, 1024) == 0x40);
}

void qmd_v04_00() {
  uint32_t q[96];
  NvTuringDispatch d = sample_dispatch();
  d.releases[0] = {true, 0x123456789000ull, 9, true, false, false};
  d.dependent = true;
  d.dependent_qmd = 0x5500ull;
  CHECK(nv_turing_build_qmd(0xcbc0, occupancy(90), d, ArrayView<uint32_t>(q)) == NvTuringQmdStatus::Ok);
  CHECK(bits(q, 583, 580) == 4 && bits(q, 579, 576) == 0);
  CHECK(bits(q, 1247, 1216) == 0x34567890 && bits(q, 1272, 1248) == 0x12);   // PROGRAM_ADDRESS_LOWER/UPPER
  CHECK(bits(q, 1208, 1200) == 40 && bits(q, 1215, 1211) == 1);
  CHECK(bits(q, 1167, 1152) == 64 && bits(q, 1183, 1168) == 2 && bits(q, 1199, 1184) == 1);
  CHECK(bits(q, 1055, 1024) == 100 && bits(q, 1071, 1056) == 3 && bits(q, 1103, 1088) == 2);
  CHECK(bits(q, 601, 584) == 0x400 && bits(q, 535, 512) == 32);
  CHECK(bits(q, 416, 416) == 1 && bits(q, 428, 428) == 1);                   // CONSTANT_BUFFER_VALID(0), (3) at 416 + 4*i
  CHECK(bits(q, 1567, 1536) == (0x2000000040ull >> 6) && bits(q, 1599, 1587) == 0x10);
  CHECK(bits(q, 1567 + 192, 1536 + 192) == (0x40000 >> 6));
  CHECK(bits(q, 320, 320) == 1 && bits(q, 322, 321) == 1);                   // RELEASE_ENABLE(0), STRUCTURE_SIZE ONE_WORD
  CHECK(bits(q, 671, 640) == 0x56789000 && bits(q, 696, 672) == 0x1234 && bits(q, 735, 704) == 9);
  CHECK(bits(q, 368, 368) == 1 && bits(q, 371, 369) == 3 && bits(q, 479, 448) == 0x55);
  CHECK(bits(q, 134, 134) == 0);
}

void qmd_v05_00() {
  uint32_t q[96];
  NvTuringDispatch d = sample_dispatch();
  d.dependent = true;
  d.dependent_qmd = 0x6600ull;
  CHECK(nv_turing_build_qmd(0xcec0, occupancy(120), d, ArrayView<uint32_t>(q)) == NvTuringQmdStatus::Ok);
  CHECK(bits(q, 471, 468) == 5 && bits(q, 467, 464) == 0);
  CHECK(bits(q, 153, 151) == 2 && bits(q, 149, 144) == 0x1f);               // QMD_TYPE GRID_CTA, QMD_GROUP_ID 0x1f
  CHECK(bits(q, 1055, 1024) == 0x23456789 && bits(q, 1076, 1056) == 1);   // PROGRAM_ADDRESS_LOWER/UPPER_SHIFTED4
  CHECK(bits(q, 1136, 1128) == 40 && bits(q, 1141, 1137) == 1);
  CHECK(bits(q, 1103, 1088) == 64 && bits(q, 1119, 1104) == 2 && bits(q, 1127, 1120) == 1);
  CHECK(bits(q, 1279, 1248) == 100 && bits(q, 1295, 1280) == 3 && bits(q, 1327, 1312) == 2);
  CHECK(bits(q, 1162, 1152) == (0x400 >> 7) && bits(q, 1199, 1184) == 2);   // SHARED_MEMORY_SIZE_SHIFTED7, LOCAL_LOW_SIZE_SHIFTED4
  CHECK(bits(q, 1856, 1856) == 1 && bits(q, 1868, 1868) == 1);
  CHECK(bits(q, 1375, 1344) == (0x2000000040ull >> 6) && bits(q, 1407, 1395) == 0x10);
  CHECK(bits(q, 336, 336) == 1 && bits(q, 339, 337) == 3 && bits(q, 415, 384) == 0x66);
  CHECK(bits(q, 456, 456) == 1);
}

void qmd_failures() {
  uint32_t q[96];
  const NvTuringOccupancy& o = occupancy(75);
  auto build = [&](uint16_t cls, const NvTuringDispatch& d) {
    for (uint32_t& w : q) w = 0xffffffffu;
    const NvTuringQmdStatus s = nv_turing_build_qmd(cls, cls >= 0xcbc0 ? occupancy(90) : cls == 0xc5c0 ? o : occupancy(86), d,
                                                    ArrayView<uint32_t>(q));
    if (s != NvTuringQmdStatus::Ok) {
      for (uint32_t i = 0; i < nv_turing_qmd_words(nv_turing_qmd_version(cls).value()); ++i) CHECK(q[i] == 0);
    }
    return s;
  };
  NvTuringDispatch d = sample_dispatch();
  CHECK(nv_turing_build_qmd(0xc3c0, o, d, ArrayView<uint32_t>(q)) == NvTuringQmdStatus::UnknownClass);
  CHECK(nv_turing_build_qmd(0xcbc0, occupancy(90), d, ArrayView<uint32_t>(q, 64)) == NvTuringQmdStatus::ShortBuffer);
  d.program_address = 0x1008;
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::Misaligned);
  CHECK(build(0xcdc0, d) == NvTuringQmdStatus::Misaligned);
  d = sample_dispatch();
  d.constant_buffers[1] = {true, 0x1020, 0x100};
  CHECK(build(0xc6c0, d) == NvTuringQmdStatus::Misaligned);
  d.constant_buffers[1] = {true, 0x1000, 0x104};
  CHECK(build(0xc6c0, d) == NvTuringQmdStatus::Misaligned);
  d.constant_buffers[1] = {true, 0x1000, 0x20000};        // 0x2000 does not fit 13 bits
  CHECK(build(0xc6c0, d) == NvTuringQmdStatus::DoesNotFit);
  d = sample_dispatch();
  d.block[1] = 0;
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::BadArgument);
  d = sample_dispatch();
  d.shared_bytes = 64 * 1024 + 1;                           // above SM 7.5's 64 KiB
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::BadArgument);
  d = sample_dispatch();
  d.register_count = 512;                                   // REGISTER_COUNT_V is 9 bits
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::DoesNotFit);
  d = sample_dispatch();
  d.grid[1] = 0x10000;                                      // CTA_RASTER_HEIGHT is 16 bits
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::DoesNotFit);
  d = sample_dispatch();
  d.block[2] = 0x100;                                       // CTA_THREAD_DIMENSION2 is 8 bits on 5.0 only
  CHECK(build(0xcec0, d) == NvTuringQmdStatus::DoesNotFit);
  CHECK(build(0xcbc0, d) == NvTuringQmdStatus::Ok);
  d = sample_dispatch();
  d.program_address = 1ull << 49;                           // above the 17-bit PROGRAM_ADDRESS_UPPER of 2.2
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::DoesNotFit);
  CHECK(build(0xcbc0, d) == NvTuringQmdStatus::Ok);         // 25 bits on 4.0
  d = sample_dispatch();
  d.crs_bytes_per_warp = 0x200;
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::BadArgument);
  d = sample_dispatch();
  d.releases[0] = {true, 0x1000, 1, false, true, false};    // 64-bit payload on 2.2
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::BadArgument);
  d.releases[0] = {true, 0x1000, 0x100000000ull, false, false, false};
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::DoesNotFit);
  d.releases[0] = {true, 0x1008, 1, false, false, false};   // four words need 16-byte alignment
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::Misaligned);
  d.releases[0] = {true, 0x1004, 1, true, false, false};    // one word: 4 bytes are enough
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::Ok);
  d = sample_dispatch();
  d.dependent = true;
  d.dependent_qmd = 0x1080;
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::Misaligned);
  d.dependent_qmd = 0x100ull << 32;                         // pointer >> 8 does not fit 32 bits
  CHECK(build(0xc7c0, d) == NvTuringQmdStatus::DoesNotFit);
  d.dependent_qmd = 0x1000;
  d.dependent_action = NvTuringDependentAction::DecrementDependence;
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::BadArgument);
  d = sample_dispatch();
  d.dependence_counter = 1;
  CHECK(build(0xc5c0, d) == NvTuringQmdStatus::BadArgument);
  CHECK(nv_turing_qmd_status_name(NvTuringQmdStatus::DoesNotFit)[0] != '?');
}

// Decodes the stream into a flat list of (method, value) pairs as the PBDMA delivers them.
struct Delivered {
  uint32_t subc, method, value;
};
uint32_t decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, Delivered* out, uint32_t max) {
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand cmd;
  uint32_t n = 0;
  while (reader.next(&cmd)) {
    if (cmd.kind == NvMemFifoPushKind::Immediate) {
      if (n < max) out[n] = {cmd.subchannel, cmd.method, cmd.value};
      ++n;
      continue;
    }
    for (uint64_t i = 0; i < cmd.data.size(); ++i) {
      const uint32_t m = cmd.kind == NvMemFifoPushKind::Increasing ? cmd.method + 4 * static_cast<uint32_t>(i)
                         : cmd.kind == NvMemFifoPushKind::NonIncreasing ? cmd.method
                         : (i == 0 ? cmd.method : cmd.method + 4);
      if (n < max) out[n] = {cmd.subchannel, m, cmd.data[i]};
      ++n;
    }
  }
  CHECK(reader.error() == hardware::nv_memfifo::NvMemFifoPushError::None);
  return n;
}

void push_methods() {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(0x164, &chip));
  uint32_t buffer[128];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  NvTuringComputeSetup setup;
  setup.local_memory_address = 0x7700000000ull;
  setup.local_memory_bytes_per_tpc = 0x18000;
  setup.texture_header_pool = 0x88000ull;
  setup.texture_header_count = 1024;
  setup.sampler_pool = 0x99000ull;
  setup.sampler_count = 64;
  CHECK(nv_turing_compute_init(push, 0xc5c0, setup));
  Delivered d[64];
  uint32_t n = decode(chip, push.words(), d, 64);
  const Delivered want[] = {
      {1, 0x0000, 0xc5c0},
      {1, 0x02a0, 0}, {1, 0x02a4, 0xfe000000u},          // SET_SHADER_SHARED_MEMORY_WINDOW_A/B
      {1, 0x07b0, 0}, {1, 0x07b4, 0xff000000u},          // SET_SHADER_LOCAL_MEMORY_WINDOW_A/B
      {1, 0x0790, 0x77}, {1, 0x0794, 0},                 // SET_SHADER_LOCAL_MEMORY_A/B
      {1, 0x02e4, 0}, {1, 0x02e8, 0x18000}, {1, 0x02ec, 0xff},
      {1, 0x1574, 0}, {1, 0x1578, 0x88000}, {1, 0x157c, 1023},
      {1, 0x0244, 0},
      {1, 0x155c, 0}, {1, 0x1560, 0x99000}, {1, 0x1564, 63},
      {1, 0x1424, 0},
  };
  CHECK(n == sizeof(want) / sizeof(want[0]));
  for (uint32_t i = 0; i < n && i < sizeof(want) / sizeof(want[0]); ++i) {
    CHECK(d[i].subc == want[i].subc && d[i].method == want[i].method && d[i].value == want[i].value);
  }
  // Hopper: the shared window moves to 4 GiB.
  push.reset();
  CHECK(nv_turing_compute_init(push, 0xcbc0, NvTuringComputeSetup{}));
  n = decode(chip, push.words(), d, 64);
  CHECK(n == 5 && d[1].value == 1 && d[2].value == 0);

  push.reset();
  CHECK(nv_turing_compute_launch(push, 0xc5c0, 0x12345600ull));
  n = decode(chip, push.words(), d, 64);
  CHECK(n == 2 && d[0].method == 0x02b4 && d[0].value == 0x123456 && d[1].method == 0x02bc && d[1].value == 3);
  push.reset();
  CHECK(nv_turing_compute_launch(push, 0xc9c0, 0x12345600ull));
  n = decode(chip, push.words(), d, 64);
  CHECK(n == 2 && d[1].method == 0x02c0 && d[1].value == 3);

  // Refusals leave the stream as it was.
  push.reset();
  CHECK(nv_turing_compute_launch(push, 0xc9c0, 0x12345680ull) == false);
  CHECK(nv_turing_compute_launch(push, 0xc9c0, 1ull << 40) == false);
  CHECK(nv_turing_compute_launch(push, 0xc597, 0x1000) == false);
  CHECK(push.size() == 0 && !push.failed());
  NvTuringComputeSetup bad = setup;
  bad.texture_header_count = 0;
  CHECK(!nv_turing_compute_init(push, 0xc5c0, bad));
  bad = setup;
  bad.sampler_count = 0x100001;
  CHECK(!nv_turing_compute_init(push, 0xc5c0, bad));
  CHECK(push.size() == 0);
  // A buffer that runs out in the middle: the partial group is taken back.
  uint32_t small[10];
  NvMemFifoPushWriter tight(chip, ArrayView<uint32_t>(small));
  CHECK(tight.nop());
  CHECK(!nv_turing_compute_init(tight, 0xc5c0, setup));
  CHECK(tight.size() == 1 && !tight.failed());
}

}  // namespace

int main() {
  versions();
  shared_config();
  local_memory();
  qmd_v02_02();
  qmd_v03_00();
  qmd_v04_00();
  qmd_v05_00();
  qmd_failures();
  push_methods();
  return nvturingtest::report("NvTuringComputeTest");
}
