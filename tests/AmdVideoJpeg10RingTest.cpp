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

// Host test of the JPEG 1.0 (Raven) ring packets of the AMD video unit (AmdVideoJpeg10Ring) against docs/Hardware/AMD/VideoCodecs.md
// sections 10.8.1 and 10.8.4 and VideoCodecs.Sequences.md section 7: the absolute register numbers from Raven's VCN bases, the 64-dword
// patch area dword by dword, the external-register rule at the edges of both direct ranges, the fence, IB, submission markers, register
// wait and ring test, refused arguments, and every truncated output buffer (the writer stops, never writes past its end).
#include <stdio.h>
#include <vector>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg10Ring.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Raven's VCN segment bases.
const uint32_t kBases[2] = {0x7800, 0x7E00};
constexpr uint64_t kRing = 0x0000008000A00000ull;

constexpr uint32_t P(uint32_t reg, uint32_t type, uint32_t cond = 0) { return reg | (cond << 24) | (type << 28); }

// The absolute dwords of the VCN 1.0 header's segment-1 registers.
constexpr uint32_t kExt = 0x8317, kCntl = 0x830A, kRptr = 0x8257, kRdLo = 0x8310, kRdHi = 0x8311, kWrLo = 0x830E, kWrHi = 0x830F,
                   kRef = 0x8312, kTimer = 0x8313, kCmd = 0x802C, kData0 = 0x802D, kData1 = 0x802E, kIbVmid = 0x8307,
                   kJpegVmid = 0x825D, kIbLo = 0x8305, kIbHi = 0x8306, kIbSize = 0x830B, kStatus = 0x831A, kPitch = 0x8022;

struct Fixture {
  RegisterModel mmio{"mmio", 0x40000};
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  Jpeg10RingRegs r;
  bool ok = false;
  Fixture() { ok = jpeg10_ring_regs(regs, &r); }
};

std::vector<uint32_t> written(const DwordWriter& w) {
  std::vector<uint32_t> out;
  for (uint32_t v : w.written()) out.push_back(v);
  return out;
}

void test_regs() {
  Fixture f;
  CHECK(f.ok);
  CHECK_EQ(f.r.external_reg_base, kExt);
  CHECK_EQ(f.r.rb_cntl, kCntl);
  CHECK_EQ(f.r.rb_rptr, kRptr);
  CHECK_EQ(f.r.mem_rd_low, kRdLo);
  CHECK_EQ(f.r.mem_rd_high, kRdHi);
  CHECK_EQ(f.r.mem_wr_low, kWrLo);
  CHECK_EQ(f.r.mem_wr_high, kWrHi);
  CHECK_EQ(f.r.ref_data, kRef);
  CHECK_EQ(f.r.cond_rd_timer, kTimer);
  CHECK_EQ(f.r.gpcom_cmd, kCmd);
  CHECK_EQ(f.r.gpcom_data0, kData0);
  CHECK_EQ(f.r.gpcom_data1, kData1);
  CHECK_EQ(f.r.ib_vmid, kIbVmid);
  CHECK_EQ(f.r.jpeg_vmid, kJpegVmid);
  CHECK_EQ(f.r.ib_low, kIbLo);
  CHECK_EQ(f.r.ib_high, kIbHi);
  CHECK_EQ(f.r.ib_size, kIbSize);
  CHECK_EQ(f.r.jrbc_status, kStatus);
  CHECK_EQ(f.r.jpeg_pitch, kPitch);
  // No segment-1 base, a space too short, or a base that pushes the registers past PACKETJ's 18-bit register field: refused.
  RegisterModel mmio{"mmio", 0x40000};
  const uint32_t one[1] = {0x7800};
  AmdVideoRegisters no_base{mmio, ArrayView<const uint32_t>(one, 1)};
  Jpeg10RingRegs r;
  CHECK(!jpeg10_ring_regs(no_base, &r));
  RegisterModel small{"small", 0x20000};
  AmdVideoRegisters short_space{small, ArrayView<const uint32_t>(kBases, 2)};
  CHECK(!jpeg10_ring_regs(short_space, &r));
  RegisterModel big{"big", 0x200000};
  const uint32_t high[2] = {0x7800, 0x3FC00};
  AmdVideoRegisters too_high{big, ArrayView<const uint32_t>(high, 2)};
  CHECK(!jpeg10_ring_regs(too_high, &r));
}

void test_patch() {
  Fixture f;
  uint32_t buffer[80] = {};
  DwordWriter w{ArrayView<uint32_t>(buffer, 80)};
  jpeg10_patch(w, f.r, kRing);
  CHECK(w.ok());
  CHECK_EQ(w.position(), kJpeg10PatchDwords);
  std::vector<uint32_t> expected = {
      P(kExt, 0), 0, P(kRdLo, 0), 0x00A00000,                      // 1: MEM_RD_64BIT_BAR_LOW = ring (byte 0x20C40: a direct register)
      P(kExt, 0), 0, P(kRdHi, 0), 0x80,                            // 2
      0x20000000, 0, 0x20000000, 0, 0x20000000, 0,                 // 3-5: memory reads
      P(kExt, 0), 0, P(kCntl, 0), 0x13,                            // 6
      P(kExt, 0), 0, P(kRef, 0), 1,                                // 7
      P(kTimer, 0), 0x01400200, P(kRef, 0), 1, P(kExt, 0), 0, P(kCntl, 3), 1,   // 8: conditional read of RB_CNTL, mask 1
  };
  for (int i = 0; i < 13; ++i) {                                   // 9-21
    expected.push_back(0x60000000);
    expected.push_back(0);
  }
  for (uint32_t v : {P(kExt, 0), 0u, P(kRptr, 0), 0u, P(kExt, 0), 0u, P(kCntl, 0), 0x12u}) expected.push_back(v);   // 22, 23
  CHECK_EQ(expected.size(), 64);
  CHECK(written(w) == expected);
  // Every truncation: the writer stops at its end and reports it.
  for (uint32_t n = 0; n < kJpeg10PatchDwords; ++n) {
    uint32_t small[64] = {};
    DwordWriter t{ArrayView<uint32_t>(small, n)};
    jpeg10_patch(t, f.r, kRing);
    CHECK(!t.ok());
    CHECK_EQ(t.position(), n);
  }
}

void test_external_rule() {
  Fixture f;
  struct Case {
    uint32_t dword;
    bool direct;
  };
  // Byte ranges 0x1F800-0x21FFF and 0x1E000-0x1E1FF are written directly; their neighbours through the byte address.
  const Case cases[] = {{0x1F7FC / 4, false}, {0x1F800 / 4, true}, {0x21FFC / 4, true}, {0x22000 / 4, false},
                        {0x1DFFC / 4, false}, {0x1E000 / 4, true}, {0x1E1FC / 4, true}, {0x1E200 / 4, false}, {0, false}};
  for (const Case& c : cases) {
    uint32_t buffer[8] = {};
    DwordWriter w{ArrayView<uint32_t>(buffer, 8)};
    jpeg10_reg_write(w, f.r, c.dword, 0xABCD);
    const std::vector<uint32_t> expected =
        c.direct ? std::vector<uint32_t>{P(kExt, 0), 0, P(c.dword, 0), 0xABCD} : std::vector<uint32_t>{P(kExt, 0), c.dword << 2, P(0, 0), 0xABCD};
    CHECK(written(w) == expected);
  }
  uint32_t buffer[8] = {};
  DwordWriter w{ArrayView<uint32_t>(buffer, 8)};
  jpeg10_reg_wait(w, f.r, 0x1000, 0x5, 0xF);
  CHECK(written(w) == (std::vector<uint32_t>{P(kTimer, 0), 0x01400200, P(kRef, 0), 5, P(kExt, 0), 0x4000, P(0, 3), 0xF}));
}

void test_fence_ib_markers() {
  Fixture f;
  {
    uint32_t buffer[40] = {};
    DwordWriter w{ArrayView<uint32_t>(buffer, 40)};
    jpeg10_fence(w, f.r, 0x0000001234567800ull, 0x42);
    CHECK_EQ(w.position(), kJpeg10FenceDwords);
    CHECK(written(w) == (std::vector<uint32_t>{
                            P(kData0, 0), 0x42, P(kData1, 0), 0x42, P(kWrLo, 0), 0x34567800, P(kWrHi, 0), 0x12, P(kCmd, 0), 8,
                            P(kCmd, 4), 0,                                             // the memory write
                            P(kTimer, 0), 0x01400200, P(kRef, 0), 0x42, P(kRdLo, 0), 0x34567800, P(kRdHi, 0), 0x12,
                            P(0, 2, 3), 0xFFFFFFFF,                                    // wait until the fence reads back
                            P(kExt, 0), 0x3fbc, P(0, 0), 1,                            // the unnamed dword 0x3fbc
                            P(0, 7), 0}));                                             // trap
    for (uint32_t n = 0; n < kJpeg10FenceDwords; ++n) {
      uint32_t small[32] = {};
      DwordWriter t{ArrayView<uint32_t>(small, n)};
      jpeg10_fence(t, f.r, 0x1000, 1);
      CHECK(!t.ok());
    }
  }
  {
    uint32_t buffer[32] = {};
    DwordWriter w{ArrayView<uint32_t>(buffer, 32)};
    CHECK(jpeg10_ib(w, f.r, 5, 0x0000000100002000ull, 0x40, kRing));
    CHECK_EQ(w.position(), kJpeg10IbDwords);
    CHECK(written(w) == (std::vector<uint32_t>{P(kIbVmid, 0), 0, P(kJpegVmid, 0), 0x55, P(kIbLo, 0), 0x2000, P(kIbHi, 0), 1,
                                               P(kIbSize, 0), 0x40, P(kRdLo, 0), 0x00A00000, P(kRdHi, 0), 0x80, P(0, 2), 0,
                                               P(kTimer, 0), 0x01400200, P(kRef, 0), 2, P(kStatus, 3, 3), 2}));
    DwordWriter refused{ArrayView<uint32_t>(buffer, 32)};
    CHECK(!jpeg10_ib(refused, f.r, 16, 0x2000, 0x40, kRing));
    CHECK(!jpeg10_ib(refused, f.r, 0, 0x2000, 0x100000, kRing));
    CHECK_EQ(refused.position(), 0);
    CHECK(jpeg10_ib(refused, f.r, 15, 0x2000, 0xFFFFF, kRing));
  }
  {
    uint32_t buffer[16] = {};
    DwordWriter w{ArrayView<uint32_t>(buffer, 16)};
    jpeg10_submission_start(w, f.r);
    jpeg10_submission_end(w, f.r);
    jpeg10_ring_test(w, f.r);
    CHECK(written(w) == (std::vector<uint32_t>{P(kExt, 0), 0x68e04, P(0, 0), 0x80010000, P(kExt, 0), 0x68e04, P(0, 0), 0x00010000,
                                               P(kPitch, 0), 0xABADCAFE}));
  }
}

}  // namespace

int main() {
  test_regs();
  test_patch();
  test_external_rule();
  test_fence_ib_markers();
  if (g_failed != 0) {
    printf("AmdVideoJpeg10RingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoJpeg10RingTest: all passed\n");
  return 0;
}
