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

// Host test of the VCE bring-up of the AMD video unit (AmdVideoVce) against docs/Hardware/AMD/VideoCodecs.md sections 6, 7.5 and 8.2 and
// VideoCodecs.Legacy.md 1.5/1.6: the exact register writes of the VCE 2.0 start worked out by hand, the VCE 1.0 signature validation and
// its failures, VCE 3 pipes through GRBM_GFX_INDEX (harvested pipes, a pipe that does not boot), the stops with their idle waits, firmware
// retries, the refused Stoney-class VCE 3 and bad configurations, and a dead device.
#include <stdio.h>
#include "DriverEventLog.hpp"
#include "FakeAmdVideoPlatform.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVce.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t R(uint32_t dword) { return uint64_t{dword} * 4; }
constexpr uint32_t kStatus = 0x8001, kVcpuCntl = 0x8005, kSoftReset = 0x8048, kGatingA = 0x80BE, kGatingB = 0x80BF;

// A VCE whose ECPU reports its firmware loaded (VCE_STATUS bit 1) once its clock is on and its reset has been released `boots_after` + 1
// times; `dead_pipe` (VCE 3) never boots while GRBM_GFX_INDEX selects it.
struct Bench {
  drivertest::EventLog log;
  RegisterModel mmio{"mmio", 0x24000, &log};
  drivertest::FakeDriverTime time;
  drivertest::FakeAmdVideoPlatform platform{&log};
  AmdVideoRegisters regs{mmio};
  AmdVideoVce vce{regs, platform, time};
  uint32_t releases = 0, boots_after = 0;
  int32_t dead_pipe = -1;
  bool never_boots = false, in_reset = true;

  Bench() {
    mmio.define(R(kSoftReset)).on_write([this](uint64_t v) {
      const bool reset = (v & 1) != 0;
      if (in_reset && !reset) ++releases;
      in_reset = reset;
    });
    mmio.define(R(kStatus)).on_read([this](uint64_t v) {
      const bool loaded = !never_boots && !(dead_pipe >= 0 && platform.selected == dead_pipe) && !in_reset && (mmio.peek(R(kVcpuCntl)) & 1) != 0 &&
                          releases > boots_after;
      return loaded ? (v | 2) : (v & ~uint64_t{2});
    });
  }
};

AmdVideoVceConfig config(VceModel model, Chip chip, uint64_t buffer, uint32_t pipes = 1, uint32_t harvest = 0) {
  AmdVideoVceConfig c;
  c.model = model;
  c.chip = chip;
  c.buffer = buffer;
  c.harvest = harvest;
  if (!vce_layout(model, pipes, buffer, &c.layout)) printf("layout refused\n");
  c.rings = 2;
  c.ring[0] = {0x0000000500001000ull, 0x1000, 0};
  c.ring[1] = {0x0000000500002000ull, 0x1000, 0x10};
  c.ring[2] = {0x0000000500003000ull, 0x1000, 0};
  return c;
}

void test_vce20_exact() {
  Bench b;
  AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Bonaire, 0x123400000ull);
  CHECK(b.vce.start(c) == EngineStatus::Ok);
  const std::vector<W> expected = {
      {R(kStatus), 1},                                                   // 1
      {R(kGatingA), 0x40}, {R(kGatingA), 0x40040}, {R(0x81EF), 0x40},     // 2
      {R(kGatingB), 0x10}, {R(kGatingB), 0x10},
      {R(0x81E8), 7},                                                    // 3
      {R(kGatingA), 0x40040}, {R(0x81EF), 0x1FF040}, {R(0x81F0), 0x3F}, {R(kGatingB), 0xF7},   // 4: mc_resume
      {R(0x8526), 0x398000}, {R(0x853D), 0}, {R(0x852D), 0}, {R(0x852E), 0}, {R(0x8528), 0},
      {R(kVcpuCntl), 0x100000}, {R(0x8517), 0x1234000},
      {R(0x8009), 256}, {R(0x800A), 256 * 1024 - 256}, {R(0x800B), 256 * 1024}, {R(0x800C), 64 * 1024},
      {R(0x800D), 320 * 1024}, {R(0x800E), 24 * 1024 * 17},
      {R(0x851D), 0}, {R(0x84C0), 8},
      {R(0x8063), 0}, {R(0x8064), 0}, {R(0x8060), 0x1000}, {R(0x8061), 5}, {R(0x8062), 0x400},              // 5
      {R(0x805E), 0x10}, {R(0x805F), 0x10}, {R(0x805B), 0x2000}, {R(0x805C), 5}, {R(0x805D), 0x400},
      {R(kVcpuCntl), 0x100001},                                          // 6
      {R(kSoftReset), 1}, {R(kSoftReset), 0},                            // 7
      {R(kStatus), 2},                                                   // 9: JOB_BUSY cleared, the firmware's bit 1 stays
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(b.time.total_delay_us(), 100000);
  CHECK(b.mmio.violations().empty());

  // Stop: memory interface clean, block idle, stall, clean again, clock off, ECPU reset, status 0.
  b.mmio.poke(R(0x8527), 0x337F);
  b.mmio.clear_log();
  CHECK(b.vce.stop(c) == EngineStatus::Ok);
  const std::vector<W> stop = {{R(0x851D), 0x100}, {R(kVcpuCntl), 0x100000}, {R(kSoftReset), 1}, {R(kStatus), 0}};
  CHECK(b.mmio.wrote_exactly(stop));
}

void test_vce20_stop_busy() {
  {
    Bench b;   // the memory interface never reports clean: the engine is left running
    AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Bonaire, 0x123400000ull);
    CHECK(b.vce.stop(c) == EngineStatus::Busy);
    CHECK(b.mmio.write_count() == 0);
    CHECK_EQ(b.time.total_delay_us(), 999 * 10000);
  }
  {
    Bench b;   // busy for three reads of SRBM_STATUS2, then idle
    b.mmio.poke(R(0x8527), 0x1);
    b.platform.busy_reads_left = 3;
    AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Bonaire, 0x123400000ull);
    CHECK(b.vce.stop(c) == EngineStatus::Ok);
    CHECK(b.platform.busy_reads == 4);
    // The second LMI wait (mask 0x240) never succeeds with 0x1: 100 reads 1 ms apart, not an error.
    CHECK_EQ(b.time.total_delay_us(), 3 * 10000 + 99 * 1000);
  }
  {
    Bench b;
    b.mmio.poke(R(0x8527), 0x337F);
    b.platform.always_busy = true;
    AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Bonaire, 0x123400000ull);
    CHECK(b.vce.stop(c) == EngineStatus::Busy);
    CHECK(b.mmio.write_count() == 0);
  }
}

void test_vce10() {
  {
    Bench b;
    b.mmio.define(R(0x8384)).script({0x809, 0});     // DONE | PASS | BUSY, then idle
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
    c.keyselect = 0x77;
    CHECK(b.vce.start(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_in_order({{R(kStatus), 1},           {R(0x816F), 0x1FF000}, {R(0x8170), 0x3F},       {R(kGatingB), 0},
                                 {R(0x8388), 4},            {R(0x83A6), 0x398000}, {R(0x8037), 16},         {R(0x8009), 0x40000100},
                                 {R(0x800B), 0x40040000},   {R(0x800D), 0x40050000}, {R(0x839D), 0},        {R(0x8386), 0x77},
                                 {R(0x8060), 0x1000},       {R(kVcpuCntl), 1},     {R(kSoftReset), 5},      {R(kSoftReset), 0},
                                 {R(kStatus), 0}}));
    CHECK(b.mmio.writes_to(R(0x84C0)).empty());   // the VCE 1.0 resume enables no trap (Legacy 1.5)
    CHECK_EQ(b.time.total_delay_us(), 2 * 10000 + 100000);
  }
  {
    // Validated before: only the stall bit, no windows, no key.
    Bench b;
    b.mmio.poke(R(0x8386), 0x77);
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Verde, 0x40000000ull);
    CHECK(b.vce.start(c) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(R(0x8009)).empty() && b.mmio.writes_to(R(0x8386)).empty());
    CHECK(b.mmio.wrote_in_order({{R(kStatus), 1}, {R(0x839D), 0}, {R(0x8060), 0x1000}}));
  }
  {
    Bench b;   // DONE never
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
    CHECK(b.vce.start(c) == EngineStatus::FirmwareTimeout);
    CHECK(b.mmio.read_count(R(0x8384)) == 10);
    CHECK(b.mmio.writes_to(R(kVcpuCntl)).empty());
    CHECK_EQ(b.mmio.peek(R(kStatus)), 0);
  }
  {
    Bench b;   // DONE without PASS
    b.mmio.define(R(0x8384)).reset_value(0x800);
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
    CHECK(b.vce.start(c) == EngineStatus::FirmwareRejected);
  }
  {
    Bench b;   // PASS, BUSY never clears
    b.mmio.define(R(0x8384)).reset_value(0x809);
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
    CHECK(b.vce.start(c) == EngineStatus::FirmwareTimeout);
  }
  {
    // Stop: ECPU | FME reset and only CLK_EN cleared.
    Bench b;
    b.mmio.poke(R(0x83A7), 0x240);
    b.mmio.poke(R(kVcpuCntl), 0x80001);
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
    CHECK(b.vce.stop(c) == EngineStatus::Ok);
    const std::vector<W> stop = {{R(0x839D), 0x100}, {R(kVcpuCntl), 0x80000}, {R(kSoftReset), 5}, {R(kStatus), 0}};
    CHECK(b.mmio.wrote_exactly(stop));
  }
  {
    // Never boots: ten attempts, then clock off and ECPU | FME held.
    Bench b;
    b.never_boots = true;
    b.mmio.poke(R(0x8386), 1);
    AmdVideoVceConfig c = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
    CHECK(b.vce.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.time.total_delay_us(), 100000 + 10 * (99 * 10000 + 20000));
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)) & 1, 0);
    CHECK_EQ(b.mmio.peek(R(kSoftReset)) & 5, 5);
    CHECK_EQ(b.mmio.peek(R(kStatus)), 0);
  }
}

void test_vce30_pipes() {
  {
    // Tonga, both pipes: rings once (under pipe 0), each pipe its own stack and data windows, GRBM restored after each.
    Bench b;
    AmdVideoVceConfig c = config(VceModel::Vce30, Chip::Tonga, 0x123400000ull, 2, 0);
    c.rings = 3;
    CHECK(b.vce.start(c) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(R(0x8060)).size() == 1 && b.mmio.writes_to(R(0x80D4)).size() == 1);
    const std::vector<uint64_t> offset1 = b.mmio.writes_to(R(0x800B));
    CHECK(offset1.size() == 2 && offset1[0] == c.layout.window[0][1].offset_register && offset1[1] == c.layout.window[1][1].offset_register);
    CHECK(offset1[1] == 384 * 1024 + 64 * 1024 + (16 * 1024 * 16 + 52 * 1024));
    CHECK(b.log.in_order({"vce select 0", "mmio w 0x20180 0x1000", "mmio w 0x2165c 0x1234000", "vce restore", "vce select 1",
                          "mmio w 0x2165c 0x1234000", "vce restore"}));
    CHECK(b.mmio.writes_to(R(kGatingB)) == std::vector<uint64_t>({0x1FF, 0x1FF}));
    CHECK(b.platform.selected == -1 && b.platform.violations.empty());
    CHECK_EQ(b.time.total_delay_us(), 2 * 100000);
    // Stop both.
    b.log.clear();
    CHECK(b.vce.stop(c) == EngineStatus::Ok);
    CHECK(b.log.in_order({"vce select 0", "mmio w 0x20120 0x1", "mmio w 0x20004 0x0", "vce restore", "vce select 1", "vce restore"}));
  }
  {
    // Fiji: pipe 1 is always harvested; one selection.
    Bench b;
    AmdVideoVceConfig c = config(VceModel::Vce30, Chip::Fiji, 0x123400000ull, 1, kVceHarvestPipe1);
    CHECK(b.vce.start(c) == EngineStatus::Ok);
    CHECK(b.platform.selects == 1);
  }
  {
    // Pipe 0 harvested: pipe 1 programs the rings and uses its own windows.
    Bench b;
    AmdVideoVceConfig c = config(VceModel::Vce30, Chip::Tonga, 0x123400000ull, 2, kVceHarvestPipe0);
    CHECK(b.vce.start(c) == EngineStatus::Ok);
    CHECK(b.log.in_order({"vce select 1", "mmio w 0x20180 0x1000", "vce restore"}));
    CHECK(b.mmio.writes_to(R(0x800B)) == std::vector<uint64_t>({c.layout.window[1][1].offset_register}));
    AmdVideoVceConfig one = config(VceModel::Vce30, Chip::Tonga, 0x123400000ull, 1, kVceHarvestPipe0);
    CHECK(b.vce.check(one) == EngineStatus::BadConfig);     // pipe 1's windows need the two-pipe layout
  }
  {
    // Pipe 1 never boots: it is stopped, pipe 0 is stopped again, every selection restored.
    Bench b;
    b.dead_pipe = 1;
    AmdVideoVceConfig c = config(VceModel::Vce30, Chip::Tonga, 0x123400000ull, 2, 0);
    CHECK(b.vce.start(c) == EngineStatus::BootTimeout);
    CHECK(b.log.in_order({"vce select 0", "vce restore", "vce select 1", "vce restore", "vce select 0", "mmio w 0x20120 0x1",
                          "vce restore"}));
    CHECK(b.platform.selected == -1 && b.platform.violations.empty());
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)) & 1, 0);
  }
  {
    // GRBM_GFX_INDEX cannot be taken.
    Bench b;
    b.platform.refuse_select = true;
    AmdVideoVceConfig c = config(VceModel::Vce30, Chip::Tonga, 0x123400000ull, 2, 0);
    CHECK(b.vce.start(c) == EngineStatus::RegisterFault);
    CHECK(b.vce.stop(c) == EngineStatus::RegisterFault);
    CHECK(b.mmio.write_count() == 0);
  }
  {
    // Stoney-class parts: the three BARs are not in the document.
    Bench b;
    AmdVideoVceConfig c = config(VceModel::Vce30, Chip::Polaris10, 0x123400000ull, 2, 0);
    CHECK(b.vce.start(c) == EngineStatus::Unsupported);
    CHECK(b.mmio.write_count() == 0);
    CHECK(vce_three_bars(Chip::Stoney) && vce_three_bars(Chip::VegaM) && !vce_three_bars(Chip::Fiji) && !vce_three_bars(Chip::Carrizo));
    // Their stop needs no BAR: CLK_EN and bit 21 cleared.
    b.mmio.poke(R(kVcpuCntl), 0x300001);
    CHECK(b.vce.stop(c) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.peek(R(kVcpuCntl)), 0x100000);
  }
}

void test_retries_and_refusals() {
  {
    Bench b;
    b.boots_after = 3;
    AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Kaveri, 0x123400000ull);
    CHECK(b.vce.start(c) == EngineStatus::Ok);
    CHECK_EQ(b.time.total_delay_us(), 100000 + 3 * (99 * 10000 + 20000));
  }
  Bench b;
  AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Bonaire, 0x123400000ull);
  AmdVideoVceConfig bad = c;
  bad.rings = 3;                                  // VCE 2.0 has two rings
  CHECK(b.vce.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.ring[1].address += 32;
  CHECK(b.vce.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.ring[0].wptr = 0x400;
  CHECK(b.vce.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.buffer += 0x1000;                           // the BAR was computed for another buffer
  CHECK(b.vce.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.harvest = kVceHarvestPipe1;                 // VCE 2.0 has no pipes to harvest
  CHECK(b.vce.start(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.model = VceModel::Vce40;
  CHECK(b.vce.start(bad) == EngineStatus::Unsupported);
  CHECK(b.vce.stop(bad) == EngineStatus::Unsupported);
  AmdVideoVceConfig both = config(VceModel::Vce30, Chip::Tonga, 0x123400000ull, 2, kVceHarvestPipe0 | kVceHarvestPipe1);
  CHECK(b.vce.start(both) == EngineStatus::BadConfig);
  AmdVideoVceConfig v1 = config(VceModel::Vce10, Chip::Tahiti, 0x40000000ull);
  v1.buffer = 0x40008000ull;                      // absolute windows of another buffer
  v1.layout.bar = static_cast<uint32_t>(v1.buffer >> 8);
  CHECK(b.vce.start(v1) == EngineStatus::BadConfig);
  CHECK(b.mmio.write_count() == 0);
}

void test_dead() {
  Bench b;
  b.mmio.set_dead(true);
  AmdVideoVceConfig c = config(VceModel::Vce20, Chip::Bonaire, 0x123400000ull);
  CHECK(b.vce.start(c) == EngineStatus::BootTimeout);    // all-ones never counts as "firmware loaded"
  CHECK(b.vce.stop(c) == EngineStatus::Busy);
  drivertest::FakeDriverTime time;
  drivertest::FakeAmdVideoPlatform platform;
  RegisterModel small("small", 0x20000);
  AmdVideoRegisters regs(small);
  AmdVideoVce vce(regs, platform, time);
  CHECK(vce.start(c) == EngineStatus::RegisterFault);
  CHECK(small.accesses().empty());
}

}  // namespace

int main() {
  test_vce20_exact();
  test_vce20_stop_busy();
  test_vce10();
  test_vce30_pipes();
  test_retries_and_refusals();
  test_dead();
  if (g_failed == 0) printf("AmdVideoVceTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
