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

// Host test of the UVD bring-up of the AMD video unit (AmdVideoUvd) against docs/Hardware/AMD/VideoCodecs.md sections 7.2, 7.3, 8.2 and
// 9.2: the exact register writes of the UVD 4.2 and UVD 6 starts worked out by hand from the step lists, the UVD 3.1 key validation and
// its failures, the stops, set_dcm, UVD 4.2 power gating and soft reset, boot retries and the boot timeout with nothing left running, a
// dead device, a register space too short, and refused configurations.
#include <stdio.h>
#include "DriverEventLog.hpp"
#include "FakeAmdVideoPlatform.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t R(uint32_t dword) { return uint64_t{dword} * 4; }

// UVD registers (dwords, the same on 3.1 to 6.x where both have them).
constexpr uint32_t kStatus = 0x3DAF, kSoftReset = 0x3DA0, kVcpuCntl = 0x3D98, kMastint = 0x3D40, kLmiCtrl2 = 0x3D3D, kLmiCtrl = 0x3D66,
                   kLmiStatus = 0x3D67, kCgcGate = 0x3D2A, kCgcCtrl = 0x3D2C, kRbCntl = 0x3DA9, kRbWptrCntl = 0x3DA6, kRbRptr = 0x3DA4,
                   kRbWptr = 0x3DA5, kRbBase = 0x3DA3, kExt40 = 0x3D26, kAddrExt = 0x3D65, kFwStart = 0x3D47, kFwStatus = 0x3D57,
                   kPgfsm = 0x38F8, kPowerStatus = 0x38C4, kUnnamed = 0x3D49;

// A UVD whose VCPU reports running (UVD_STATUS bit 1) once its clock is on and its reset has been released `boots_after` + 1 times.
struct Bench {
  drivertest::EventLog log;
  RegisterModel mmio{"mmio", 0x10000, &log};
  drivertest::FakeDriverTime time;
  drivertest::FakeAmdVideoPlatform platform{&log};
  AmdVideoRegisters regs{mmio};
  AmdVideoUvd uvd{regs, platform, time};
  uint32_t releases = 0;
  uint32_t boots_after = 0;
  bool never_boots = false;
  bool vcpu_in_reset = true;

  Bench() {
    mmio.define(R(kSoftReset)).on_write([this](uint64_t v) {
      const bool reset = (v & 8) != 0;
      if (vcpu_in_reset && !reset) ++releases;
      vcpu_in_reset = reset;
    });
    mmio.define(R(kStatus)).on_read([this](uint64_t v) {
      const bool running = !never_boots && !vcpu_in_reset && (mmio.peek(R(kVcpuCntl)) & 0x200) != 0 && releases > boots_after;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
  }
};

AmdVideoUvdConfig config(UvdModel model, uint64_t buffer, uint64_t ring) {
  AmdVideoUvdConfig c;
  c.model = model;
  c.vcpu_buffer = buffer;
  const bool ok = uvd_layout(model, 0x30000, model == UvdModel::Uvd60 ? 40 : 10, buffer, &c.layout);
  if (!ok) printf("layout refused\n");
  c.gb_addr_config = 0x22011003;
  c.ring = ring;
  c.ring_bytes = 4096;
  return c;
}

void test_uvd42_start_exact() {
  Bench b;
  b.mmio.poke(R(kSoftReset), 0x200C);    // as the previous stop left it
  const uint64_t buffer = 0x2350100000ull, ring = 0x2360200000ull;   // below 1 << 40, each inside one 256 MB segment
  AmdVideoUvdConfig c = config(UvdModel::Uvd42, buffer, ring);
  CHECK(b.uvd.check(c) == EngineStatus::Ok);
  CHECK(b.uvd.hw_init(c) == EngineStatus::Ok);
  const UvdLayout& l = c.layout;
  const uint32_t nibble = static_cast<uint32_t>((buffer >> 28) & 0xF);
  const std::vector<W> expected = {
      {R(kStatus), 4},                                          // 1
      {R(kCgcGate), 0}, {R(kCgcCtrl), 0x105},                   // 2 (software mode)
      {R(kCgcGate), 0},                                         // 3
      {R(kVcpuCntl), 0x200},                                    // 5
      {R(kMastint), 0},                                         // 6
      {R(0x3D6D), 0}, {R(0x3D6F), 0},                           // 7
      {R(kLmiCtrl), 0x203108},                                  // 8
      {R(0x3D77), 0x10},                                        // 9
      {R(0x3D79), 0x040C2040}, {R(0x3D7A), 0}, {R(0x3D7B), 0x040C2040}, {R(0x3D7C), 0}, {R(0x3D7E), 0}, {R(0x3D7D), 0x88},   // 10
      {R(0x3D82), l.window[0].offset_register}, {R(0x3D83), l.window[0].size_register},                                     // 11
      {R(0x3D84), l.window[1].offset_register}, {R(0x3D85), l.window[1].size_register},
      {R(0x3D86), l.window[2].offset_register}, {R(0x3D87), l.window[2].size_register},
      {R(kAddrExt), nibble | (nibble << 12)},
      {R(kExt40), 0x23 | (9u << 16) | 0x80000000u},
      {R(0x3BD3), 0x22011003}, {R(0x3BD4), 0x22011003}, {R(0x3BD5), 0x22011003},
      {R(kLmiCtrl2), 0},                                        // 13
      {R(kSoftReset), 0x2008}, {R(kSoftReset), 0x8}, {R(kSoftReset), 0},   // 14
      {R(kMastint), 6},                                         // 16
      {R(kStatus), 2},                                          // 17 (bit 1 is the firmware's)
      {R(kRbCntl), 0x11010101}, {R(kRbWptrCntl), 0},            // 18
      {R(kExt40), 0x23 | (7u << 16) | 0x80000000u},             // 19
      {R(kRbRptr), 0}, {R(kRbWptr), 0},                         // 20
      {R(kRbBase), static_cast<uint32_t>(ring)},                // 21
      {R(kRbCntl), 0x1100010C},                                 // 22: RB_BLKSZ 1, RB_BUFSZ 12, RB_NO_FETCH cleared
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(l.window[0].offset_register, static_cast<uint32_t>((buffer + 256) >> 3));
  CHECK_EQ(nibble, 5);
  // The context space: CGC_CTRL2 for software gating, then UVD_LMI_CACHE_CTRL bit 4 cleared.
  CHECK(b.log.in_order({"ctx w 0xc1 0x1f", "uvd reset 0", "ctx r 0x9b 0x0", "ctx w 0x9b 0x0"}));
  CHECK(b.mmio.violations().empty());
  // 5 ms after the block reset, 10 ms after the VCPU release, and no boot wait.
  CHECK_EQ(b.time.total_delay_us(), 15000);
  // The semaphore set-up after start.
  uint32_t words[16] = {};
  DwordWriter w(words);
  CHECK(uvd_init_ring_packets(w, UvdModel::Uvd42));
  const uint32_t sema[] = {0x3DB2, 0xFFFFF, 0x3DB1, 0xFFFFF, 0x3DB3, 0xFFFFF, 0x3DB0, 8, 0x3D00, 3};
  CHECK(w.position() == 10);
  for (uint32_t i = 0; i < 10; ++i) CHECK_EQ(words[i], sema[i]);
  uint32_t two[2] = {};
  DwordWriter short_writer(two);
  CHECK(!uvd_init_ring_packets(short_writer, UvdModel::Uvd60));
  DwordWriter none(words);
  CHECK(!uvd_init_ring_packets(none, UvdModel::Uvd70));
}

void test_uvd31_key() {
  {
    // FW_START reads 0: the windows, then the key, then the start (without a second mc_resume).
    Bench b;
    b.mmio.define(R(kFwStatus)).script({0x10101, 0});     // DONE | PASS | BUSY, then idle
    AmdVideoUvdConfig c = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    c.key_select = 0xABCD;
    CHECK(b.uvd.hw_init(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_in_order({{R(0x3D82), c.layout.window[0].offset_register}, {R(0x3BD5), c.gb_addr_config}, {R(kFwStart), 0xABCD},
                                 {R(kStatus), 4}, {R(kRbCntl), 0x1100010C}}));
    CHECK(b.mmio.writes_to(R(0x3D82)).size() == 1);
    CHECK(b.mmio.read_count(R(kFwStatus)) == 2);
  }
  {
    // Already validated: neither the windows nor the key are written again (quirk 1).
    Bench b;
    b.mmio.poke(R(kFwStart), 0x1234);
    AmdVideoUvdConfig c = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.hw_init(c) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(R(0x3D82)).empty() && b.mmio.writes_to(R(kFwStart)).empty());
  }
  {
    // DONE never: 10 reads, each 10 ms after the last.
    Bench b;
    AmdVideoUvdConfig c = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.hw_init(c) == EngineStatus::FirmwareTimeout);
    CHECK(b.mmio.read_count(R(kFwStatus)) == 10);
    CHECK_EQ(b.time.total_delay_us(), 100000);
    CHECK(b.mmio.writes_to(R(kVcpuCntl)).empty());   // never started
  }
  {
    Bench b;
    b.mmio.define(R(kFwStatus)).reset_value(0x20100);   // DONE | FAIL
    AmdVideoUvdConfig c = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.hw_init(c) == EngineStatus::FirmwareRejected);
  }
  {
    Bench b;
    b.mmio.define(R(kFwStatus)).reset_value(0x10101);   // PASS but BUSY stays
    AmdVideoUvdConfig c = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.hw_init(c) == EngineStatus::FirmwareTimeout);
    CHECK(b.mmio.read_count(R(kFwStatus)) == 11);
  }
}

void test_boot_retries() {
  {
    // Boots after two VCPU reset pulses: two failed attempts of 100 reads.
    Bench b;
    b.boots_after = 2;
    AmdVideoUvdConfig c = config(UvdModel::Uvd60, 0x400000000ull, 0x400100000ull);
    CHECK(b.uvd.start(c) == EngineStatus::Ok);
    const std::vector<uint64_t> resets = b.mmio.writes_to(R(kSoftReset));
    // 0x20EF, VCPU, 0, then two pulses (VCPU set, cleared).
    CHECK(resets.size() == 7 && resets[3] == 8 && resets[4] == 0 && resets[5] == 8 && resets[6] == 0);
    CHECK_EQ(b.time.total_delay_us(), 1000 + 5000 + 5000 + 5000 + 10000 + 2 * (99 * 10000 + 20000));
  }
  {
    // Never boots: ten attempts, then the VCPU is held in reset with its clock off.
    Bench b;
    b.never_boots = true;
    AmdVideoUvdConfig c = config(UvdModel::Uvd60, 0x400000000ull, 0x400100000ull);
    CHECK(b.uvd.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.time.total_delay_us(), 26000 + 10 * (99 * 10000 + 20000));
    CHECK_EQ(b.mmio.peek(R(kSoftReset)) & 8, 8);
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)), 0);
    CHECK_EQ(b.mmio.peek(R(kStatus)), 0);
    CHECK(b.mmio.writes_to(R(kRbCntl)).empty());   // no ring was enabled
  }
  {
    Bench b;
    b.never_boots = true;
    b.mmio.poke(R(kSoftReset), 0x200C);
    AmdVideoUvdConfig c = config(UvdModel::Uvd42, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.mmio.peek(R(kSoftReset)), 0x200C);
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)) & 0x200, 0);
    CHECK(b.mmio.writes_to(R(kRbCntl)).empty());
  }
}

void test_uvd60_start_exact() {
  Bench b;
  b.mmio.poke(R(kPowerStatus), 0x4);    // DPG mode left set
  const uint64_t buffer = 0x0000000F00000000ull, ring = 0x0000000F12345000ull;
  AmdVideoUvdConfig c = config(UvdModel::Uvd60, buffer, ring);
  c.encode_rings = 2;
  c.encode[0] = {0x0000000F20000000ull, 0x2000, 0x10};
  c.encode[1] = {0x0000000F30000000ull, 0x1000, 0};
  CHECK(b.uvd.start(c) == EngineStatus::Ok);
  const UvdLayout& l = c.layout;
  const uint32_t cntl = 12 | 0x100 | 0x10000 | 0x1000000 | 0x10000000;
  const std::vector<W> expected = {
      {R(kPowerStatus), 0},                                     // 1
      {R(0x3C5F), 0}, {R(0x3C5E), 0xF},                         // 2: BAR
      {R(0x3D82), 256 >> 3}, {R(0x3D83), l.window[0].size_register},
      {R(0x3D84), l.window[1].offset_register}, {R(0x3D85), l.window[1].size_register},
      {R(0x3D86), l.window[2].offset_register}, {R(0x3D87), l.window[2].size_register},
      {R(0x3BD3), 0x22011003}, {R(0x3BD4), 0x22011003}, {R(0x3BD5), 0x22011003},
      {R(0x3D38), 40},                                          // GP_SCRATCH4 = sessions
      {R(kMastint), 0},                                         // 3
      {R(kLmiCtrl2), 0x100},                                    // 4
      {R(kSoftReset), 0x20EF},                                  // 5
      {R(kLmiCtrl), 0x302340},                                  // 7
      {R(0x3D6D), 0}, {R(0x3D6F), 0},                           // 8
      {R(0x3D79), 0x040C2040}, {R(0x3D7A), 0}, {R(0x3D7B), 0x040C2040}, {R(0x3D7C), 0}, {R(0x3D7E), 0}, {R(0x3D7D), 0x88},   // 9
      {R(kSoftReset), 8},                                       // 10
      {R(kVcpuCntl), 0x200},                                    // 11
      {R(kLmiCtrl2), 0},                                        // 12
      {R(kSoftReset), 0},                                       // 13
      {R(kMastint), 6},                                         // 15
      {R(kStatus), 2},                                          // 16: bit 2 of VCPU_REPORT (value 4) cleared; the firmware's 2 stays
      {R(kRbCntl), cntl},                                       // 17
      {R(kRbWptrCntl), 0}, {R(0x3DAA), 0xF >> 2},               // 18
      {R(0x3C69), 0x12345000}, {R(0x3C68), 0xF},                // 19
      {R(kRbRptr), 0}, {R(kRbWptr), 0},                         // 20
      {R(kRbCntl), cntl & ~0x10000u},                           // 21
      {R(0x3C29), 0x10}, {R(0x3C2A), 0x10}, {R(0x3C26), 0x20000000}, {R(0x3C27), 0xF}, {R(0x3C28), 0x800},   // 22
      {R(0x3C24), 0}, {R(0x3C25), 0}, {R(0x3C21), 0x30000000}, {R(0x3C22), 0xF}, {R(0x3C23), 0x400},
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK(b.log.in_order({"mmio w 0xf680 0x20ef", "uvd reset 0", "mmio w 0xf598 0x302340"}));
  CHECK(b.mmio.violations().empty());

  // Stop (7.3).
  b.mmio.clear_log();
  CHECK(b.uvd.stop(UvdModel::Uvd60) == EngineStatus::Ok);
  const std::vector<W> stop = {{R(kRbCntl), 0x11010101}, {R(kLmiCtrl2), 0x100}, {R(kSoftReset), 8}, {R(kVcpuCntl), 0},
                               {R(kLmiCtrl2), 0},        {R(kStatus), 0}};
  CHECK(b.mmio.wrote_exactly(stop));
}

void test_uvd50() {
  Bench b;
  AmdVideoUvdConfig c = config(UvdModel::Uvd50, 0x100000000ull, 0x100100000ull);
  CHECK(b.uvd.start(c) == EngineStatus::Ok);
  CHECK(b.mmio.writes_to(R(kPowerStatus)).empty());   // UVD 6 only
  CHECK(b.mmio.writes_to(R(0x3D38)).empty());         // no GP_SCRATCH4 on UVD 5.0
  c.encode_rings = 1;
  c.encode[0] = {0x200000000ull, 0x1000, 0};
  CHECK(b.uvd.check(c) == EngineStatus::BadConfig);    // no UVD-ENC on UVD 5.0
}

void test_uvd42_stop_and_power() {
  {
    Bench b;
    b.vcpu_in_reset = false;   // a running engine
    b.releases = 1;
    b.mmio.poke(R(kLmiStatus), 0x24F);
    b.mmio.poke(R(kUnnamed), 0xFF);
    b.mmio.poke(R(kVcpuCntl), 0x200);
    b.mmio.poke(R(kCgcCtrl), 0x105);
    CHECK(b.uvd.stop(UvdModel::Uvd42) == EngineStatus::Ok);
    const std::vector<W> expected = {{R(kRbCntl), 0x11010101}, {R(kLmiCtrl2), 0x100}, {R(kUnnamed), 0xFB}, {R(kVcpuCntl), 0},
                                     {R(kSoftReset), 0x200C},  {R(kStatus), 0},       {R(kCgcGate), 0},
                                     {R(kCgcCtrl), 0x105 | 0x7FFFF800}};
    CHECK(b.mmio.wrote_exactly(expected));
    CHECK(b.platform.context[0xC1] == 0);   // hardware mode
    CHECK_EQ(b.time.total_delay_us(), 0);
  }
  {
    // Nothing ever reports idle: every wait runs out (10 x 100 x 1 ms each) and the stop still completes.
    Bench b;
    CHECK(b.uvd.stop(UvdModel::Uvd31) == EngineStatus::Ok);
    CHECK_EQ(b.time.total_delay_us(), 3 * 999 * 1000);
    CHECK_EQ(b.mmio.peek(R(kSoftReset)), 0x200C);
  }
  {
    Bench b;
    CHECK(b.uvd.set_power_gating(UvdModel::Uvd42, true) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(R(kPgfsm)) == std::vector<uint64_t>{0x5FF});
    CHECK_EQ(b.time.total_delay_us(), 20000);
    b.platform.power_gated = true;
    CHECK(b.uvd.set_power_gating(UvdModel::Uvd42, true) == EngineStatus::Ok);   // already gated: nothing
    CHECK(b.mmio.writes_to(R(kPgfsm)).size() == 1);
    CHECK(b.uvd.set_power_gating(UvdModel::Uvd42, false) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(R(kPgfsm)).back() == 0x6FF);
    CHECK_EQ(b.time.total_delay_us(), 50000);
    CHECK(b.uvd.set_power_gating(UvdModel::Uvd31, true) == EngineStatus::Unsupported);
    CHECK(b.uvd.set_power_gating(UvdModel::Uvd60, true) == EngineStatus::Unsupported);
  }
  {
    // Soft reset: stop, the block reset with 5 ms, then a full start.
    Bench b;
    b.vcpu_in_reset = false;
    b.releases = 1;
    b.mmio.poke(R(kVcpuCntl), 0x200);
    b.mmio.poke(R(kLmiStatus), 0x24F);
    AmdVideoUvdConfig c = config(UvdModel::Uvd42, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.soft_reset(c) == EngineStatus::Ok);
    CHECK(b.log.in_order({"mmio w 0xf6a4 0x11010101", "uvd reset 1", "delay 5000", "uvd reset 0", "mmio w 0xf6a4 0x1100010c"}) ||
          b.log.in_order({"mmio w 0xf6a4 0x11010101", "uvd reset 1", "uvd reset 0", "mmio w 0xf6a4 0x1100010c"}));
    CHECK(b.platform.block_reset == false);
    AmdVideoUvdConfig c6 = config(UvdModel::Uvd60, 0x100000000ull, 0x100100000ull);
    CHECK(b.uvd.soft_reset(c6) == EngineStatus::Unsupported);
  }
  {
    Bench b;
    CHECK(b.uvd.set_dcm(UvdModel::Uvd60, true) == EngineStatus::Unsupported);
    CHECK(b.uvd.stop(UvdModel::Uvd70) == EngineStatus::Unsupported);
  }
}

void test_refused() {
  Bench b;
  AmdVideoUvdConfig c = config(UvdModel::Uvd42, 0x80000000ull, 0x90000000ull);
  AmdVideoUvdConfig bad = c;
  bad.ring_bytes = 3000;
  CHECK(b.uvd.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.ring = 0x90000010ull;                      // not 64-byte aligned
  CHECK(b.uvd.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.ring = 0x9FFFF800ull;                      // crosses a 256 MB boundary
  bad.ring_bytes = 4096;
  CHECK(b.uvd.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.vcpu_buffer = uint64_t{1} << 40;           // beyond 40 bits
  CHECK(b.uvd.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.vcpu_buffer += 0x1000;                     // the windows were computed for another buffer
  CHECK(b.uvd.mc_resume(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.encode_rings = 1;
  CHECK(b.uvd.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.model = UvdModel::Uvd70;
  CHECK(b.uvd.start(bad) == EngineStatus::Unsupported);
  AmdVideoUvdConfig e = config(UvdModel::Uvd60, 0x100000000ull, 0x100100000ull);
  e.encode_rings = 1;
  e.encode[0] = {0x200000020ull, 0x1000, 0};     // encode ring not 64-byte aligned
  CHECK(b.uvd.start(e) == EngineStatus::BadConfig);
  e.encode[0] = {0x200000000ull, 0x1000, 0x400}; // write pointer outside the ring
  CHECK(b.uvd.start(e) == EngineStatus::BadConfig);
  e.encode_rings = 3;
  CHECK(b.uvd.start(e) == EngineStatus::BadConfig);
  CHECK(b.mmio.write_count() == 0);
  uint32_t order = 0;
  CHECK(ring_order(256, &order) && order == 8);
  CHECK(ring_order(1u << 23, &order) && order == 23);
  CHECK(!ring_order(128, &order) && !ring_order(1u << 24, &order) && !ring_order(0, &order) && !ring_order(4097, &order));
  CHECK(uvd_boot_clocks(UvdModel::Uvd31).vclk == 53300 && uvd_boot_clocks(UvdModel::Uvd31).dclk == 40000);
  CHECK(uvd_boot_clocks(UvdModel::Uvd42).vclk == 10000 && uvd_boot_clocks(UvdModel::Uvd60).vclk == 0);
}

void test_dead_and_short() {
  {
    // A device that answers all-ones: the firmware is never seen running, and the start says so.
    Bench b;
    b.mmio.set_dead(true);
    AmdVideoUvdConfig c = config(UvdModel::Uvd60, 0x100000000ull, 0x100100000ull);
    CHECK(b.uvd.start(c) == EngineStatus::BootTimeout);
    AmdVideoUvdConfig c31 = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    CHECK(b.uvd.hw_init(c31) == EngineStatus::BootTimeout);   // FW_START all-ones: taken as validated, then no boot
  }
  {
    // A space that ends before the UVD block: nothing is accessed outside it and the sequence reports the fault.
    drivertest::FakeDriverTime time;
    drivertest::FakeAmdVideoPlatform platform;
    RegisterModel small("small", 0x8000);
    AmdVideoRegisters regs(small);
    AmdVideoUvd uvd(regs, platform, time);
    AmdVideoUvdConfig c = config(UvdModel::Uvd60, 0x100000000ull, 0x100100000ull);
    CHECK(uvd.start(c) == EngineStatus::RegisterFault);
    CHECK(uvd.stop(UvdModel::Uvd60) == EngineStatus::RegisterFault);
    CHECK(small.violations().empty() && small.accesses().empty());
    AmdVideoUvdConfig c31 = config(UvdModel::Uvd31, 0x80000000ull, 0x90000000ull);
    CHECK(uvd.hw_init(c31) == EngineStatus::RegisterFault);
    CHECK(engine_status_name(EngineStatus::RegisterFault)[0] != 0 && engine_status_name(static_cast<EngineStatus>(99))[0] != 0);
  }
  {
    // SOC15-style bases: a segment without a base is a fault, not an access.
    RegisterModel space("soc15", 0x100000);
    const uint32_t bases[] = {0x7800};
    AmdVideoRegisters regs(space, bases);
    uint64_t offset = 0;
    CHECK(regs.byte_offset(reg::uvd70::kUvdStatus, &offset) == (reg::uvd70::kUvdStatus.segment == 0));
    CHECK(!regs.byte_offset(reg::Reg{0x10, 1, false}, &offset));
    CHECK(!regs.byte_offset(reg::uvd42::kUvdCgcCtrl2, &offset));   // indirect: through the platform
    CHECK(regs.byte_offset(reg::Reg{0x10, 0, false}, &offset) && offset == (0x7800 + 0x10) * 4);
    (void)regs.read(reg::Reg{0x10, 3, false});
    CHECK(regs.fault());
    regs.clear_fault();
    regs.write(reg::Reg{0x10, 0, false}, 5);
    CHECK(!regs.fault() && space.peek((0x7800 + 0x10) * 4) == 5);
  }
}

}  // namespace

int main() {
  test_uvd42_start_exact();
  test_uvd31_key();
  test_boot_retries();
  test_uvd60_start_exact();
  test_uvd50();
  test_uvd42_stop_and_power();
  test_refused();
  test_dead_and_short();
  if (g_failed == 0) printf("AmdVideoUvdTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
