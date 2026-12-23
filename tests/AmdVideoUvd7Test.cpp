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

// Host test of the UVD 7 bring-up of the AMD video unit (AmdVideoUvd7) against docs/Hardware/AMD/VideoCodecs.md sections 7.4 and 9.2 and
// VideoCodecs.Sequences.md sections 2.1 and 3: the exact register writes of the start (driver load and PSP load) worked out by hand from the
// step table, with every delay; two instances with their own segment bases; the boot retries and the boot timeout with nothing left
// running; the stop; a dead device, a space that ends before the block, and refused configurations.
#include <stdio.h>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd7.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Vega 10 UVD segment bases (dwords); instance 1 of Vega 20 is modelled 0x2000 dwords further.
constexpr uint32_t kSeg1 = 0x7E00;
const uint32_t kBases0[] = {0x7800, kSeg1};
const uint32_t kBases1[] = {0x9800, kSeg1 + 0x2000};

// UVD 7 registers, segment 1 (uvd_7_0_offset.h, from the register companion).
constexpr uint32_t kPowerStatus = 0x00C4, kUdec = 0x03D3, kUdecDb = 0x03D4, kUdecDbw = 0x03D5, kCache1Lo = 0x03EC, kCache1Hi = 0x03ED,
                   kCache2Lo = 0x03F0, kCache2Hi = 0x03F1, kRbBaseLo2 = 0x0421, kRbBaseHi2 = 0x0422, kRbSize2 = 0x0423, kRbRptr2 = 0x0424,
                   kRbWptr2 = 0x0425, kRbBaseLo = 0x0426, kRbBaseHi = 0x0427, kRbSize = 0x0428, kRbRptr = 0x0429, kRbWptr = 0x042A,
                   kCacheHi = 0x045E, kCacheLo = 0x045F, kRbBarHi = 0x0468, kRbBarLo = 0x0469, kCgcCtrl = 0x052C, kScratch4 = 0x0538,
                   kLmiCtrl2 = 0x053D, kMastint = 0x0540, kLmiCtrl = 0x0566, kLmiSwap = 0x056D, kMpSwap = 0x056F, kMuxA0 = 0x0579,
                   kMuxA1 = 0x057A, kMuxB0 = 0x057B, kMuxB1 = 0x057C, kMux = 0x057D, kAlu = 0x057E, kOffset0 = 0x0582, kSize0 = 0x0583,
                   kOffset1 = 0x0584, kSize1 = 0x0585, kOffset2 = 0x0586, kSize2 = 0x0587, kVcpuCntl = 0x0598, kSoftReset = 0x05A0,
                   kRbcRptr = 0x05A4, kRbcWptr = 0x05A5, kRbcWptrCntl = 0x05A6, kRbcCntl = 0x05A9, kRbcRptrAddr = 0x05AA, kStatus = 0x05AF;

constexpr uint64_t R(uint32_t dword, uint32_t seg1 = kSeg1) { return uint64_t{seg1 + dword} * 4; }

// A UVD whose VCPU reports running (UVD_STATUS bit 1) once its clock is on and its reset has been released `boots_after` + 1 times.
struct Instance {
  Instance(RegisterModel& mmio, const uint32_t* bases, uint32_t seg1) : mmio(mmio), seg1(seg1), regs(mmio, ArrayView<const uint32_t>(bases, 2)) {
    mmio.define(R(kSoftReset, seg1)).on_write([this](uint64_t v) {
      const bool reset = (v & 8) != 0;
      if (vcpu_in_reset && !reset) ++releases;
      vcpu_in_reset = reset;
    });
    mmio.define(R(kStatus, seg1)).on_read([this](uint64_t v) {
      const bool running = !never_boots && !vcpu_in_reset && (this->mmio.peek(R(kVcpuCntl, this->seg1)) & 0x200) != 0 &&
                           releases > boots_after;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
  }
  RegisterModel& mmio;
  uint32_t seg1;
  AmdVideoRegisters regs;
  uint32_t releases = 0, boots_after = 0;
  bool never_boots = false, vcpu_in_reset = true;
};

struct Bench {
  drivertest::EventLog log;
  RegisterModel mmio{"mmio", 0x100000, &log};
  drivertest::FakeDriverTime time;
  Instance i0{mmio, kBases0, kSeg1};
  Instance i1{mmio, kBases1, kSeg1 + 0x2000};
  AmdVideoUvd7 uvd0{i0.regs, time};
  AmdVideoUvd7 uvd1{i1.regs, time};
};

AmdVideoUvd7Config config(uint64_t buffer, uint64_t ring) {
  AmdVideoUvd7Config c;
  c.vcpu_buffer = buffer;
  if (!uvd_layout(UvdModel::Uvd70, 0x41234, 40, buffer, &c.layout)) printf("layout refused\n");
  c.gb_addr_config = 0x26010042;
  c.ring = ring;
  c.ring_bytes = 4096;
  c.encode[0] = {ring + 0x10000, 0x2000, 0x8};
  c.encode[1] = {ring + 0x20000, 0x1000, 0};
  return c;
}

std::vector<W> expected_start(const AmdVideoUvd7Config& c, uint32_t seg1, uint64_t bar0, uint32_t offset0, uint64_t heap_bar) {
  auto r = [seg1](uint32_t d) { return R(d, seg1); };
  const uint64_t stack_bar = heap_bar + 256 * 1024;
  const uint32_t window0 = static_cast<uint32_t>(((0x41234 + 8 + 4095) & ~uint64_t{4095}) - 256);
  return {
      {r(kPowerStatus), 0},                                                                // DPG off (PG_MODE cleared)
      {r(kCacheLo), static_cast<uint32_t>(bar0)}, {r(kCacheHi), static_cast<uint32_t>(bar0 >> 32)},
      {r(kOffset0), offset0}, {r(kSize0), window0},
      {r(kCache1Lo), static_cast<uint32_t>(heap_bar)}, {r(kCache1Hi), static_cast<uint32_t>(heap_bar >> 32)},
      {r(kOffset1), 1u << 21}, {r(kSize1), 256 * 1024},
      {r(kCache2Lo), static_cast<uint32_t>(stack_bar)}, {r(kCache2Hi), static_cast<uint32_t>(stack_bar >> 32)},
      {r(kOffset2), 2u << 21}, {r(kSize2), 200 * 1024 + 50 * 1024 * 40},
      {r(kUdec), 0x26010042}, {r(kUdecDb), 0x26010042}, {r(kUdecDbw), 0x26010042},
      {r(kScratch4), 40},
      {r(kCgcCtrl), 0},                                                                    // 1
      {r(kMastint), 0},                                                                    // 2
      {r(kLmiCtrl2), 0x100},                                                               // 3
      {r(kSoftReset), 0x20EF},                                                             // 4
      {r(kLmiCtrl), 0x302340}, {r(kLmiSwap), 0}, {r(kMpSwap), 0},                          // 5
      {r(kMuxA0), 0x040C2040}, {r(kMuxA1), 0}, {r(kMuxB0), 0x040C2040}, {r(kMuxB1), 0}, {r(kAlu), 0}, {r(kMux), 0x88},
      {r(kSoftReset), 8},                                                                  // 6
      {r(kVcpuCntl), 0x200}, {r(kLmiCtrl2), 0},                                            // 7
      {r(kSoftReset), 0},                                                                  // 8
      {r(kMastint), 6},                                                                    // 10
      {r(kStatus), 2},                                                                     // the firmware's running bit stays
      {r(kRbcCntl), 12 | 0x100 | 0x10000 | 0x1000000 | 0x10000000},                        // 11
      {r(kRbcWptrCntl), 0}, {r(kRbcRptrAddr), static_cast<uint32_t>(c.ring >> 32) >> 2},
      {r(kRbBarLo), static_cast<uint32_t>(c.ring)}, {r(kRbBarHi), static_cast<uint32_t>(c.ring >> 32)},
      {r(kRbcRptr), 0}, {r(kRbcWptr), 0},
      {r(kRbcCntl), 12 | 0x100 | 0x1000000 | 0x10000000},
      {r(kRbRptr), 8}, {r(kRbWptr), 8}, {r(kRbBaseLo), static_cast<uint32_t>(c.encode[0].address)},   // 12
      {r(kRbBaseHi), static_cast<uint32_t>(c.encode[0].address >> 32)}, {r(kRbSize), 0x800},
      {r(kRbRptr2), 0}, {r(kRbWptr2), 0}, {r(kRbBaseLo2), static_cast<uint32_t>(c.encode[1].address)},
      {r(kRbBaseHi2), static_cast<uint32_t>(c.encode[1].address >> 32)}, {r(kRbSize2), 0x400},
  };
}

void test_start_driver_load() {
  Bench b;
  b.mmio.poke(R(kPowerStatus), 0x4);   // DPG mode left set
  b.mmio.poke(R(kCgcCtrl), 0x1);       // dynamic clock mode on
  b.mmio.poke(R(kMastint), 0x2);
  const uint64_t buffer = 0x0000008123400000ull, ring = 0x0000008200000000ull;
  const AmdVideoUvd7Config c = config(buffer, ring);
  CHECK(b.uvd0.check(c) == EngineStatus::Ok);
  CHECK(b.uvd0.start(c) == EngineStatus::Ok);
  // Driver load: window 0 at buffer + 256 (OFFSET0 = 32), the heap right after the page-aligned firmware part.
  const std::vector<W> expected = expected_start(c, kSeg1, buffer, 32, buffer + c.layout.window[1].offset);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(c.layout.window[1].offset, 0x42000);
  // 1 ms after the stall, 5 ms after the full reset, 5 ms after the VCPU-only reset, 10 ms after the release; booted at the first read.
  CHECK_EQ(b.time.total_delay_us(), 21000);
  CHECK(b.mmio.violations().empty());
  Uvd7Windows w;
  CHECK(uvd7_windows(c, &w));
  CHECK_EQ(w.bar[2] - w.bar[1], 256 * 1024);
  CHECK_EQ(w.bar[2] + w.size[2], buffer + c.layout.buffer_bytes);   // the buffer is used exactly
}

void test_start_psp_two_instances() {
  Bench b;
  AmdVideoUvd7Config c0 = config(0x0000008100000000ull, 0x0000008200000000ull);
  AmdVideoUvd7Config c1 = config(0x0000008300000000ull, 0x0000008400000000ull);
  c0.psp_load = c1.psp_load = true;
  c0.psp_tmr = 0x0000007F00100000ull;
  c1.psp_tmr = 0x0000007F00200000ull;
  // The family unit's order: both instances prepared, then each booted.
  CHECK(b.uvd0.prepare(c0) == EngineStatus::Ok);
  CHECK(b.uvd1.prepare(c1) == EngineStatus::Ok);
  CHECK(b.uvd0.boot(c0) == EngineStatus::Ok);
  CHECK(b.uvd1.boot(c1) == EngineStatus::Ok);
  // PSP load: window 0 at the instance's TMR with OFFSET0 = 0; the heap at the start of the buffer.
  std::vector<W> e0 = expected_start(c0, kSeg1, c0.psp_tmr, 0, c0.vcpu_buffer);
  std::vector<W> e1 = expected_start(c1, kSeg1 + 0x2000, c1.psp_tmr, 0, c1.vcpu_buffer);
  // prepare() is the first 17 writes of each list.
  std::vector<W> all(e0.begin(), e0.begin() + 17);
  all.insert(all.end(), e1.begin(), e1.begin() + 17);
  all.insert(all.end(), e0.begin() + 17, e0.end());
  all.insert(all.end(), e1.begin() + 17, e1.end());
  CHECK(b.mmio.wrote_exactly(all));
  if (!b.mmio.wrote_exactly(all)) b.mmio.dump_writes();
  CHECK_EQ(b.time.total_delay_us(), 2 * 21000);
  // PSP load without a TMR address is refused before anything is written.
  Bench f;
  AmdVideoUvd7Config bad = c0;
  bad.psp_tmr = 0;
  CHECK(f.uvd0.start(bad) == EngineStatus::BadConfig);
  CHECK(f.mmio.writes().empty());
}

void test_boot_retries_and_timeout() {
  {
    Bench b;
    b.i0.boots_after = 3;
    const AmdVideoUvd7Config c = config(0x0000008100000000ull, 0x0000008200000000ull);
    CHECK(b.uvd0.start(c) == EngineStatus::Ok);
    const std::vector<uint64_t> resets = b.mmio.writes_to(R(kSoftReset));
    // 0x20EF, VCPU, 0, then three pulses (VCPU set, cleared).
    CHECK(resets.size() == 9);
    for (uint32_t i = 0; i < 3 && resets.size() == 9; ++i) CHECK(resets[3 + 2 * i] == 8 && resets[4 + 2 * i] == 0);
    CHECK_EQ(b.time.total_delay_us(), 21000 + 3 * (99 * 10000 + 20000));
  }
  {
    // Never boots: ten attempts of 100 polls 10 ms apart with a 10 + 10 ms pulse after each (about 10.2 s), then nothing runs.
    Bench b;
    b.i0.never_boots = true;
    const AmdVideoUvd7Config c = config(0x0000008100000000ull, 0x0000008200000000ull);
    CHECK(b.uvd0.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.time.total_delay_us(), 21000 + 10 * (99 * 10000 + 20000));
    CHECK_EQ(b.mmio.read_count(R(kStatus)), 1000);
    CHECK_EQ(b.mmio.peek(R(kSoftReset)) & 8, 8);
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)), 0);
    CHECK_EQ(b.mmio.peek(R(kStatus)), 0);
    CHECK_EQ(b.mmio.peek(R(kLmiCtrl2)) & 0x100, 0);
    CHECK(b.mmio.writes_to(R(kRbcCntl)).empty());   // no ring was enabled
    CHECK(b.mmio.writes_to(R(kRbSize)).empty());
    CHECK(b.mmio.writes_to(R(kMastint)).size() == 1);   // only step 2's disable
  }
}

void test_stop() {
  Bench b;
  const uint32_t s = kSeg1 + 0x2000;
  b.mmio.poke(R(kLmiCtrl2, s), 0x10);
  CHECK(b.uvd1.stop() == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{R(kRbcCntl, s), 0x11010101}, {R(kLmiCtrl2, s), 0x110}, {R(kSoftReset, s), 8}, {R(kVcpuCntl, s), 0},
                              {R(kLmiCtrl2, s), 0x10}}));
  CHECK_EQ(b.time.total_delay_us(), 6000);
}

void test_refused_configs() {
  Bench b;
  const AmdVideoUvd7Config good = config(0x0000008100000000ull, 0x0000008200000000ull);
  {
    AmdVideoUvd7Config c = good;   // 10 sessions: UVD 7 sizes its stack window for 40
    CHECK(uvd_layout(UvdModel::Uvd70, 0x41234, 10, c.vcpu_buffer, &c.layout));
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
  }
  {
    AmdVideoUvd7Config c = good;
    c.ring_bytes = 3000;           // not a power of two
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
    c = good;
    c.ring += 8;                   // not 64-byte aligned
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
  }
  {
    AmdVideoUvd7Config c = good;
    c.encode[1].bytes = 0;         // UVD 7 always programs both encode rings
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
    c = good;
    c.encode[0].bytes = 0x1008;    // not a multiple of 16
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
    c = good;
    c.encode[0].wptr = 0x800;      // outside the ring
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
    c = good;
    c.encode[0].address = 0x20;
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
  }
  {
    AmdVideoUvd7Config c = good;   // a buffer whose windows would wrap the address space
    c.vcpu_buffer = UINT64_MAX - 0x1000;
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
    c = good;
    c.layout.buffer_bytes -= 4096; // a layout too short for the windows
    CHECK(b.uvd0.check(c) == EngineStatus::BadConfig);
  }
  CHECK(b.mmio.writes().empty());
}

void test_dead_and_short() {
  {
    // A dead device answers all-ones: never a running firmware; the boot runs out and reports it.
    Bench b;
    b.mmio.set_dead(true);
    const AmdVideoUvd7Config c = config(0x0000008100000000ull, 0x0000008200000000ull);
    CHECK(b.uvd0.start(c) == EngineStatus::BootTimeout);
  }
  {
    // A space that ends before the UVD block: no access outside it, and every sequence reports the fault.
    RegisterModel small("small", 0x1F800);   // ends where segment 1 begins
    drivertest::FakeDriverTime time;
    AmdVideoRegisters regs(small, ArrayView<const uint32_t>(kBases0, 2));
    AmdVideoUvd7 uvd(regs, time);
    const AmdVideoUvd7Config c = config(0x0000008100000000ull, 0x0000008200000000ull);
    CHECK(uvd.start(c) == EngineStatus::RegisterFault);
    CHECK(uvd.stop() == EngineStatus::RegisterFault);
    CHECK(small.writes().empty());
  }
  {
    // No segment bases: the SOC15 registers cannot be addressed.
    RegisterModel space("nobase", 0x100000);
    drivertest::FakeDriverTime time;
    AmdVideoRegisters regs(space);
    AmdVideoUvd7 uvd(regs, time);
    CHECK(uvd.start(config(0x0000008100000000ull, 0x0000008200000000ull)) == EngineStatus::RegisterFault);
    CHECK(space.writes().empty());
  }
}

}  // namespace

int main() {
  test_start_driver_load();
  test_start_psp_two_instances();
  test_boot_retries_and_timeout();
  test_stop();
  test_refused_configs();
  test_dead_and_short();
  if (g_failed != 0) {
    printf("AmdVideoUvd7Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoUvd7Test: all passed\n");
  return 0;
}
