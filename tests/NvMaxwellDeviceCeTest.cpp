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

// The copy-engine stage of the device (docs/Hardware/Nvidia/MaxwellPascal.md 7 step 7, 13.1, 14.1 "CE: log, clear") on the board model
// (FakeNvMaxwellBoard, whose CE status words are write-one-to-clear after model_ce_status()): the CEs PTOP lists that the chip's CE mask
// of 1.3 has join the stall tree with their PTOP bits; GM107's CE1, which PTOP lists but the chip does not have, stays masked and its
// registers are never touched; a status the firmware left is cleared at the start; service() logs BLOCKPIPE / NONBLOCKPIPE / LAUNCHERR
// in both register schemes (Maxwell 0x104908 + 0x1000 i with the launch error cleared by writing 0, Pascal 0x104410 + 0x80 i with the
// launch error code in bits 3:0 and no write), counts bits 13.1 does not name, reports a PRI-error read without writing, and stop()
// leaves the board as it was.
#include <stdio.h>
#include <string.h>
#include <string>
#include "FakeNvMaxwellBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;

namespace {

// 13.1, spelled out from the document.
constexpr uint32_t kMaxwellStatus = 0x104908, kMaxwellLaunch = 0x104f14, kMaxwellStride = 0x1000;
constexpr uint32_t kPascalStatus = 0x104410, kPascalLaunch = 0x104418, kPascalStride = 0x80;
constexpr uint32_t kBlockpipe = 1, kNonblockpipe = 2, kLaunchErr = 4;

NvMaxwellDeviceConfig config_for(FakeNvMaxwellBoard& b, uint16_t device) {
  NvMaxwellDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.firmware = &b.firmware;
  c.pci_device = device;
  c.subsystem_vendor = 0x1043;
  c.subsystem_device = 0x8517;
  c.bar1_bytes = nvmtest::kBoardBar1Bytes;
  c.bar2_bytes = nvmtest::kBoardBar2Bytes;
  return c;
}

// Writes the start made to registers in [from, to).
size_t span_written(const FakeNvMaxwellBoard& b, uint64_t from, uint64_t to) {
  size_t n = 0;
  for (const auto& w : b.bar0.writes()) n += w.offset >= from && w.offset < to;
  return n;
}

uint32_t status_reg(const FakeNvMaxwellBoard& b, uint32_t i) {
  return b.pascal() ? kPascalStatus + kPascalStride * i : kMaxwellStatus + kMaxwellStride * i;
}
uint32_t launch_reg(const FakeNvMaxwellBoard& b, uint32_t i) {
  return b.pascal() ? kPascalLaunch + kPascalStride * i : kMaxwellLaunch + kMaxwellStride * i;
}

// Raises CE i's status and its PMC bit (PTOP: CE i on bit 5 + i), runs one pass, drops the PMC bit.
NvMaxwellStatus raise(FakeNvMaxwellBoard& b, NvMaxwellDevice& d, uint32_t i, uint32_t status) {
  b.bar0.poke(status_reg(b, i), status);
  b.pend(1u << (5 + i));
  const NvMaxwellStatus s = d.service();
  b.bar0.poke(0x000100, 0);
  return s;
}

void test_maxwell(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  b.model_ce_status();
  // The firmware left CE0 with NONBLOCKPIPE pending: the start clears it before the bit is allowed.
  b.bar0.poke(status_reg(b, 0), kNonblockpipe);
  {
    NvMaxwellDevice d(config_for(b, device));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.running());
    if (!d.running()) printf("  %03x: %s\n", chipset, d.status());
    CHECK(d.ce_interrupts() == b.ce_interrupts());
    CHECK(d.ce_count() == static_cast<uint32_t>(__builtin_popcount(b.ce_interrupts())));
    CHECK(b.bar0.peek(status_reg(b, 0)) == 0);
    CHECK(d.counters().ce_stale == 1);
    CHECK(d.counters().ce_events == 0);
    CHECK(d.last_ce().instance == 0 && d.last_ce().status == kNonblockpipe);
    CHECK(b.bar0.peek(0x000640) == (nvmtest::kIntrAllowed | b.ce_interrupts()));
    // 15: the board's VBIOS has no performance table (GM107) or the chip has no open clock control (GM204): no levels, nothing reclocked.
    CHECK(d.perf() == nullptr && d.perf_missing()[0] != 0);
    CHECK(strstr(d.perf_missing(), chipset == 0x117 ? "boot clocks kept: " : "no open clock control") != nullptr);
    CHECK(d.set_performance_level(0) == NvMaxwellStatus::Unsupported);
    if (chipset == 0x117) CHECK(span_written(b, 0x137000, 0x137400) == 0);

    // CE2: a launch error with BLOCKPIPE. The status is written back (cleared), the launch error register read and cleared with 0.
    b.bar0.poke(launch_reg(b, 2), 0x00000123);
    b.bar0.clear_log();
    CHECK(raise(b, d, 2, kBlockpipe | kLaunchErr) == NvMaxwellStatus::Ok);
    CHECK(d.counters().ce_events == 1 && d.counters().ce_launch_errors == 1 && d.counters().ce_unknown == 0);
    CHECK(d.last_ce().instance == 2 && d.last_ce().launch_error && d.last_ce().launch_error_value == 0x123);
    CHECK(b.bar0.peek(status_reg(b, 2)) == 0);
    CHECK(!b.bar0.writes_to(launch_reg(b, 2)).empty() && b.bar0.writes_to(launch_reg(b, 2)).back() == 0);
    CHECK(b.bar0.peek(launch_reg(b, 2)) == 0);

    // A bit 13.1 does not name: counted, cleared with the rest; no launch error read.
    b.bar0.clear_log();
    CHECK(raise(b, d, 0, 0x100 | kBlockpipe) == NvMaxwellStatus::Ok);
    CHECK(d.counters().ce_events == 2 && d.counters().ce_unknown == 1 && d.counters().ce_launch_errors == 1);
    CHECK(b.bar0.peek(status_reg(b, 0)) == 0);
    CHECK(b.bar0.writes_to(launch_reg(b, 0)).empty());

    // A PMC bit with the status already clear: nothing logged, nothing written to the CE.
    b.bar0.clear_log();
    CHECK(raise(b, d, 0, 0) == NvMaxwellStatus::Ok);
    CHECK(d.counters().ce_events == 2);
    CHECK(b.bar0.writes_to(status_reg(b, 0)).empty());

    // A PRI error read (the CE behind the ring in reset): reported, the status is not written.
    b.bar0.clear_log();
    CHECK(raise(b, d, 0, 0xbadf1100) == NvMaxwellStatus::PrivError);
    CHECK(b.bar0.writes_to(status_reg(b, 0)).empty());
    CHECK(d.counters().ce_events == 2);
    b.bar0.poke(status_reg(b, 0), 0);

    if (chipset == 0x117 || chipset == 0x118) {
      // CE1 is in PTOP but not in the chip's mask (1.3: CE0 and CE2): its bit stays masked and a pending bit 6 reaches no CE register.
      CHECK((d.ce_interrupts() & 0x40) == 0);
      b.bar0.clear_log();
      b.bar0.poke(status_reg(b, 1), kBlockpipe);
      b.pend(0x40);
      CHECK(d.service() == NvMaxwellStatus::Ok);
      b.bar0.poke(0x000100, 0);
      CHECK(b.bar0.read_count(status_reg(b, 1)) == 0 && b.bar0.writes_to(status_reg(b, 1)).empty());
      CHECK(d.counters().ce_events == 2);
    } else {
      CHECK(raise(b, d, 1, kNonblockpipe) == NvMaxwellStatus::Ok);
      CHECK(d.counters().ce_events == 3 && d.last_ce().instance == 1);
    }
    d.stop();
    CHECK(d.ce_interrupts() == 0 && d.ce_count() == 0);
  }
  CHECK(b.untouched());
}

void test_pascal() {
  FakeNvMaxwellBoard b(0x134, 0x1b80);
  b.model_ce_status();
  {
    NvMaxwellDevice d(config_for(b, 0x1b80));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.ce_interrupts() == 0x60 && d.ce_count() == 2);
    CHECK(d.counters().ce_stale == 0);
    // Pascal: the launch error code is bits 3:0 of 0x104418 + 0x80 i (0xd INVALID_CONFIG); the register is not written.
    b.bar0.poke(launch_reg(b, 1), 0xd);
    b.bar0.clear_log();
    CHECK(raise(b, d, 1, kLaunchErr) == NvMaxwellStatus::Ok);
    CHECK(d.counters().ce_events == 1 && d.counters().ce_launch_errors == 1);
    CHECK(d.last_ce().instance == 1 && d.last_ce().launch_error_code == 0xd);
    CHECK(std::string(nvmaxwell_ce_launch_error_name(d.last_ce().launch_error_code)) == "INVALID_CONFIG");
    CHECK(b.bar0.writes_to(launch_reg(b, 1)).empty());
    CHECK(b.bar0.peek(status_reg(b, 1)) == 0);
    CHECK(raise(b, d, 0, kBlockpipe | kNonblockpipe) == NvMaxwellStatus::Ok);
    CHECK(d.counters().ce_events == 2 && d.last_ce().instance == 0 && !d.last_ce().launch_error);
    // Two CEs in one pass.
    b.bar0.poke(status_reg(b, 0), kBlockpipe);
    b.bar0.poke(status_reg(b, 1), kBlockpipe);
    b.pend(0x60);
    CHECK(d.service() == NvMaxwellStatus::Ok);
    b.bar0.poke(0x000100, 0);
    CHECK(d.counters().ce_events == 4);
    CHECK(b.bar0.peek(status_reg(b, 0)) == 0 && b.bar0.peek(status_reg(b, 1)) == 0);
  }
  CHECK(b.untouched());
}

void test_stale_read_fails_start() {
  // A CE whose status reads as a PRI error at the start: the start fails at the CE stage with everything undone.
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  b.bar0.poke(status_reg(b, 1), 0xbadf5040);
  {
    NvMaxwellDevice d(config_for(b, 0x13c0));
    CHECK(d.start() == NvMaxwellStatus::PrivError);
    CHECK(!d.running() && d.stage() == NvMaxwellStage::None);
    CHECK(std::string(d.status()).rfind("copy engines: ", 0) == 0);
    CHECK(b.bar0.writes_to(status_reg(b, 1)).empty());
  }
  CHECK(b.untouched());
}

}  // namespace

int main() {
  test_maxwell(0x117, 0x1380);   // GM107
  test_maxwell(0x124, 0x13c0);   // GM204
  test_pascal();                  // GP104
  test_stale_read_fails_start();
  return nvmaxtest::report("NvMaxwellDeviceCeTest");
}
