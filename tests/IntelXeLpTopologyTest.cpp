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

// Fuse decoding of docs/Hardware/Intel/Gen12XeLP.md section 7.2 (and the pipe counts of 11.3), against the GT model.
#include <stdio.h>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

static XeLpFuseRegisters fuses(uint32_t mirror, uint32_t eu, uint32_t slice, uint32_t dss, uint32_t media) {
  XeLpFuseRegisters f;
  f.mirror_fuse3 = mirror, f.eu_disable = eu, f.slice_enable = slice, f.dss_enable = dss, f.vebox_vdbox = media;
  return f;
}

static void test_decode() {
  const XeLpIdentity tgl = id_of(0x9a49);
  XeLpTopology t;
  // A full GT2: six DSS, all EUs, all banks, VCS0 VCS2 VECS0 present (VCS1 VCS3 fused: bits 1 and 3 set; and every bit the platform has not).
  CHECK(decode_topology(tgl, fuses(0x0, 0x00, 0x1, 0x3f, 0xFFFEFFFAu & 0x000F00FFu), &t) == MemStatus::Ok);
  CHECK(t.slice_mask == 1 && t.dss_mask == 0x3f && t.dss_count() == 6 && t.eus_per_dss == 16 && t.eu_count() == 96);
  CHECK(t.eu_mask == 0xFFFF && t.l3_bank_pairs == 0xF && t.first_dss() == 0);
  CHECK(t.video == 0x5 && t.video_enhance == 0x1);
  CHECK(t.pipe_dss(0) == 2 && t.pipe_dss(1) == 2 && t.pipe_dss(2) == 2 && t.pipe_dss(3) == 0);
  // SFC: VCS0 and VCS2 are even, both have access; VECS0 always.
  CHECK(t.video_sfc == 0x5 && t.video_enhance_sfc == 0x1);
  CHECK(XeLpTopology::sfc_of_video(2) == 1 && XeLpTopology::sfc_of_video_enhance(0) == 0);
  // The fuse bit of a box the platform cannot have does not make it present: Tiger Lake has no VCS1, whatever the fuse says.
  CHECK(decode_topology(tgl, fuses(0, 0, 1, 0x3f, 0x0), &t) == MemStatus::Ok && t.video == 0x5 && t.video_enhance == 0x1);
  // VCS0 fused off: VCS2 keeps access (even). EU pairs 1 and 7 off: 12 EUs per DSS. Banks 0 and 2 off.
  CHECK(decode_topology(tgl, fuses(0x5, 0x82, 1, 0x3c, 0x1), &t) == MemStatus::Ok);
  CHECK(t.video == 0x4 && t.video_sfc == 0x4 && t.eus_per_dss == 12 && t.eu_mask == 0x3FF3 && t.l3_bank_pairs == 0xA);
  CHECK(t.first_dss() == 2 && t.pipe_dss(0) == 0 && t.pipe_dss(1) == 2 && t.pipe_dss(2) == 2);
  CHECK(t.mirror_fuse3 == 0x5 && t.steering().dss_mask == 0x3c && t.steering().mirror_fuse3 == 0x5);
  // Rocket Lake: only VCS0 is possible (1.3), whatever the other fuse bits say.
  const XeLpIdentity rkl = id_of(0x4c8a);
  CHECK(decode_topology(rkl, fuses(0xc, 0, 1, 0x3, 0x0), &t) == MemStatus::Ok && t.video == 0x1 && t.dss_count() == 2);
  // Rocket Lake GT1 has two DSS at most; three is impossible.
  CHECK(decode_topology(rkl, fuses(0, 0, 1, 0x7, 0), &t) == MemStatus::Invalid);
  CHECK(decode_topology(id_of(0x4c8c), fuses(0, 0, 1, 0x3, 0), &t) == MemStatus::Invalid);
  CHECK(decode_topology(id_of(0x4c8c), fuses(0, 0, 1, 0x2, 0), &t) == MemStatus::Ok && t.first_dss() == 1);
  // Refusals: all-ones (dead), two slices, no slice, no DSS, a DSS bit above six, every EU pair off, bad arguments.
  XeLpTopology keep;
  keep.dss_mask = 0x11;
  CHECK(decode_topology(tgl, fuses(0xFFFFFFFFu, 0, 1, 0x3f, 0), &keep) == MemStatus::Dead);
  CHECK(decode_topology(tgl, fuses(0, 0, 1, 0x3f, 0xFFFFFFFFu), &keep) == MemStatus::Dead);
  CHECK(decode_topology(tgl, fuses(0, 0, 3, 0x3f, 0), &keep) == MemStatus::Invalid);
  CHECK(decode_topology(tgl, fuses(0, 0, 0, 0x3f, 0), &keep) == MemStatus::Invalid);
  CHECK(decode_topology(tgl, fuses(0, 0, 1, 0x0, 0), &keep) == MemStatus::Invalid);
  CHECK(decode_topology(tgl, fuses(0, 0, 1, 0x40, 0), &keep) == MemStatus::Invalid);
  CHECK(decode_topology(tgl, fuses(0, 0xFF, 1, 0x3f, 0), &keep) == MemStatus::Invalid);
  CHECK(decode_topology(XeLpIdentity{}, fuses(0, 0, 1, 0x3f, 0), &keep) == MemStatus::BadArgument);
  CHECK(decode_topology(tgl, fuses(0, 0, 1, 0x3f, 0), nullptr) == MemStatus::BadArgument);
  CHECK(keep.dss_mask == 0x11);   // untouched on failure
}

static void test_read() {
  // Through the uncore: the five registers in order, with the GT well.
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  gt.set_fuses(0x0, 0x00, 0x1, 0x0f, 0x000A);   // VCS1, VCS3 fused; four DSS
  XeLpTopology t;
  CHECK(read_topology(gt.rig.uncore, id_of(0x9a49), &t) == MemStatus::Ok);
  CHECK(t.dss_mask == 0x0f && t.video == 0x5 && t.video_enhance == 0x1 && t.eus_per_dss == 16);
  std::vector<uint64_t> reads;
  for (const auto& a : gt.regs.accesses())
    if (!a.write && a.offset >= 0x9118 && a.offset <= 0x9140) reads.push_back(a.offset);
  CHECK(reads == (std::vector<uint64_t>{0x9118, 0x9134, 0x9138, 0x913c, 0x9140}));
  CHECK(gt.regs.violations().empty());
  // A dead device.
  gt.regs.set_dead(true);
  CHECK(read_topology(gt.rig.uncore, id_of(0x9a49), &t) != MemStatus::Ok);
  CHECK(read_fuses(gt.rig.uncore, nullptr) == MemStatus::BadArgument);
}

int main() {
  test_decode();
  test_read();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpTopologyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpTopologyTest: all passed\n");
  return 0;
}
