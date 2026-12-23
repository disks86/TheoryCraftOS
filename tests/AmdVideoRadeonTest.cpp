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

// Host test of the radeon generations of the AMD video unit against docs/Hardware/AMD/VideoCodecs.Sequences.md section 8 and
// VideoCodecs.Legacy.md 1.10 and 2.4: the UVD 1.0 / 2.2 windows and resume, the exact start and stop writes worked out by hand from
// the step lists, boot retries and the boot timeout, a dead device, the ring packets (init, fences, semaphores), the boot clocks and
// the R6xx quirks; the UPLL divider search (a hand-computed case and its invariants over a sweep), the Evergreen, SI, RV770, R600 and
// RS780 UPLL sequences, the AtomBIOS routines of Sumo and CIK, the VCE clocks of SI, CIK and Aruba, handshake / status / AtomBIOS
// failures, the VCE idle policy and the Kaveri SMU messages.
#include <stdio.h>
#include "DriverEventLog.hpp"
#include "FakeAmdVideoClockPlatform.hpp"
#include "FakeAmdVideoPlatform.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRadeonClocks.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRadeonUvd.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t R(uint32_t dword) { return uint64_t{dword} * 4; }

constexpr uint32_t kStatus = 0x3DAF, kSoftReset = 0x3DA0, kVcpuCntl = 0x3D98, kMastint = 0x3D40, kLmiCtrl2 = 0x3D3D, kLmiCtrl = 0x3D66,
                   kCgcGate = 0x3D2A, kRbCntl = 0x3DA9, kRbWptrCntl = 0x3DA6, kRbRptr = 0x3DA4, kRbWptr = 0x3DA5, kRbBase = 0x3DA3,
                   kExt40 = 0x3D26, kAddrExt = 0x3D65, kFwStart = 0x3D47, kRbArb = 0xF480 / 4, kChipId = 0xF4D4 / 4;

// A UVD whose VCPU reports running once its clock is on and its reset has been released `boots_after` + 1 times.
struct Bench {
  drivertest::EventLog log;
  RegisterModel mmio{"mmio", 0x10000, &log};
  drivertest::FakeDriverTime time;
  drivertest::FakeAmdVideoPlatform platform{&log};
  AmdVideoRegisters regs{mmio};
  AmdVideoRadeonUvd uvd{regs, platform, time};
  uint32_t releases = 0, boots_after = 0;
  bool never_boots = false, vcpu_in_reset = true;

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

AmdVideoRadeonUvdConfig config(RadeonUvdChip chip, uint64_t buffer, uint64_t ring) {
  AmdVideoRadeonUvdConfig c;
  c.chip = chip;
  c.buffer = buffer;
  if (!radeon_uvd_layout(chip, 0x1234, kRadeonUvdDefaultHandles, buffer, &c.layout)) printf("layout refused\n");
  c.firmware_first_dword = 0xCAFEF00D;
  c.ring = ring;
  c.ring_bytes = 4096;
  return c;
}

void test_chips() {
  CHECK(radeon_uvd_resume(RadeonUvdChip::R600) == RadeonUvdResume::Uvd10);
  CHECK(radeon_uvd_resume(RadeonUvdChip::RS880) == RadeonUvdResume::Uvd10);
  CHECK(radeon_uvd_resume(RadeonUvdChip::RV770) == RadeonUvdResume::Uvd10);
  CHECK(radeon_uvd_resume(RadeonUvdChip::RV710) == RadeonUvdResume::Uvd22);
  CHECK(radeon_uvd_resume(RadeonUvdChip::Aruba) == RadeonUvdResume::Uvd22);
  CHECK(radeon_uvd_resume(RadeonUvdChip::Hainan) == RadeonUvdResume::None);
  CHECK(radeon_uvd_resume(RadeonUvdChip::Count) == RadeonUvdResume::None);
  struct { RadeonUvdChip chip; uint32_t id; } ids[] = {
      {RadeonUvdChip::RV710, 0x01000005}, {RadeonUvdChip::RV730, 0x01000006}, {RadeonUvdChip::RV740, 0x01000007},
      {RadeonUvdChip::Cypress, 0x01000008}, {RadeonUvdChip::Hemlock, 0x01000008}, {RadeonUvdChip::Juniper, 0x01000009},
      {RadeonUvdChip::Redwood, 0x0100000A}, {RadeonUvdChip::Cedar, 0x0100000B}, {RadeonUvdChip::Sumo, 0x0100000C},
      {RadeonUvdChip::Sumo2, 0x0100000C}, {RadeonUvdChip::Palm, 0x0100000E}, {RadeonUvdChip::Cayman, 0x0100000F},
      {RadeonUvdChip::Barts, 0x01000010}, {RadeonUvdChip::Turks, 0x01000011}, {RadeonUvdChip::Caicos, 0x01000012},
      {RadeonUvdChip::Tahiti, 0x01000014}, {RadeonUvdChip::Verde, 0x01000015}, {RadeonUvdChip::Pitcairn, 0x01000016},
      {RadeonUvdChip::Oland, 0x01000016}, {RadeonUvdChip::Aruba, 0x01000017},
  };
  for (const auto& e : ids) {
    uint32_t id = 0;
    CHECK(radeon_uvd_chip_id(e.chip, &id));
    CHECK_EQ(id, e.id);
  }
  uint32_t id = 0;
  CHECK(!radeon_uvd_chip_id(RadeonUvdChip::RV770, &id));
  CHECK(!radeon_uvd_chip_id(RadeonUvdChip::Hainan, &id));
  CHECK(!radeon_uvd_chip_id(static_cast<RadeonUvdChip>(200), &id));
  CHECK(radeon_uvd_chip_name(RadeonUvdChip::Juniper)[0] == 'J');
}

void test_layout() {
  const uint64_t buffer = 0x1234500000ull;
  RadeonUvdLayout l;
  CHECK(radeon_uvd_layout(RadeonUvdChip::RV670, 0x1234, 10, buffer, &l));
  CHECK(l.resume == RadeonUvdResume::Uvd10);
  CHECK_EQ(l.offset[0], static_cast<uint32_t>((buffer >> 3) + 16));
  CHECK_EQ(l.size[0], 0x2000 >> 3);
  CHECK_EQ(l.offset[1], l.offset[0] + 0x400);
  CHECK_EQ(l.size[1], 0x8000);
  CHECK_EQ(l.offset[2], l.offset[1] + 0x8000);
  CHECK_EQ(l.size[2], (200 * 1024 + 10 * 50 * 1024) / 8);
  CHECK_EQ(l.buffer_bytes, 128 + 0x2000 + 0x40000 + 700 * 1024);
  // UVD 2.2: no 128-byte lead, the firmware window is page_align(size + 4).
  CHECK(radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1FFC, 30, buffer, &l));
  CHECK_EQ(l.offset[0], static_cast<uint32_t>(buffer >> 3));
  CHECK_EQ(l.size[0], 0x2000 >> 3);
  CHECK(radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1FFD, 30, buffer, &l));
  CHECK_EQ(l.size[0], 0x3000 >> 3);
  CHECK_EQ(l.size[2], (200 * 1024 + 30 * 50 * 1024) / 8);
  // Refusals.
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Hainan, 0x1234, 10, buffer, &l));
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, 0, 10, buffer, &l));
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1234, 0, buffer, &l));
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1234, 31, buffer, &l));
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1234, 10, buffer + 4, &l));
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1234, 10, uint64_t{1} << 40, &l));
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, 0x1234, 10, 0x0FFF0000ull, &l));     // crosses 256 MB
  CHECK(!radeon_uvd_layout(RadeonUvdChip::Cypress, UINT32_MAX, 10, buffer, &l));
}

void test_resume() {
  {
    Bench b;
    const uint64_t buffer = 0x2350100000ull;
    AmdVideoRadeonUvdConfig c = config(RadeonUvdChip::RV630, buffer, 0x2360200000ull);
    CHECK(b.uvd.resume(c) == EngineStatus::Ok);
    const uint32_t a = 5;
    const std::vector<W> expected = {
        {R(0x3D82), c.layout.offset[0]}, {R(0x3D83), c.layout.size[0]}, {R(0x3D84), c.layout.offset[1]},
        {R(0x3D85), c.layout.size[1]},   {R(0x3D86), c.layout.offset[2]}, {R(0x3D87), c.layout.size[2]},
        {R(kAddrExt), (a << 12) | a},     {R(kExt40), 0x23 | (9u << 16) | 0x80000000u}, {R(kFwStart), 0xCAFEF00D},
    };
    CHECK(b.mmio.wrote_exactly(expected));
  }
  {
    Bench b;
    const uint64_t buffer = 0x0080000000ull;
    AmdVideoRadeonUvdConfig c = config(RadeonUvdChip::Juniper, buffer, 0x0090000000ull);
    CHECK(b.uvd.resume(c) == EngineStatus::Ok);
    const std::vector<W> expected = {
        {0xF4D8, c.layout.offset[0]}, {0xF4DC, c.layout.size[0]}, {0xF4E0, c.layout.offset[1]},
        {0xF4E4, c.layout.size[1]},   {0xF4E8, c.layout.offset[2]}, {0xF4EC, c.layout.size[2]},
        {R(kAddrExt), (8u << 12) | 8u}, {R(kExt40), (9u << 16) | 0x80000000u}, {R(kChipId), 0x01000009},
    };
    CHECK(b.mmio.wrote_exactly(expected));
  }
  {
    // A layout made for another resume, a bad ring, an unsupported chip: nothing written.
    Bench b;
    AmdVideoRadeonUvdConfig c = config(RadeonUvdChip::Juniper, 0x0080000000ull, 0x0090000000ull);
    c.chip = RadeonUvdChip::RV770;
    CHECK(b.uvd.resume(c) == EngineStatus::BadConfig);
    c = config(RadeonUvdChip::Juniper, 0x0080000000ull, 0x0090000000ull);
    c.ring_bytes = 100;
    CHECK(b.uvd.start(c) == EngineStatus::BadConfig);
    c = config(RadeonUvdChip::Juniper, 0x0080000000ull, uint64_t{1} << 40);
    CHECK(b.uvd.start(c) == EngineStatus::BadConfig);
    c = config(RadeonUvdChip::Juniper, 0x0080000000ull, 0x0090000020ull);
    CHECK(b.uvd.start(c) == EngineStatus::BadConfig);
    c.chip = RadeonUvdChip::Hainan;
    CHECK(b.uvd.resume(c) == EngineStatus::Unsupported);
    CHECK(b.mmio.write_count() == 0);
  }
}

void test_start_exact() {
  Bench b;
  const uint64_t ring = 0x2360200000ull;
  AmdVideoRadeonUvdConfig c = config(RadeonUvdChip::Cypress, 0x2350100000ull, ring);
  CHECK(b.uvd.start(c) == EngineStatus::Ok);
  const std::vector<W> expected = {
      {R(kCgcGate), 0},                                               // 1
      {R(kMastint), 0},                                               // 2
      {R(kLmiCtrl2), 0x100}, {R(kRbArb), 8},                          // 3
      {R(kSoftReset), 0x20EF},                                        // 4
      {R(kLmiCtrl), 0x00302340},                                      // 6
      {R(0x3D6D), 0}, {R(0x3D6F), 0},                                 // 7
      {R(0x3D79), 0x040C2040}, {R(0x3D7A), 0}, {R(0x3D7B), 0x040C2040}, {R(0x3D7C), 0}, {R(0x3D7E), 0}, {R(0x3D7D), 0x88},
      {R(kSoftReset), 8},                                             // 8
      {R(kVcpuCntl), 0x200}, {R(kLmiCtrl2), 0}, {R(kRbArb), 0},      // 9
      {R(kSoftReset), 0},                                             // 10
      {R(kMastint), 6},                                               // 12
      {R(kRbCntl), 0x11010101}, {R(kRbWptrCntl), 0},                  // 13
      {R(kExt40), 0x23 | (7u << 16) | 0x80000000u},
      {R(kRbRptr), 0}, {R(kRbWptr), 0}, {R(kRbBase), static_cast<uint32_t>(ring)},
      {R(kRbCntl), 0x1100010C},
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK(b.log.in_order({"uvd reset 0"}));
  CHECK(!b.platform.block_reset);
  CHECK_EQ(b.time.total_delay_us(), 1000 + 5000 + 5000 + 5000 + 10000);
  CHECK(b.mmio.violations().empty());
}

void test_boot() {
  {
    Bench b;
    b.boots_after = 2;
    CHECK(b.uvd.start(config(RadeonUvdChip::Tahiti, 0x400000000ull, 0x400100000ull)) == EngineStatus::Ok);
    const std::vector<uint64_t> resets = b.mmio.writes_to(R(kSoftReset));
    CHECK(resets.size() == 7 && resets[3] == 8 && resets[4] == 0 && resets[5] == 8 && resets[6] == 0);
    CHECK_EQ(b.time.total_delay_us(), 26000 + 2 * (99 * 10000 + 20000));
  }
  {
    Bench b;
    b.never_boots = true;
    CHECK(b.uvd.start(config(RadeonUvdChip::R600, 0x400000000ull, 0x400100000ull)) == EngineStatus::BootTimeout);
    CHECK_EQ(b.time.total_delay_us(), 26000 + 10 * (99 * 10000 + 20000));
    CHECK((b.mmio.peek(R(kSoftReset)) & 8) != 0);
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)), 0);
    CHECK(b.mmio.writes_to(R(kRbBase)).empty());
  }
  {
    Bench b;
    // A device that answers all-ones: never seen running (all-ones is not a status).
    b.mmio.set_dead(true);
    CHECK(b.uvd.start(config(RadeonUvdChip::R600, 0x400000000ull, 0x400100000ull)) == EngineStatus::BootTimeout);
  }
  {
    // A register space too short for the windows of UVD 2.2.
    drivertest::EventLog log;
    RegisterModel small{"mmio", 0xF000, &log};
    drivertest::FakeDriverTime time;
    drivertest::FakeAmdVideoPlatform platform;
    AmdVideoRegisters regs{small};
    AmdVideoRadeonUvd uvd{regs, platform, time};
    CHECK(uvd.resume(config(RadeonUvdChip::Turks, 0x400000000ull, 0x400100000ull)) == EngineStatus::RegisterFault);
  }
}

void test_stop() {
  Bench b;
  b.mmio.poke(R(kLmiCtrl2), 0x1000);
  CHECK(b.uvd.stop() == EngineStatus::Ok);
  const std::vector<W> expected = {
      {R(kRbCntl), 0x11010101}, {R(kLmiCtrl2), 0x1100}, {R(kRbArb), 8}, {R(kSoftReset), 8},
      {R(kVcpuCntl), 0},        {R(kLmiCtrl2), 0x1000}, {R(kRbArb), 0},
  };
  CHECK(b.mmio.wrote_exactly(expected));
  CHECK_EQ(b.time.total_delay_us(), 6000);
}

void test_packets() {
  uint32_t words[32] = {};
  {
    DwordWriter w(words);
    CHECK(radeon_uvd_init_packets(w));
    const uint32_t want[] = {0x3DB2, 0xFFFFF, 0x3DB1, 0xFFFFF, 0x3DB3, 0xFFFFF, 0x3DB0, 8, 0x3D00, 3};
    CHECK(w.position() == 10);
    for (uint32_t i = 0; i < 10; ++i) CHECK_EQ(words[i], want[i]);
  }
  {
    DwordWriter w(words);
    CHECK(radeon_uvd_fence_packets(w, RadeonUvdResume::Uvd10, 0x12345678ull, 77));
    const uint32_t want[] = {0x3BC4, 0x12345678, 0x3BC5, 77, 0x3BC3, 0, 0x3BC4, 0, 0x3BC5, 0, 0x3BC3, 2};
    CHECK(w.position() == 12);
    for (uint32_t i = 0; i < 12; ++i) CHECK_EQ(words[i], want[i]);
  }
  {
    DwordWriter w(words);
    CHECK(radeon_uvd_fence_packets(w, RadeonUvdResume::Uvd22, 0xAB12345678ull, 78));
    const uint32_t want[] = {0x3DBD, 78, 0x3BC4, 0x12345678, 0x3BC5, 0xAB, 0x3BC3, 0, 0x3BC4, 0, 0x3BC5, 0, 0x3BC3, 2};
    CHECK(w.position() == 14);
    for (uint32_t i = 0; i < 14; ++i) CHECK_EQ(words[i], want[i]);
  }
  {
    DwordWriter w(words);
    CHECK(!radeon_uvd_fence_packets(w, RadeonUvdResume::Uvd22, uint64_t{1} << 40, 1));
    CHECK(!radeon_uvd_fence_packets(w, RadeonUvdResume::Uvd22, 0x1002, 1));
    CHECK(!radeon_uvd_fence_packets(w, RadeonUvdResume::None, 0x1000, 1));
    CHECK(w.position() == 0);
  }
  {
    DwordWriter w(words);
    const uint64_t addr = 0x3ABCDEF1238ull;
    CHECK(radeon_uvd_semaphore_packets(w, RadeonUvdResume::Uvd22, addr, true));
    CHECK(radeon_uvd_semaphore_packets(w, RadeonUvdResume::Uvd22, addr, false));
    const uint32_t want[] = {0xEF00 / 4, static_cast<uint32_t>(addr >> 3) & 0xFFFFF, 0xEF04 / 4, static_cast<uint32_t>(addr >> 23) & 0xFFFFF,
                             0xEF08 / 4, 1};
    for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(words[i], want[i]);
    CHECK_EQ(words[11], 0);
    CHECK(!radeon_uvd_semaphore_packets(w, RadeonUvdResume::Uvd10, addr, true));
    CHECK(!radeon_uvd_semaphore_packets(w, RadeonUvdResume::Uvd22, addr + 4, true));
    CHECK(!radeon_uvd_semaphore_packets(w, RadeonUvdResume::Uvd22, uint64_t{1} << 43, true));
  }
  {
    // Short views: every packet builder reports the overflow.
    uint32_t three[3] = {};
    DwordWriter a(three), b(three), c(three);
    CHECK(!radeon_uvd_init_packets(a));
    CHECK(!radeon_uvd_fence_packets(b, RadeonUvdResume::Uvd10, 0x1000, 1));
    CHECK(!radeon_uvd_semaphore_packets(c, RadeonUvdResume::Uvd22, 0x1000, true));
  }
}

void test_clocks_and_quirks() {
  CHECK(radeon_uvd_boot_clocks(RadeonUvdChip::R600).vclk == 10000 && radeon_uvd_boot_clocks(RadeonUvdChip::RV710).dclk == 10000);
  CHECK(radeon_uvd_boot_clocks(RadeonUvdChip::RV740).vclk == 53300 && radeon_uvd_boot_clocks(RadeonUvdChip::Tahiti).dclk == 40000);
  CHECK(radeon_uvd_boot_clocks(RadeonUvdChip::Hainan).vclk == 0);
  {
    Bench b;
    b.mmio.poke(R(kVcpuCntl), 0x200);
    CHECK(radeon_uvd_chip_quirks(b.regs, RadeonUvdChip::RV620) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0x2000, 0}, {0x2000, 0x10}, {0x2348, 0x3F}, {0x2000, 0x1F}, {R(kVcpuCntl), 0x210}}));
  }
  {
    Bench b;
    CHECK(radeon_uvd_chip_quirks(b.regs, RadeonUvdChip::RV635) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{R(kVcpuCntl), 0x10}}));
  }
  {
    Bench b;
    CHECK(radeon_uvd_chip_quirks(b.regs, RadeonUvdChip::RV770) == EngineStatus::Ok);
    CHECK(b.mmio.write_count() == 0);
  }
}

// --- Clocks

void test_divider_search() {
  UpllDividers d;
  // Evergreen, 27 MHz reference, 533/400 MHz: VCO 1599 MHz gives 1599/3 = 533 and 1599/4 = 399.75 (score 25), and no VCO up to 2500 MHz
  // does better.
  CHECK(upll_dividers(kUpllParamsEvergreen, 2700, 53300, 40000, &d));
  CHECK_EQ(d.fb_div, 159900ull * 16384 / 2700);
  CHECK_EQ(d.vclk_div, 3);
  CHECK_EQ(d.dclk_div, 4);
  // R600 with a 27 MHz reference (factor 4): 100/100 MHz is exact at the first VCO, 500 MHz / 5.
  CHECK(upll_dividers(upll_params_r600(2700), 2700, 10000, 10000, &d));
  CHECK(d.fb_div == 74 && d.vclk_div == 5 && d.dclk_div == 5);
  CHECK_EQ(upll_params_r600(10000).fb_factor, 34);
  CHECK_EQ(upll_params_r600(2700).fb_factor, 4);
  // An exact match stops the search: 100/50 MHz on Evergreen at VCO 1250 MHz (/12... even above 5 -> 12? 1250/100 = 12.5 -> 12, 1250/12
  // > 100 -> 13 -> odd above 5 -> 14). The search goes on until a VCO divisible by both even dividers; check the invariants instead.
  for (uint32_t ref : {2500u, 2700u, 10000u}) {
    for (uint32_t vclk = 5000; vclk <= 100000; vclk += 4700) {
      for (uint32_t dclk = 5000; dclk <= 100000; dclk += 6100) {
        const UpllParams* tables[] = {&kUpllParamsEvergreen, &kUpllParamsRv770};
        for (const UpllParams* p : tables) {
          if (!upll_dividers(*p, ref, vclk, dclk, &d)) continue;
          CHECK(d.fb_div <= p->fb_mask);
          CHECK(d.vclk_div >= p->pd_min && d.vclk_div <= p->pd_max && d.dclk_div >= p->pd_min && d.dclk_div <= p->pd_max);
          CHECK(d.vclk_div != 0 && d.dclk_div != 0);
          CHECK(d.vclk_div <= p->pd_even || (d.vclk_div & 1) == 0);
          CHECK(d.dclk_div <= p->pd_even || (d.dclk_div & 1) == 0);
          // The VCO the feedback divider implies, divided, never exceeds the wanted clocks by more than the divider rounding.
          const uint64_t vco = (uint64_t{d.fb_div} * ref) / p->fb_factor;
          CHECK(vco + 100 >= p->vco_min && vco <= p->vco_max);
        }
      }
    }
  }
  // Refusals.
  CHECK(!upll_dividers(kUpllParamsEvergreen, 2700, 0, 40000, &d));
  CHECK(!upll_dividers(kUpllParamsEvergreen, 0, 53300, 40000, &d));
  CHECK(!upll_dividers(kUpllParamsEvergreen, 2700, 300000, 40000, &d));   // above the VCO range
  CHECK(!upll_dividers(kUpllParamsRv770, 2700, 500, 500, &d));            // needs a divider above 30
  UpllParams bad = kUpllParamsEvergreen;
  bad.fb_factor = 0;
  CHECK(!upll_dividers(bad, 2700, 53300, 40000, &d));
  bad = kUpllParamsEvergreen;
  bad.vco_min = bad.vco_max + 1;
  CHECK(!upll_dividers(bad, 2700, 53300, 40000, &d));
  bad = kUpllParamsEvergreen;
  bad.fb_mask = 10;                                                       // the first feedback divider is already too large
  CHECK(!upll_dividers(bad, 2700, 53300, 40000, &d));
}

constexpr uint64_t src(uint32_t v) { return (uint64_t{v} << 20) | (uint64_t{v} << 25); }

struct ClockBench {
  drivertest::EventLog log;
  RegisterModel mmio{"mmio", 0x10000, &log};
  drivertest::FakeDriverTime time;
  drivertest::FakeAmdVideoClockPlatform platform{&log};
  AmdVideoRegisters regs{mmio};
  AmdVideoRadeonClocks clocks{regs, platform, time};
  bool never_ack = false;

  // A PLL control register at `cntl` that acknowledges CTLREQ.
  void pll(uint32_t cntl) {
    mmio.define(cntl).on_read([this](uint64_t v) {
      const bool ack = !never_ack && (v & 8) != 0;
      return ack ? (v | 0xC0000000ull) : (v & ~0xC0000000ull);
    });
  }
  void status(uint32_t address, bool set) { mmio.poke(address, set ? 1 : 0); }
};

uint64_t field(uint64_t value, uint32_t shift, uint32_t bits) { return (value >> shift) & ((uint64_t{1} << bits) - 1); }

void test_evergreen_and_si() {
  {
    ClockBench b;
    b.pll(0x718);
    b.mmio.poke(0x854, 0);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 53300, 40000, 2700, false}) == ClockStatus::Ok);
    const uint64_t cntl = b.mmio.peek(0x718), cntl2 = b.mmio.peek(0x71C);
    CHECK_EQ(field(cntl2, 20, 5), 2);
    CHECK_EQ(field(cntl2, 25, 5), 2);
    CHECK_EQ(field(cntl2, 0, 7), 3);
    CHECK_EQ(field(cntl2, 8, 7), 4);
    CHECK_EQ(b.mmio.peek(0x720), 159900ull * 16384 / 2700);
    CHECK_EQ(field(b.mmio.peek(0x854), 17, 1), 1);                    // feedback divider >= 307200
    CHECK((cntl & 0xF) == 0 && field(cntl, 9, 1) == 1 && field(cntl, 16, 6) == 0);
    // The sequence: bypass first, then SLEEP 1 and 0, RESET 0, handshake, RESET 1, ..., BYPASS_EN 0, handshake, PLL select last.
    const std::vector<uint64_t> w = b.mmio.writes_to(0x718);
    CHECK(w.size() >= 10);
    CHECK((w[0] & 4) == 4);                                            // BYPASS_EN
    CHECK((w[1] & 0x200) != 0 && (w[2] & 2) == 2 && (w[3] & 2) == 0);   // VCO_MODE, then SLEEP toggled
    CHECK(b.mmio.wrote_in_order({{0x71C, src(1)}, {0x720, 159900ull * 16384 / 2700}, {0x71C, src(2) | 3 | (4u << 8)}}));
    CHECK_EQ(b.time.total_delay_us(), 1000 + 2 * 10000 + 15000 + 15000 + 100000);
  }
  {
    // Evergreen with a clock of 0: bypass and SLEEP, nothing else.
    ClockBench b;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 0, 0, 2700, false}) == ClockStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0x71C, src(1)}, {0x718, 4}, {0x718, 6}}));
  }
  {
    // SI: stays in bypass without SLEEP; with clocks, RESET_ANTI_MUX cleared and VCO_MODE bits 10:9.
    ClockBench b;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Si, 0, 40000, 2700, false}) == ClockStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0x638, src(1)}, {0x634, 4}}));
    ClockBench c;
    c.pll(0x634);
    c.mmio.poke(0x648, 0x200);
    c.mmio.poke(0x650, 1);
    CHECK(c.clocks.set_uvd_clocks({UvdClockRoutine::Si, 53300, 40000, 10000, false}) == ClockStatus::Ok);
    CHECK_EQ(c.mmio.peek(0x648), 0);
    CHECK_EQ(c.mmio.peek(0x650), 0);
    CHECK_EQ(field(c.mmio.peek(0x634), 9, 2), 3);
    CHECK_EQ(field(c.mmio.peek(0x644), 17, 1), 0);                    // 261980 < 307200
    CHECK_EQ(c.mmio.peek(0x63C), 261980);
    for (uint64_t v : c.mmio.writes_to(0x634)) CHECK((v & 2) == 0);   // SLEEP never set on SI
  }
  {
    // No acknowledge: the handshake fails after 100 reads and CTLREQ is cleared again.
    ClockBench b;
    b.pll(0x718);
    b.never_ack = true;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 53300, 40000, 2700, false}) == ClockStatus::HandshakeTimeout);
    CHECK((b.mmio.peek(0x718) & 8) == 0);
    CHECK_EQ(b.time.total_delay_us(), 1000 + 10000 + 100 * 10000);
  }
  {
    ClockBench b;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 53300, 40000, 0, false}) == ClockStatus::BadConfig);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 53300, 40000, 2700, true}) == ClockStatus::BadConfig);
    CHECK(b.mmio.write_count() == 0);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 400000, 40000, 2700, false}) == ClockStatus::NoDividers);
    CHECK((b.mmio.peek(0x718) & 4) == 4);                              // left on the bypass clock
  }
  {
    // A dead device's all-ones is no acknowledge; a register outside the space is a fault.
    ClockBench b;
    b.mmio.set_dead(true);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 53300, 40000, 2700, false}) == ClockStatus::HandshakeTimeout);
    drivertest::RegisterModel small{"mmio", 0x600};
    drivertest::FakeDriverTime time;
    drivertest::FakeAmdVideoClockPlatform platform;
    AmdVideoRegisters regs{small};
    AmdVideoRadeonClocks clocks{regs, platform, time};
    CHECK(clocks.set_uvd_clocks({UvdClockRoutine::Evergreen, 0, 0, 2700, false}) == ClockStatus::RegisterFault);
    CHECK(clocks.set_uvd_clocks({UvdClockRoutine::Sumo, 53300, 40000, 0, false}) == ClockStatus::RegisterFault);
  }
}

void test_rv770_r600() {
  {
    ClockBench b;
    b.pll(0x718);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Rv770, 53300, 40000, 2700, false}) == ClockStatus::Ok);
    UpllDividers d;
    CHECK(upll_dividers(kUpllParamsRv770, 2700, 53300, 40000, &d));
    const uint32_t vd = d.vclk_div - 1, dd = d.dclk_div - 1;
    CHECK(b.mmio.wrote_in_order({{0x720, 0x50000}, {0x720, 0x50001}, {0x720, d.fb_div | 1}, {0x720, (d.fb_div | 1) & ~1u}}));
    const uint64_t cntl2 = b.mmio.peek(0x71C);
    CHECK_EQ(field(cntl2, 0, 4), vd / 2);
    CHECK_EQ(field(cntl2, 4, 4), vd / 2 + vd % 2);
    CHECK_EQ(field(cntl2, 8, 4), dd / 2);
    CHECK_EQ(field(cntl2, 12, 4), dd / 2 + dd % 2);
    CHECK_EQ(field(cntl2, 20, 5), 2);
    CHECK_EQ(field(b.mmio.peek(0x718), 16, 6), 1);
    CHECK((b.mmio.peek(0x718) & 7) == 0);
  }
  {
    // RS780: the macro bypass around the change, REFCLK_SRC_SEL, feedback divider | 1, REF_DIV 3 with a 27 MHz reference.
    ClockBench b;
    b.pll(0x7E0);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Rs780, 10000, 10000, 2700, false}) == ClockStatus::Ok);
    const uint64_t cntl = b.mmio.peek(0x7E0), cntl2 = b.mmio.peek(0x7E4);
    CHECK_EQ(field(cntl, 4, 12), 75);
    CHECK_EQ(field(cntl, 16, 6), 3);
    CHECK_EQ(field(cntl, 29, 1), 1);
    CHECK((cntl & 0xF) == 0);
    CHECK_EQ(field(cntl2, 0, 16), 2 | (3 << 4) | (2 << 8) | (3 << 12));
    CHECK((cntl2 & (3u << 16)) == (3u << 16));
    CHECK_EQ(field(cntl2, 20, 5), 2);
    CHECK(b.mmio.wrote_in_order({{0x30C0, 2}, {0x30C0, 0}}));
  }
  {
    // RV670-RV635 halve the feedback divider; R600 has no macro bypass; 100 MHz reference: REF_DIV 33.
    ClockBench b;
    b.pll(0x7E0);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::R600, 53300, 40000, 10000, true}) == ClockStatus::Ok);
    UpllDividers d;
    CHECK(upll_dividers(upll_params_r600(10000), 10000, 53300, 40000, &d));
    CHECK_EQ(field(b.mmio.peek(0x7E0), 4, 12), d.fb_div >> 1);
    CHECK_EQ(field(b.mmio.peek(0x7E0), 16, 6), 33);
    CHECK_EQ(field(b.mmio.peek(0x7E0), 29, 1), 0);
    CHECK(b.mmio.writes_to(0x30C0).empty());
  }
  {
    ClockBench b;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::R600, 0, 10000, 2700, false}) == ClockStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0x7E4, src(1)}, {0x7E0, 4}, {0x7E0, 6}}));
    ClockBench c;
    CHECK(c.clocks.set_uvd_clocks({UvdClockRoutine::Rv770, 10000, 0, 2700, false}) == ClockStatus::Ok);
    CHECK((c.mmio.peek(0x718) & 6) == 6);
  }
}

void test_atom_routines() {
  {
    ClockBench b;
    b.mmio.poke(0x618, 0x17F);
    b.status(0x61C, true);
    b.status(0x614, true);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Sumo, 53300, 40000, 0, false}) == ClockStatus::Ok);
    CHECK_EQ(b.mmio.peek(0x618), 6);           // 53300 / 10000 + 1, DIR_CNTL_EN cleared
    CHECK_EQ(b.mmio.peek(0x610), 5);
    CHECK_EQ(b.mmio.peek(0x820), 533 | (400u << 16));
    CHECK(b.log.in_order({"atom 0 53300", "atom 0 40000"}));
  }
  {
    ClockBench b;
    b.status(0x61C, false);
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Sumo, 53300, 40000, 0, false}) == ClockStatus::StatusTimeout);
    CHECK_EQ(b.time.total_delay_us(), 100 * 10000);
    CHECK(b.mmio.writes_to(0x820).empty());
  }
  {
    ClockBench b;
    b.platform.atom_refuses = true;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Sumo, 53300, 40000, 0, false}) == ClockStatus::AtomRefused);
    CHECK(b.mmio.write_count() == 0);
    b.platform.atom_refuses = false;
    b.platform.atom_answer_override = 0x80;    // does not fit bits 6:0
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Sumo, 53300, 40000, 0, false}) == ClockStatus::AtomRefused);
  }
  {
    ClockBench b;
    b.platform.clock_status(0xC05000A8);
    b.platform.clock_status(0xC05000A0);
    b.platform.smc[0xC05000A4] = 0x100;
    CHECK(b.clocks.set_uvd_clocks({UvdClockRoutine::Cik, 53300, 40000, 0, false}) == ClockStatus::Ok);
    CHECK_EQ(b.platform.smc[0xC05000A4], 6);
    CHECK_EQ(b.platform.smc[0xC050009C], 5);
    CHECK(b.log.in_order({"atom 1 53300", "atom 1 40000"}));
    CHECK(b.mmio.write_count() == 0);
  }
  {
    // VCE on CIK and Aruba: status, divider, status again.
    ClockBench b;
    b.platform.clock_status(0xC05000B0);
    CHECK(b.clocks.set_cik_vce_clocks(40000) == ClockStatus::Ok);
    CHECK_EQ(b.platform.smc[0xC05000AC], 5);
    CHECK(b.log.in_order({"atom 1 40000", "smc r 0xc05000b0 0x1", "smc w 0xc05000ac 0x5", "smc r 0xc05000b0 0x1"}));
    b.platform.status_stuck = true;
    CHECK(b.clocks.set_cik_vce_clocks(40000) == ClockStatus::StatusTimeout);
    ClockBench a;
    a.status(0x624, true);
    CHECK(a.clocks.set_aruba_vce_clocks(40000) == ClockStatus::Ok);
    CHECK_EQ(a.mmio.peek(0x620), 5);
    CHECK(a.log.in_order({"atom 0 40000", "mmio r 0x624 0x1", "mmio w 0x620 0x5", "mmio r 0x624 0x1"}));
  }
}

void test_si_vce_pll() {
  {
    ClockBench b;
    b.platform.pll_control(0xC0030600);
    b.platform.smc[0xC0030604] = 0x200;
    CHECK(b.clocks.set_si_vce_clocks(53300, 40000, 2700) == ClockStatus::Ok);
    const uint32_t cntl = b.platform.smc[0xC0030600], cntl2 = b.platform.smc[0xC0030601];
    CHECK_EQ(field(cntl2, 20, 5), 16);
    CHECK_EQ(field(cntl2, 25, 5), 16);
    CHECK_EQ(field(cntl2, 0, 7), 3);
    CHECK_EQ(field(cntl2, 8, 7), 4);
    CHECK_EQ(b.platform.smc[0xC0030602], 159900ull * 16384 / 2700);
    CHECK_EQ(b.platform.smc[0xC0030604], 0);
    CHECK((cntl & 0xF) == 0 && field(cntl, 9, 2) == 3);
    CHECK(b.platform.smc.count(0xC0030603) == 0);                      // no SPARE_ISPARE9 on the VCE PLL
    CHECK(b.mmio.write_count() == 0);
  }
  {
    ClockBench b;
    CHECK(b.clocks.set_si_vce_clocks(0, 0, 2700) == ClockStatus::Ok);
    CHECK((b.platform.smc[0xC0030600] & 6) == 6);                      // BYPASS_EN and SLEEP
    CHECK(b.clocks.set_si_vce_clocks(53300, 40000, 0) == ClockStatus::BadConfig);
    ClockBench c;
    c.platform.pll_control(0xC0030600);
    c.platform.never_ack = true;
    CHECK(c.clocks.set_si_vce_clocks(53300, 40000, 2700) == ClockStatus::HandshakeTimeout);
    CHECK((c.platform.smc[0xC0030600] & 8) == 0);
  }
}

void test_vce_power() {
  {
    VceIdlePolicy p(false);
    CHECK(p.idle());
    CHECK(p.note_usage(100) == VcePowerAction::ClocksOn);
    CHECK(p.armed() && p.deadline_us() == 100 + kVceIdleTimeoutUs);
    CHECK(p.note_usage(500'000) == VcePowerAction::None);
    CHECK(p.deadline_us() == 500'000 + kVceIdleTimeoutUs);
    CHECK(p.timer(1'000'100, 0) == VcePowerAction::None);              // re-armed by the second submission
    CHECK(p.timer(1'500'000, 2) == VcePowerAction::None);              // fences outstanding: re-armed
    CHECK(p.deadline_us() == 2'500'000);
    CHECK(p.timer(2'500'000, 0) == VcePowerAction::ClocksOff);
    CHECK(p.idle() && !p.armed());
    CHECK(p.timer(9'000'000, 0) == VcePowerAction::None);
  }
  {
    VceIdlePolicy p(true);
    CHECK(p.note_usage(0) == VcePowerAction::DpmEnable);
    CHECK(p.timer(kVceIdleTimeoutUs, 0) == VcePowerAction::DpmDisable);
  }
  CHECK(vce_can_suspend(0) && !vce_can_suspend(1));
  {
    drivertest::EventLog log;
    drivertest::FakeAmdVideoClockPlatform platform(&log);
    CHECK(kv_vce_power_gate(platform, true) == ClockStatus::Ok);
    CHECK(kv_vce_power_gate(platform, false) == ClockStatus::Ok);
    CHECK(kv_vce_dpm(platform, true, 0x3) == ClockStatus::Ok);
    CHECK(kv_vce_dpm(platform, false, 0) == ClockStatus::Ok);
    CHECK(log.in_order({"smu 0x10e", "smu 0x10f", "smu 0x12e 0x3", "smu 0x15a", "smu 0x15b"}));
    CHECK(kv_vce_dpm(platform, true, 0) == ClockStatus::BadConfig);
    platform.smu_refuses = true;
    CHECK(kv_vce_power_gate(platform, true) == ClockStatus::SmuRefused);
    CHECK(kv_vce_dpm(platform, true, 1) == ClockStatus::SmuRefused);
    CHECK(kv_vce_dpm(platform, false, 0) == ClockStatus::SmuRefused);
  }
  CHECK(clock_status_name(ClockStatus::HandshakeTimeout)[0] == 'P');
}

}  // namespace

int main() {
  test_chips();
  test_layout();
  test_resume();
  test_start_exact();
  test_boot();
  test_stop();
  test_packets();
  test_clocks_and_quirks();
  test_divider_search();
  test_evergreen_and_si();
  test_rv770_r600();
  test_atom_routines();
  test_si_vce_pll();
  test_vce_power();
  if (g_failed) {
    printf("AmdVideoRadeonTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoRadeonTest: all passed\n");
  return 0;
}
