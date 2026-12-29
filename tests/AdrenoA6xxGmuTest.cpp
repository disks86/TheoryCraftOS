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

// The power side of the A6xx GMU parts (AdrenoA6xxGmuPower; docs/Hardware/Qualcomm/AdrenoA6xx.md 7.1, 8.2, 9.6, 15.1, 15.6 step 3) against the
// board model of tests/FakeAdrenoA6xxGmu.hpp, for the A630 (legacy GMU, HFI v1, raw image, fixed bandwidth table), the A650 (HFI v2, block
// image, fixed table) and the A623 (BCMs: the generated table):
// - prepare: the tables (speed-bin filter, ascending, the 16/4 limits), the ARC votes, the bandwidth table, ACD and the AOSS rule, the GMU
//   buffers, the image, the HFI queues in the chip's version, the RSCC/PDC; a failure at every step leaves nothing mapped, prepare again works;
// - power_up: AdrenoGmu.md 7.2 with nothing left on after a failed step, the lines attached by name, the HFI start the chip's version sends
//   (INIT with the debug buffer on the A630), the BOOT_SLUMBER request held until gpu_initialized(), the LLC slices;
// - power_down: slumber, the slices deactivated, nothing on, lines detached; a thousand cycles stay balanced;
// - faults: the watchdog bite through the `gmu` line and a CM3 fault polled with the lines refused; poll_fault() once per hang, the forced
//   slumber after it; force_off with and without a domain provider, and while already down; set_frequency deferred and applied.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoA6xxGmu.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using drivertest::FakeAdrenoA6xxGmuBoard;
using driver::ResourceStatus;
namespace greg = hardware::adreno_gmu::reg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA630 = 0x06030001, kA650 = 0x06050002, kA623 = 0x06020300, kA610 = 0x06010000;

// The ARC vote for the board's corner list (the same for gfx, mx and cx).
uint32_t expected_arc(uint32_t level) {
  const uint16_t corners[] = {16, 48, 64, 128, 192, 256, 320, 384, 416};
  uint32_t index = 0;
  while (corners[index] < level) ++index;
  return uint32_t{corners[index]} << 16 | index << 8 | index;
}

struct Notified {
  uint32_t count = 0;
  static void routine(void* context) { ++static_cast<Notified*>(context)->count; }
};

struct Rig {
  FakeAdrenoA6xxGmuBoard board;
  AdrenoA6xxGmuPower power{board.config};
  GmuPrepareReport report;
  Notified notified;
  explicit Rig(uint32_t chip_id, bool run = true) : board(chip_id) {
    power.set_fault_notify(&Notified::routine, &notified);
    if (run) prepare();
  }
  void prepare() {
    report = power.prepare();
    if (report.ok()) board.connect_hfi(power);
  }
};

void test_prepare_tables() {
  for (uint32_t id : {kA630, kA650}) {
    Rig r(id);
    CHECK(r.report.ok() && r.power.prepared());
    if (!r.report.ok()) printf("prepare %08x: %s\n", id, gmu_prepare_error_name(r.report.error));
    CHECK(r.power.legacy() == (id == kA630));
    // GPU table: off, then the three points of speed bin 0, ascending; the level starts at the top.
    const adreno_gmu::FrequencyTable& gpu = r.power.gpu_table();
    CHECK(gpu.count == 4 && gpu.entry[0].hz == 0 && gpu.entry[1].hz == 257'000'000 && gpu.entry[3].hz == 710'000'000);
    CHECK(r.power.current_hz() == 710'000'000);
    CHECK(r.power.gmu_table().count == 2 && r.power.gmu_table().entry[1].hz == 200'000'000);
    CHECK(r.power.gx_votes().size() == 4 && r.power.gx_votes()[1] == expected_arc(64) && r.power.gx_votes()[3] == expected_arc(256));
    CHECK(r.power.cx_votes().size() == 2 && r.power.cx_votes()[1] == expected_arc(48));
    // No BCMs on these parts: the chip's fixed table (the A630's "default": 3 DDR and 3 CNOC commands; the A650's: 3 and 1).
    const adreno_gmu::BandwidthTable& bw = r.power.bandwidth_table();
    CHECK(!r.report.generated_bandwidth && bw.levels == 1 && bw.ddr_commands == 3);
    CHECK(id == kA630 ? (bw.cnoc_commands == 3 && bw.ddr_address[1] == 0x5005c) : (bw.cnoc_commands == 1 && bw.ddr_address[2] == 0x5007c));
    // The buffers (the A630 family adds the debug buffer), the image, the queue table.
    CHECK(r.power.buffers().allocated() && r.power.buffers().has(adreno_gmu::AdrenoGmuBuffers::kDebug) == (id == kA630));
    CHECK(r.power.image().raw() == (id == kA630) && r.power.queues().ready());
    CHECK(r.power.queues().version() == (id == kA630 ? adreno_gmu::HfiVersion::V1 : adreno_gmu::HfiVersion::V2));
    // The interrupts masked until the boot unmasks them; the RSCC programmed (the PDC slave id).
    CHECK(r.board.gmu.writes_to(r.board.g(greg::gmu::kGmuAoHostInterruptMask)).back() == 0xffffffff);
    // The RSCC: in the `gmu` window on the A630 family, its own resource on the A650; the A630's PDC sequencer written by the host.
    CHECK(r.report.rpmh == adreno_gmu::RpmhStatus::Ok);
    CHECK(id == kA630 ? !r.board.pdc_seq.writes().empty() && r.board.rscc.writes().empty() : !r.board.rscc.writes().empty());
    // No ACD level: nothing went to the AOSS. Nothing is attached before the boot.
    CHECK(r.board.aoss.messages.empty() && !r.report.acd_enabled && r.board.lines.total_attached() == 0);
    // A second prepare is refused; unprepare then prepare again works and maps the same set.
    const size_t mapped = r.board.memory.regions.size();
    CHECK(r.power.prepare().error == GmuPrepareError::Config);
    CHECK(r.power.unprepare() && !r.power.prepared() && r.board.memory.regions.empty());
    r.prepare();
    CHECK(r.report.ok() && r.board.memory.regions.size() == mapped);
  }
}

void test_prepare_limits_and_acd() {
  {
    // More than 15 allowed points: the table stops at the 16 PERF_TABLE levels (off + 15), marked truncated.
    FakeAdrenoA6xxGmuBoard board(kA650);
    board.gpu_points.clear();
    for (uint32_t i = 0; i < 20; ++i) board.gpu_points.push_back({100'000'000ull + i * 10'000'000ull, 64, 1'000'000, 0, 0});
    board.refresh_points();
    AdrenoA6xxGmuPower power(board.config);
    const GmuPrepareReport report = power.prepare();
    CHECK(report.ok() && power.gpu_table().count == kGmuPerfGpuLevels && power.gpu_table().truncated);
  }
  {
    // ACD on a level, the AOSS takes the message: kept.
    FakeAdrenoA6xxGmuBoard board(kA650);
    board.gpu_points[2].acd_level = 0xa82a5ffd;
    board.refresh_points();
    AdrenoA6xxGmuPower power(board.config);
    const GmuPrepareReport report = power.prepare();
    CHECK(report.ok() && report.acd_enabled && !report.acd_dropped && board.aoss.messages.size() == 1);
    CHECK(board.aoss.messages.size() == 1 && board.aoss.messages[0] == "{class: gpu, res: acd, val: 1}");
    CHECK(power.gpu_table().entry[3].acd_level == 0xa82a5ffd);
  }
  for (int variant = 0; variant < 2; ++variant) {
    // The AOSS refuses, or there is none: ACD is dropped from every level.
    FakeAdrenoA6xxGmuBoard board(kA650);
    board.gpu_points[2].acd_level = 0xa82a5ffd;
    board.refresh_points();
    if (variant == 0) board.aoss.accepts = false;
    else board.config.aoss = nullptr;
    AdrenoA6xxGmuPower power(board.config);
    const GmuPrepareReport report = power.prepare();
    CHECK(report.ok() && !report.acd_enabled && report.acd_dropped && power.gpu_table().entry[3].acd_level == 0);
    CHECK(report.acd == (variant == 0 ? adreno_gmu::AossAcdStatus::Failed : adreno_gmu::AossAcdStatus::NoMailbox));
  }
  {
    // A623: the chip lists BCMs and has four levels: the generated table, and the GMU votes bandwidth itself.
    FakeAdrenoA6xxGmuBoard board(kA623);
    AdrenoA6xxGmuPower power(board.config);
    const GmuPrepareReport report = power.prepare();
    CHECK(report.ok() && report.generated_bandwidth && power.bandwidth_table().levels == 4 && power.bandwidth_levels().count == 4);
    CHECK(power.bandwidth_table().ddr_address[0] == 0x50000 && power.bandwidth_table().cnoc_address[0] == 0x5000c);
  }
}

void test_prepare_failures() {
  // Every missing required part, and parts without a GMU.
  for (int variant = 0; variant < 8; ++variant) {
    FakeAdrenoA6xxGmuBoard board(variant == 7 ? kA610 : kA650);
    switch (variant) {
      case 0: board.config.map = nullptr; break;
      case 1: board.config.time = nullptr; break;
      case 2: board.config.firmware = nullptr; break;
      case 3: board.config.allocator = &board.heap, board.config.gmu_memory = nullptr; break;
      case 4: board.config.command_db = nullptr; break;
      case 5: board.config.platform.resources = nullptr; break;
      case 6: board.config.platform.gmu = nullptr; break;
      default: break;   // the A610: a wrapper part
    }
    AdrenoA6xxGmuPower power(board.config);
    CHECK(power.prepare().error == GmuPrepareError::Config && !power.prepared() && board.memory.regions.empty());
    CHECK(!power.power_up() && power.last_failure() == GmuPowerFailure::NotPrepared && board.resources.all_off());
  }
  struct Case {
    const char* what;
    GmuPrepareError expected;
  };
  const Case cases[] = {{"no gfx.lvl", GmuPrepareError::Votes},     {"low corners", GmuPrepareError::Votes},
                        {"no cx.lvl", GmuPrepareError::Votes},      {"map fails", GmuPrepareError::Buffers},
                        {"no image", GmuPrepareError::NoFirmware},  {"bad image", GmuPrepareError::BadFirmware},
                        {"no xo.lvl", GmuPrepareError::Rpmh}};
  for (uint32_t id : {kA630, kA650}) {
    for (const Case& c : cases) {
      FakeAdrenoA6xxGmuBoard board(id);
      const std::string what = c.what;
      if (what == "no gfx.lvl") board.db.resources.erase("gfx.lvl");
      if (what == "low corners") board.db.add_rail("gfx.lvl", 0x30000, {16, 48});
      if (what == "no cx.lvl") board.db.resources.erase("cx.lvl");
      if (what == "map fails") board.memory.fail_at = 1;
      if (what == "no image") board.remove_image();
      if (what == "bad image") {
        // A630: a raw image that is not whole dwords; A650: a block whose payload runs past the end of the file.
        if (board.legacy()) board.image.push_back(0x11);
        else board.image.resize(board.image.size() - 4);
        board.publish();
      }
      if (what == "no xo.lvl") {
        if (!board.legacy()) continue;   // only parts before the A650 have the host program the PDC with cmd-db's addresses
        board.db.resources.erase("xo.lvl");
      }
      AdrenoA6xxGmuPower power(board.config);
      const GmuPrepareReport report = power.prepare();
      // cx.lvl is read for the CX votes and, on the RSC programming, again: the first failure is the votes'.
      CHECK(report.error == c.expected);
      if (report.error != c.expected) printf("  %08x %s: %s\n", id, c.what, gmu_prepare_error_name(report.error));
      CHECK(!power.prepared() && board.memory.regions.empty() && board.memory.violations.empty());
      // Corrected, prepare runs again on the same object.
      board.memory.fail_at = -1;
      board.db.add_rail("gfx.lvl", 0x30000, {16, 48, 64, 128, 192, 256, 320, 384, 416});
      board.db.add_rail("cx.lvl", 0x30020, {16, 48, 64, 128, 192, 256, 320, 384, 416});
      board.db.add_rail("xo.lvl", 0x30030, {0, 1});
      board.build_image();
      const GmuPrepareReport again = power.prepare();
      CHECK(again.ok());
      if (!again.ok()) printf("  %08x %s, again: %s\n", id, c.what, gmu_prepare_error_name(again.error));
    }
  }
}

void test_prepare_point_failures() {
  for (uint32_t id : {kA630, kA650}) {
    for (int variant = 0; variant < 3; ++variant) {
      FakeAdrenoA6xxGmuBoard board(id);
      if (variant == 0) board.config.supported_hw = 4;   // no point of this speed bin
      if (variant == 1) board.gmu_points.clear();
      if (variant == 2) board.gpu_points.clear();
      board.refresh_points();
      AdrenoA6xxGmuPower power(board.config);
      const GmuPrepareReport report = power.prepare();
      CHECK(report.error == (variant == 1 ? GmuPrepareError::GmuTable : GmuPrepareError::GpuTable));
      CHECK(!power.prepared() && board.memory.regions.empty() && board.db.lookups == 0);
    }
  }
}

void test_power_cycle(uint32_t id) {
  Rig r(id);
  const std::string gmu = "gmu@3d6a000";
  CHECK(r.power.power_up() && r.power.powered() && r.power.power_ups() == 1);
  if (!r.power.powered()) printf("resume %08x: %s\n", id, adreno_gmu::resume_step_name(r.power.last_resume().failed));
  CHECK(r.board.log.in_order({"power_on " + gmu + " cx", "power_on " + gmu + " gx", "clock_enable " + gmu + " gmu"}));
  // Both lines attached by name, after the masks were opened.
  CHECK(r.power.hfi_line_attached() && r.power.ao_line_attached());
  CHECK(r.board.lines.attached(FakeAdrenoA6xxGmuBoard::kHfiIrq) == 1 && r.board.lines.attached(FakeAdrenoA6xxGmuBoard::kAoIrq) == 1);
  CHECK(r.board.gmu.writes_to(r.board.g(greg::gmu::kGmuAoHostInterruptMask)).back() == adreno_gmu::kAoMask);
  CHECK(r.board.gmu.writes_to(r.board.g(greg::gmu::kGmuGmu2hostIntrMask)).back() == adreno_gmu::kHfiMask);
  // The HFI start of the chip's version carried this unit's tables.
  const auto perf = r.board.received(adreno_gmu::kHfiPerfTable);
  CHECK(perf.size() == 1 && perf[0].payload.size() >= 2 && perf[0].payload[0] == 4 && perf[0].payload[1] == 2);
  CHECK(r.board.received(adreno_gmu::kHfiBwTable).size() == 1);
  if (id == kA630) {
    // HFI v1: INIT with the debug buffer and a cold boot; DCVS through registers, not GX_BW_PERF_VOTE.
    const auto init = r.board.received(adreno_gmu::kHfiInit);
    const auto& debug = r.power.buffers().buffer(adreno_gmu::AdrenoGmuBuffers::kDebug);
    CHECK(init.size() == 1 && init[0].payload.size() == 4 && init[0].payload[1] == debug.gmu_address && init[0].payload[2] == debug.bytes &&
          init[0].payload[3] == 1);
    CHECK(r.board.received(adreno_gmu::kHfiGxBwPerfVote).empty());
    // The BOOT_SLUMBER request stays set for hw_init's step 38; gpu_initialized() records that it was cleared.
    CHECK(r.power.boot_slumber_held());
  } else {
    CHECK(r.board.received(adreno_gmu::kHfiInit).empty() && r.board.received(adreno_gmu::kHfiGxBwPerfVote).size() == 1);
    CHECK(!r.power.boot_slumber_held());
  }
  r.power.gpu_initialized();
  CHECK(!r.power.boot_slumber_held());
  // The system cache (9.6): slices active and the MMU-500 GBIF programming.
  CHECK(r.board.llcc.active[adreno_gmu::LlcSlice::Gpu] == 1);
  // A second power_up changes nothing.
  CHECK(r.power.power_up() && r.power.power_ups() == 1);

  r.power.power_down();
  CHECK(!r.power.powered() && r.power.last_slumber().ok() && r.power.suspends() == 1);
  CHECK(r.board.resources.all_off() && r.board.llcc.none_active() && r.board.lines.total_attached() == 0);
  CHECK(r.board.gmu.writes_to(r.board.g(greg::gmu::kGmuAoHostInterruptMask)).back() == 0xffffffff);
  // A power-down while down does nothing.
  r.power.power_down();
  CHECK(r.power.suspends() == 1);
  // A thousand cycles stay balanced.
  for (int i = 0; i < 1000; ++i) {
    if (!r.power.power_up()) {
      CHECK(false);
      break;
    }
    r.power.gpu_initialized();
    r.power.power_down();
    if (!r.power.last_slumber().ok()) {
      printf("  %08x cycle %d: slumber step %d\n", id, i, static_cast<int>(r.power.last_slumber().failed));
      CHECK(false);
      break;
    }
  }
  CHECK(r.board.resources.all_off() && r.board.resources.unbalanced == 0 && r.power.suspends() == 1001 && r.board.firmware.violations.empty());
  CHECK(r.board.llcc.none_active() && r.board.lines.total_attached() == 0 && r.power.faults() == 0);
  // The power-down without hw_init (gpu_initialized not called) still stops the GMU orderly (the dummy OOB handshake first). On the A630 the
  // BOOT_SLUMBER request of the firmware start is still held then (bit 22): it is released before the slumber, as hw_init's step 38 would.
  CHECK(r.power.power_up());
  CHECK(r.board.firmware.held_requests.count(22) == (id == kA630 ? 1u : 0u));
  r.power.power_down();
  CHECK(r.board.firmware.held_requests.empty() && !r.power.boot_slumber_held());
  CHECK(r.power.last_slumber().ok() && r.board.resources.all_off());
  if (!r.power.last_slumber().ok()) printf("  %08x slumber step %d\n", id, static_cast<int>(r.power.last_slumber().failed));
}

void test_power_up_failures() {
  const char* steps[][2] = {{"power_on", "cx"}, {"power_on", "gx"}, {"clock_enable", "gmu"}, {"clock_enable", "memnoc"}, {"set_bandwidth", "gfx-mem"}};
  for (uint32_t id : {kA630, kA650}) {
    for (const auto& step : steps) {
      Rig r(id);
      r.board.resources.fail(step[0], step[1], ResourceStatus::Failed);
      CHECK(!r.power.power_up() && r.power.last_failure() == GmuPowerFailure::Resume && !r.power.powered());
      CHECK(r.power.last_resume().resource == ResourceStatus::Failed);
      CHECK(r.board.resources.all_off() && r.board.resources.unbalanced == 0 && r.board.lines.total_attached() == 0);
      CHECK(r.power.power_up() && r.power.powered());
      r.power.power_down();
      CHECK(r.board.resources.all_off());
    }
    {
      // The GMU never answers the boot: the line is detached again, the RSC stopped, everything off.
      Rig r(id);
      r.board.firmware.boots = false;
      CHECK(!r.power.power_up() && r.power.last_resume().failed == adreno_gmu::ResumeStep::FirmwareStart);
      CHECK(r.board.resources.all_off() && r.board.lines.total_attached() == 0 && r.board.llcc.none_active());
      r.board.firmware.boots = true;
      CHECK(r.power.power_up());
      r.power.power_down();
    }
    {
      // HFI start fails: undone the same way.
      Rig r(id);
      r.board.firmware.hfi_starts = false;
      // HFI_CTRL_STATUS never sets: the last step of the firmware start (AdrenoGmu.md 7.4).
    CHECK(!r.power.power_up() && r.power.last_resume().failed == adreno_gmu::ResumeStep::FirmwareStart &&
          r.power.last_resume().start.failed == adreno_gmu::GmuStartStep::HfiStart);
      CHECK(r.board.resources.all_off() && r.board.lines.total_attached() == 0);
    }
  }
}

void test_faults_and_recovery() {
  for (uint32_t id : {kA630, kA650}) {
    Rig r(id);
    CHECK(r.power.power_up());
    r.power.gpu_initialized();
    CHECK(!r.power.poll_fault());
    // The watchdog bites: the `gmu` line's routine claims it and notifies; poll_fault() reports the hang once.
    r.board.gmu.poke(r.board.g(greg::gmu::kGmuAoHostInterruptStatus), adreno_gmu::kAoWdogBite);
    CHECK(r.board.lines.raise(FakeAdrenoA6xxGmuBoard::kAoIrq) && r.notified.count == 1);
    r.board.gmu.poke(r.board.g(greg::gmu::kGmuAoHostInterruptStatus), 0);
    CHECK(r.power.poll_fault() && r.power.gmu_hung() && r.power.faults() == 1);
    CHECK(!r.power.poll_fault() && r.power.faults() == 1);
    // A fence error is counted only.
    r.board.gmu.poke(r.board.g(greg::gmu::kGmuAoHostInterruptStatus), adreno_gmu::kAoFenceErr);
    CHECK(r.board.lines.raise(FakeAdrenoA6xxGmuBoard::kAoIrq) && r.power.interrupts().fence_error_count() == 1);
    r.board.gmu.poke(r.board.g(greg::gmu::kGmuAoHostInterruptStatus), 0);
    // Recovery (15.6 step 3): the hung GMU is forced off, CX collapse awaited through the domain provider (1 s).
    r.power.force_off();
    CHECK(!r.power.powered() && !r.power.gmu_hung() && r.power.last_recovery().stop.forced);
    CHECK(r.power.last_collapse() == ResourceStatus::Ok && r.board.domains.calls.size() == 1 &&
          r.board.domains.calls[0] == "gmu@3d6a000 cx 1000000");
    CHECK(r.board.resources.all_off() && r.board.lines.total_attached() == 0 && r.board.llcc.none_active());
    // Powered up again, the old fault is forgotten.
    CHECK(r.power.power_up() && !r.power.poll_fault());
    // force_off of a healthy GMU stops it orderly.
    r.power.force_off();
    CHECK(!r.power.last_recovery().stop.forced && r.board.domains.calls.size() == 2 && r.board.resources.all_off());
    // Already down (a failed hw_init powered it off): only the collapse.
    r.power.force_off();
    CHECK(r.board.domains.calls.size() == 3 && r.power.last_collapse() == ResourceStatus::Ok);
    // A collapse that does not come is reported.
    r.board.domains.answer = ResourceStatus::Timeout;
    CHECK(r.power.power_up());
    r.power.force_off();
    CHECK(r.power.last_collapse() == ResourceStatus::Timeout && r.board.resources.all_off());
  }
  {
    // Without a domain provider the collapse is not confirmed: Unsupported, never faked.
    FakeAdrenoA6xxGmuBoard board(kA650);
    board.config.platform.domains = nullptr;
    AdrenoA6xxGmuPower power(board.config);
    CHECK(power.prepare().ok());
    board.connect_hfi(power);
    CHECK(power.power_up());
    power.force_off();
    CHECK(power.last_collapse() == ResourceStatus::Unsupported && board.resources.all_off());
  }
  {
    // The platform refuses the lines: the GMU is polled. A CM3 fault (Linux's bit 23) found by poll_fault().
    Rig r(kA650, false);
    r.board.lines.refuse_attach = true;
    r.prepare();
    CHECK(r.power.power_up() && !r.power.hfi_line_attached() && !r.power.ao_line_attached());
    CHECK(!r.power.poll_fault());
    r.board.gmu.poke(r.board.g(greg::gmu::kGmuGmu2hostIntrInfo), adreno_gmu::kCm3FaultLinux);
    CHECK(r.power.poll_fault() && r.power.interrupts().cm3_fault_count() == 1 && r.notified.count == 0);
    r.board.gmu.poke(r.board.g(greg::gmu::kGmuGmu2hostIntrInfo), 0);
    // The power-down of a hung GMU takes the forced path.
    r.power.power_down();
    CHECK(r.power.last_slumber().forced && r.board.resources.all_off());
  }
  {
    // A node without the lines is polled too.
    FakeAdrenoA6xxGmuBoard board(kA650);
    board.gmu_device.interrupt_count = 0;
    AdrenoA6xxGmuPower power(board.config);
    CHECK(power.prepare().ok());
    board.connect_hfi(power);
    CHECK(power.power_up() && !power.hfi_line_attached() && board.lines.total_attached() == 0);
    power.power_down();
  }
  {
    // force_off before prepare: nothing to do, reported.
    FakeAdrenoA6xxGmuBoard board(kA650);
    AdrenoA6xxGmuPower power(board.config);
    power.force_off();
    CHECK(power.last_collapse() == ResourceStatus::Failed && board.domains.calls.empty());
  }
}

void test_frequency() {
  {
    Rig r(kA650);
    // Powered down: remembered, sent at the next power-up.
    CHECK(r.power.set_frequency(427'000'000) == adreno_gmu::DcvsStatus::Deferred && r.power.current_hz() == 427'000'000);
    CHECK(r.power.power_up());
    const auto votes = r.board.received(adreno_gmu::kHfiGxBwPerfVote);
    CHECK(votes.size() == 1 && votes[0].payload.size() >= 2 && votes[0].payload[1] == 2);
    // Up: sent at once; the same level again is Unchanged.
    CHECK(r.power.set_frequency(257'000'000) == adreno_gmu::DcvsStatus::Ok && r.board.received(adreno_gmu::kHfiGxBwPerfVote).size() == 2);
    CHECK(r.power.set_frequency(257'000'000) == adreno_gmu::DcvsStatus::Unchanged);
    // A frequency the table does not have selects the top level.
    CHECK(r.power.set_frequency(123) == adreno_gmu::DcvsStatus::Ok && r.power.current_hz() == 710'000'000);
    // The GMU stops answering: the GMU is hung, recovery follows.
    r.board.firmware.answers[adreno_gmu::kHfiGxBwPerfVote].silent = true;
    CHECK(r.power.set_frequency(427'000'000) == adreno_gmu::DcvsStatus::HfiFailed && r.power.gmu_hung() && r.power.poll_fault());
    r.power.force_off();
  }
  {
    // A630: DCVS through the DCVS OOB and DCVS_PERF_SETTING.
    Rig r(kA630);
    CHECK(r.power.power_up());
    const uint32_t before = r.board.firmware.dcvs_requests;
    CHECK(r.power.set_frequency(257'000'000) == adreno_gmu::DcvsStatus::Ok && r.board.firmware.dcvs_requests == before + 1);
    CHECK(r.board.gmu.writes_to(r.board.g(greg::gmu::kGmuDcvsPerfSetting)).back() == (adreno_gmu::kLegacyPerfSettingBase | 1));
    r.power.power_down();
    CHECK(r.board.resources.all_off());
  }
  {
    // Not prepared.
    FakeAdrenoA6xxGmuBoard board(kA650);
    AdrenoA6xxGmuPower power(board.config);
    CHECK(power.set_frequency(257'000'000) == adreno_gmu::DcvsStatus::NotReady);
  }
}

void test_names() {
  CHECK(StringView(gmu_prepare_error_name(GmuPrepareError::Rpmh)).equals("RSCC/PDC programming"));
  CHECK(StringView(gmu_prepare_error_name(static_cast<GmuPrepareError>(200))).equals("unknown"));
  CHECK(StringView(gmu_power_failure_name(GmuPowerFailure::Resume)).equals("GMU resume"));
  CHECK(StringView(gmu_power_failure_name(static_cast<GmuPowerFailure>(9))).equals("unknown"));
}

}  // namespace

int main() {
  test_prepare_tables();
  test_prepare_limits_and_acd();
  test_prepare_failures();
  test_prepare_point_failures();
  test_power_cycle(kA630);
  test_power_cycle(kA650);
  test_power_cycle(kA623);
  test_power_up_failures();
  test_faults_and_recovery();
  test_frequency();
  test_names();
  if (g_failed) {
    printf("AdrenoA6xxGmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxGmuTest: all passed\n");
  return 0;
}
