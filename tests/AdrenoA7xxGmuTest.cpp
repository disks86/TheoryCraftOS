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

// The GMU side of the A7xx unit (AdrenoA7xxGmu; docs/Hardware/Qualcomm/AdrenoA7xx.md sections 7.1, 7.2, 8.2, 14.4, 15.2, 15.4, 15.7, 15.9,
// 15.11) against the board model of tests/FakeAdrenoA7xxGmu.hpp: the tables built at probe and what reaches the GMU at HFI start, the ACD and
// AOSS rule, the generated and fixed bandwidth tables, the A722 refusal, the GMU image with its HFI version, the power cycle with nothing left on,
// DCVS, OOB GPU_SET, the GMU interrupt lines and the hung path, recovery, the A702 wrapper path, and a failure at every probe and resume step.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoA7xxGmu.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xxGmuBoard;
using driver::ResourceStatus;
namespace greg = hardware::adreno_gmu::reg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA730 = 0x07030001, kA722 = 0x43020100, kA740 = 0x43050a01, kA750 = 0x43051401, kA702 = 0x07000200;

// The ARC vote of section 15.4 for the board's corner list (the same list for gfx, mx and cx): primary index of the first corner at least
// `level`, secondary index of the first corner at least that corner (the same index, as the lists are equal).
uint32_t expected_arc(uint32_t level) {
  const uint16_t corners[] = {16, 48, 56, 64, 80, 96, 128, 144, 192, 224, 256, 320, 336, 384, 416};
  uint32_t index = 0;
  while (corners[index] < level) ++index;
  return uint32_t{corners[index]} << 16 | index << 8 | index;
}

// The BCM command word of section 15.4 step 5.
constexpr uint32_t cmd(bool commit, bool valid, uint32_t x, uint32_t y) {
  return (commit ? 1u << 30 : 0) | (valid ? 1u << 29 : 0) | ((x & 0x3fff) << 14) | (y & 0x3fff);
}

struct Probed {
  FakeAdrenoA7xxGmuBoard board;
  AdrenoA7xxGmu gmu{board.heap};
  GmuProbeReport report;
  explicit Probed(uint32_t chip_id, bool run = true) : board(chip_id) {
    if (run) probe();
  }
  void probe() {
    report = gmu.probe(board.input);
    if (report.ok() && !gmu.wrapper()) board.connect_hfi(gmu);
  }
};

void test_probe_tables_a740() {
  Probed p(kA740);
  CHECK(p.report.ok() && p.gmu.probed());
  // GPU table: off, then the three points of speed bin 0 (the 900 MHz point is bin 1 only), ascending; the level starts at the top.
  const adreno_gmu::FrequencyTable& gpu = p.gmu.gpu_table();
  CHECK(gpu.count == 4 && gpu.entry[0].hz == 0 && gpu.entry[1].hz == 220'000'000 && gpu.entry[3].hz == 680'000'000);
  CHECK(p.gmu.current_hz() == 680'000'000);
  CHECK(p.gmu.gmu_table().count == 3 && p.gmu.gmu_table().entry[2].hz == 500'000'000);
  // ARC votes per level (level 0 is the off level: corner 0 reaches the first corner).
  CHECK(p.gmu.gx_votes().size() == 4 && p.gmu.gx_votes()[1] == expected_arc(64) && p.gmu.gx_votes()[3] == expected_arc(192));
  CHECK(p.gmu.cx_votes().size() == 3 && p.gmu.cx_votes()[1] == expected_arc(48) && p.gmu.cx_votes()[2] == expected_arc(96));
  // Bandwidth: the A740 has BCMs and the table has four distinct levels (0 and three peaks): the generated table.
  CHECK(p.report.generated_bandwidth && p.gmu.bandwidth_levels().count == 4);
  const adreno_gmu::BandwidthTable& bw = p.gmu.bandwidth_table();
  CHECK(bw.levels == 4 && bw.ddr_commands == 3 && bw.ddr_address[0] == 0x50000 && bw.ddr_address[1] == 0x50004 && bw.ddr_address[2] == 0x50008);
  // Level 1, 2136718 kB/s: SH0 2136718 x 16 / 16 x 1000 / 1000000 = 2136, MC0 x 4 / 4 the same; SH0 and MC0 share VCD 0, so only MC0 commits;
  // ACV votes perfmode BIT(3) only from 16500000 kB/s (mainline's rule on the A740).
  CHECK(bw.ddr_data[1][0] == cmd(false, true, 2136, 2136) && bw.ddr_data[1][1] == cmd(true, true, 2136, 2136));
  CHECK(bw.ddr_data[1][2] == cmd(true, true, 0, 0) && bw.ddr_data[3][2] == cmd(true, true, 0, 8));
  CHECK(bw.ddr_data[0][0] == cmd(false, false, 0, 0) && bw.ddr_wait == 0x6);
  CHECK(bw.cnoc_commands == 1 && bw.cnoc_address[0] == 0x5000c && bw.cnoc_data[0][0] == 0x40000000 && bw.cnoc_data[1][0] == 0x60000001);
  // GMU memory and image; HFI version from the image's DTCM word.
  CHECK(p.gmu.buffers().allocated() && p.gmu.buffers().buffer(adreno_gmu::AdrenoGmuBuffers::kLog).bytes == kGmuLogBytes);
  CHECK(p.gmu.hfi_version() == FakeAdrenoA7xxGmuBoard::kHfiVersion && p.gmu.queues().ready());
  // 15.11: the RSCC was programmed (sequencer at 0x154 on the A740 family) and the PDC enabled.
  CHECK(p.board.rscc.writes_to(FakeAdrenoA7xxGmuBoard::W(0x154)).size() == 1);
  CHECK(!p.board.pdc.writes_to(FakeAdrenoA7xxGmuBoard::W(0x1140)).empty() &&
        p.board.pdc.writes_to(FakeAdrenoA7xxGmuBoard::W(0x1140)).back() == 0x80000001);
  // The GMU interrupts are masked until the boot unmasks them, and no ACD message went to the AOSS (no level has ACD).
  CHECK(p.board.gmu.writes_to(p.board.g(greg::gmu::kGmuAoHostInterruptMask)).back() == 0xffffffff);
  CHECK(p.board.aoss.messages.empty() && !p.report.acd_enabled && !p.report.acd_dropped);
  // A second probe is refused.
  CHECK(p.gmu.probe(p.board.input).error == GmuProbeError::Input);
}

void test_power_cycle_a740() {
  Probed p(kA740);
  const GmuPowerUpReport up = p.gmu.power_up();
  CHECK(up.ok() && p.gmu.powered() && up.resume.start.loaded);
  if (!up.ok()) printf("resume: %s\n", adreno_gmu::resume_step_name(up.resume.failed));
  // HFI start carried the unit's tables: PERF_TABLE with the GX votes and kHz, BW_TABLE with the generated levels, then the frequency (top).
  const auto perf = p.board.received(adreno_gmu::kHfiPerfTable);
  CHECK(perf.size() == 1 && perf[0].payload.size() >= 2 + 16 * 3 && perf[0].payload[0] == 4 && perf[0].payload[1] == 3);
  CHECK(perf.size() == 1 && perf[0].payload[2 + 3 * 3] == expected_arc(192) && perf[0].payload[2 + 3 * 3 + 2] == 680'000);
  const auto bw = p.board.received(adreno_gmu::kHfiBwTable);
  CHECK(bw.size() == 1 && bw[0].payload[0] == 4);
  const auto vote = p.board.received(adreno_gmu::kHfiGxBwPerfVote);
  CHECK(vote.size() == 1 && vote[0].payload.size() >= 3 && vote[0].payload[1] == 3);
  // No IFPC on the A740, no ACD.
  for (const auto& m : p.board.received(adreno_gmu::kHfiFeatureCtrl)) CHECK(m.payload[0] != adreno_gmu::kFeatureIfpc && m.payload[0] != adreno_gmu::kFeatureAcd);
  // The GMU votes bandwidth itself: the host vote of the boot was dropped. The LLC slices are active.
  CHECK(p.board.log.contains("set_bandwidth gpu@3d00000 gfx-mem 0 0") && p.board.llcc.active[adreno_gmu::LlcSlice::Gpu] == 1);
  CHECK(p.gmu.lines().enabled(adreno_gmu::GmuLine::Gmu) && p.gmu.lines().enabled(adreno_gmu::GmuLine::Hfi));
  CHECK(p.gmu.raytracing_fused());   // the A740 always has ray tracing
  CHECK(p.gmu.power_up().error == GmuPowerError::AlreadyOn);

  // DCVS (15.4): a new level is sent at once; the same level is not sent again.
  CHECK(p.gmu.set_frequency(220'000'000) == adreno_gmu::DcvsStatus::Ok && p.gmu.current_hz() == 220'000'000);
  CHECK(p.board.received(adreno_gmu::kHfiGxBwPerfVote).back().payload[1] == 1);
  CHECK(p.gmu.set_frequency(220'000'000) == adreno_gmu::DcvsStatus::Unchanged);

  // OOB GPU_SET (15.2): set bit 30, ack 31, clear bit 31.
  p.board.firmware.oob_log.clear();
  CHECK(p.gmu.hold_gx() == GxAccess::Held && p.board.firmware.held_requests.count(30) == 1);
  CHECK(p.board.gmu.writes_to(p.board.g(greg::gmu::kGmuGmu2hostIntrClr)).back() == 1u << 31);
  p.gmu.release_gx();
  CHECK(p.board.firmware.oob_log == std::vector<uint32_t>({30, 31}) && p.board.firmware.held_requests.empty());

  // Slumber (15.7): nothing left on, interrupts masked, lines disabled.
  const GmuPowerDownReport down = p.gmu.power_down(true, false);
  CHECK(down.was_on && down.slumber.ok() && !p.gmu.powered() && p.gmu.suspends() == 1);
  CHECK(p.board.resources.all_off() && p.board.resources.unbalanced == 0 && p.board.llcc.none_active());
  CHECK(!p.gmu.lines().enabled(adreno_gmu::GmuLine::Gmu) && !p.gmu.lines().enabled(adreno_gmu::GmuLine::Hfi));
  CHECK(p.gmu.hold_gx() == GxAccess::NotPowered);
  CHECK(!p.gmu.power_down(true, false).was_on);
  // While down a frequency change is only remembered and sent at the next boot.
  CHECK(p.gmu.set_frequency(500'000'000) == adreno_gmu::DcvsStatus::Deferred && p.gmu.current_hz() == 500'000'000);
  CHECK(p.gmu.power_up().ok());
  CHECK(p.board.received(adreno_gmu::kHfiGxBwPerfVote).back().payload[1] == 2);
  // Many cycles stay balanced.
  for (int i = 0; i < 200; ++i) {
    (void)p.gmu.power_down(true, false);
    if (!p.gmu.power_up().ok()) {
      CHECK(false);
      break;
    }
  }
  (void)p.gmu.power_down(true, false);
  CHECK(p.board.resources.all_off() && p.board.resources.unbalanced == 0 && p.board.firmware.violations.empty() && p.board.memory.violations.empty());
}

void test_a750_secure_ifpc() {
  Probed p(kA750);
  CHECK(p.report.ok());
  p.board.cx.poke(FakeAdrenoA7xxGmuBoard::W(greg::cx_misc::kCxMiscSwFuseValue), 0x5);   // FASTBLEND and RAYTRACING
  const GmuPowerUpReport up = p.gmu.power_up();
  CHECK(up.ok() && p.board.secure.calls.size() == 1 && p.gmu.raytracing_fused() && p.gmu.software_fuse() == 0x5);
  // IFPC with the 300 us hysteresis (7.2 step 7).
  bool ifpc = false;
  for (const auto& m : p.board.received(adreno_gmu::kHfiFeatureCtrl))
    ifpc |= m.payload.size() >= 3 && m.payload[0] == adreno_gmu::kFeatureIfpc && m.payload[1] == 1 && m.payload[2] == 0x1680;
  CHECK(ifpc);
  (void)p.gmu.power_down(true, false);
  CHECK(p.gmu.power_up().ok() && p.board.secure.calls.size() == 1);   // once per boot of the system
  (void)p.gmu.power_down(true, false);
  {
    // Without a secure world the fuse is written by the host (FASTBLEND | LPAC | RAYTRACING).
    Probed q(kA750, false);
    q.board.input.secure = nullptr;
    q.probe();
    CHECK(q.gmu.power_up().ok() && q.gmu.software_fuse() == 0x7 && q.gmu.raytracing_fused());
    CHECK(q.board.cx.writes_to(FakeAdrenoA7xxGmuBoard::W(greg::cx_misc::kCxMiscSwFuseValue)).back() == 0x7);
    (void)q.gmu.power_down(true, false);
  }
  {
    // A failed secure call is fatal to the boot and leaves nothing on.
    Probed q(kA750);
    q.board.secure.init_registers = adreno_gmu::SecureStatus::Failed;
    const GmuPowerUpReport failed = q.gmu.power_up();
    CHECK(failed.error == GmuPowerError::Resume && failed.resume.failed == adreno_gmu::ResumeStep::SecureInit && !q.gmu.powered());
    CHECK(q.board.resources.all_off());
  }
}

void test_acd_and_aoss() {
  {
    // A level with an ACD level: the AOSS is told and the ACD table goes to the GMU.
    Probed p(kA740, false);
    p.board.set_gpu_opps({{220'000'000, 64, 2'136'718, 0xa82d5ffd, 0}, {680'000'000, 192, 16'500'000, 0x882e5ffd, 0}});
    p.probe();
    CHECK(p.report.ok() && p.report.acd_enabled && !p.report.acd_dropped && p.board.aoss.messages.size() == 1);
    CHECK(p.board.aoss.messages.size() == 1 && p.board.aoss.messages[0] == "{class: gpu, res: acd, val: 1}");
    CHECK(p.gmu.power_up().ok() && p.board.received(adreno_gmu::kHfiAcd).size() == 1);
    (void)p.gmu.power_down(true, false);
  }
  for (int refuse = 0; refuse < 2; ++refuse) {
    // No mailbox, or the AOSS refuses: ACD stays off (the table is not sent), the rest boots.
    Probed p(kA740, false);
    p.board.set_gpu_opps({{220'000'000, 64, 2'136'718, 0xa82d5ffd, 0}, {680'000'000, 192, 16'500'000, 0x882e5ffd, 0}});
    if (refuse) p.board.aoss.accepts = false;
    else p.board.input.aoss = nullptr;
    p.probe();
    CHECK(p.report.ok() && !p.report.acd_enabled && p.report.acd_dropped);
    CHECK(p.report.acd == (refuse ? adreno_gmu::AossAcdStatus::Failed : adreno_gmu::AossAcdStatus::NoMailbox));
    CHECK(p.gmu.power_up().ok() && p.board.received(adreno_gmu::kHfiAcd).empty());
    (void)p.gmu.power_down(true, false);
  }
}

void test_fixed_tables() {
  {
    // A730 has no BCMs: the fixed 12-level table with cmd-db addresses; the host keeps voting DDR through the interconnect.
    Probed p(kA730);
    CHECK(p.report.ok() && !p.report.generated_bandwidth);
    const adreno_gmu::BandwidthTable& bw = p.gmu.bandwidth_table();
    CHECK(bw.levels == 12 && bw.ddr_wait == 7 && bw.ddr_address[0] == 0x50000 && bw.ddr_address[2] == 0x50008);
    CHECK(bw.ddr_data[1][0] == 0x600002e8 && bw.ddr_data[1][1] == 0x600003d0 && bw.ddr_data[11][1] == 0x60003fe5 && bw.ddr_data[5][2] == 0x60000008);
    CHECK(p.gmu.power_up().ok() && p.board.log.contains("set_bandwidth gpu@3d00000 gfx-mem 0 132000000"));
    CHECK(p.gmu.set_frequency(220'000'000) == adreno_gmu::DcvsStatus::Ok && p.board.log.contains("set_bandwidth gpu@3d00000 gfx-mem 0 17093744"));
    (void)p.gmu.power_down(true, false);
    CHECK(p.board.resources.all_off());
  }
  {
    // A722 has BCMs and a bandwidth level per GPU level: the generated table (its only fallback, the generic table with sdm845 addresses, is
    // refused by probe; the library's level list makes it unreachable, see the status file).
    Probed q(kA722);
    CHECK(q.report.ok() && q.report.generated_bandwidth && q.gmu.power_up().ok());
    (void)q.gmu.power_down(true, false);
  }
}

void test_hfi_version_sources() {
  {
    // The HFI version from a metadata block; 2.5 makes the channel expect the status word (the model sends it).
    Probed p(kA740, false);
    p.board.build_image(0x20050000, false);
    p.board.firmware.with_status = true;
    p.probe();
    CHECK(p.report.ok() && p.gmu.hfi_version() == 0x20050000 && p.gmu.power_up().ok());
    (void)p.gmu.power_down(true, false);
  }
  {
    // No version anywhere: 0, the Linux acknowledgement form.
    Probed p(kA740, false);
    p.board.build_image(0, false);
    p.probe();
    CHECK(p.report.ok() && p.gmu.hfi_version() == 0);
  }
  {
    // Every truncated prefix and every bit flip of the image: probe either refuses it cleanly or accepts it, never crashes, never leaks.
    FakeAdrenoA7xxGmuBoard reference(kA740);
    const std::vector<uint8_t> original = reference.image;
    for (size_t length = 0; length < original.size(); ++length) {
      Probed p(kA740, false);
      p.board.image.assign(original.begin(), original.begin() + static_cast<long>(length));
      p.board.publish();
      p.probe();
      const bool fine = p.report.ok() || p.report.error == GmuProbeError::BadFirmware || p.report.error == GmuProbeError::FirmwareMemory ||
                        (length == 0 && p.report.error == GmuProbeError::NoFirmware);
      if (!fine) printf("prefix %zu: %s\n", length, gmu_probe_error_name(p.report.error));
      CHECK(fine);
      if (!p.report.ok()) CHECK(p.board.memory.regions.empty());
    }
    for (size_t bit = 0; bit < original.size() * 8; ++bit) {
      Probed p(kA740, false);
      p.board.image = original;
      p.board.image[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      p.board.publish();
      p.probe();
      CHECK(p.report.ok() || p.report.error == GmuProbeError::BadFirmware || p.report.error == GmuProbeError::FirmwareMemory);
      if (!p.report.ok()) CHECK(p.board.memory.regions.empty());
    }
  }
}

void test_probe_failures() {
  const auto expect = [](const char* what, GmuProbeError wanted, void (*change)(FakeAdrenoA7xxGmuBoard&)) {
    Probed p(kA740, false);
    change(p.board);
    p.probe();
    if (p.report.error != wanted) printf("%s: got %s\n", what, gmu_probe_error_name(p.report.error));
    CHECK(p.report.error == wanted && !p.gmu.probed() && p.board.memory.regions.empty() && p.board.memory.violations.empty());
    // The same object probes once the input is right again.
    Probed fixed(kA740);
    CHECK(fixed.report.ok());
  };
  expect("no db", GmuProbeError::NoCommandDb, [](FakeAdrenoA7xxGmuBoard& b) { b.input.command_db = nullptr; });
  expect("no icc", GmuProbeError::NoInterconnect, [](FakeAdrenoA7xxGmuBoard& b) { b.board.has_interconnect = false; });
  expect("no memory", GmuProbeError::Input, [](FakeAdrenoA7xxGmuBoard& b) { b.input.gmu_memory = nullptr; });
  expect("no opps", GmuProbeError::GpuTable, [](FakeAdrenoA7xxGmuBoard& b) { b.set_gpu_opps({}); });
  expect("bin", GmuProbeError::GpuTable, [](FakeAdrenoA7xxGmuBoard& b) {
    b.set_gpu_opps({{900'000'000, 256, 16'500'000, 0, 2}});
  });
  expect("no gmu opps", GmuProbeError::GmuTable, [](FakeAdrenoA7xxGmuBoard& b) { b.set_gmu_opps({}); });
  expect("no gfx rail", GmuProbeError::Votes, [](FakeAdrenoA7xxGmuBoard& b) { b.db.resources.erase("gfx.lvl"); });
  expect("no cx rail", GmuProbeError::Votes, [](FakeAdrenoA7xxGmuBoard& b) { b.db.resources.erase("cx.lvl"); });
  expect("level too high", GmuProbeError::Votes, [](FakeAdrenoA7xxGmuBoard& b) {
    b.set_gpu_opps({{220'000'000, 64, 2'136'718, 0, 0}, {680'000'000, 500, 16'500'000, 0, 0}});
  });
  expect("no bcm", GmuProbeError::BandwidthTable, [](FakeAdrenoA7xxGmuBoard& b) { b.db.resources.erase("MC0"); });
  expect("no image", GmuProbeError::NoFirmware, [](FakeAdrenoA7xxGmuBoard& b) { b.remove_image(); });
  expect("empty image", GmuProbeError::NoFirmware, [](FakeAdrenoA7xxGmuBoard& b) {
    b.image.clear();
    b.publish();
  });
  // The GMU buffer mapping fails at every map call.
  for (int at = 0; at < 8; ++at) {
    Probed p(kA740, false);
    p.board.memory.fail_at = at;
    p.probe();
    CHECK(p.report.ok() || (p.report.error == GmuProbeError::Buffers && p.board.memory.regions.empty()));
  }
  // Incomplete input touches nothing.
  Probed p(kA740, false);
  p.board.input.map = nullptr;
  p.probe();
  CHECK(p.report.error == GmuProbeError::Input && p.board.log.size() == 0);
}

void test_resume_failures() {
  // Every resource step of 7.2 fails once: the boot is undone and the next one works.
  const char* steps[][2] = {{"power_on", "cx"}, {"power_on", "gx"}, {"clock_set_rate", "gmu"}, {"clock_enable", "hub"}, {"set_bandwidth", "gfx-mem"}};
  for (const auto& step : steps) {
    Probed p(kA740);
    p.board.resources.fail(step[0], step[1], ResourceStatus::Failed);
    const GmuPowerUpReport up = p.gmu.power_up();
    CHECK(up.error == GmuPowerError::Resume && !p.gmu.powered() && p.board.resources.all_off() && p.board.resources.unbalanced == 0);
    CHECK(p.gmu.power_up().ok());
    (void)p.gmu.power_down(true, false);
    CHECK(p.board.resources.all_off());
  }
  {
    // The core never reports boot done.
    Probed p(kA740);
    p.board.firmware.boots = false;
    const GmuPowerUpReport up = p.gmu.power_up();
    CHECK(up.resume.failed == adreno_gmu::ResumeStep::FirmwareStart && p.board.resources.all_off());
    CHECK(!p.gmu.lines().enabled(adreno_gmu::GmuLine::Gmu));
  }
  {
    // The GMU refuses the bandwidth table.
    Probed p(kA740);
    p.board.firmware.answers[adreno_gmu::kHfiBwTable].error = 1;
    const GmuPowerUpReport up = p.gmu.power_up();
    CHECK(up.resume.failed == adreno_gmu::ResumeStep::HfiStart && up.resume.hfi.failed_message == adreno_gmu::kHfiBwTable);
    CHECK(p.board.resources.all_off() && !p.gmu.powered());
  }
  {
    // Power-up before probe.
    FakeAdrenoA7xxGmuBoard board(kA740);
    AdrenoA7xxGmu gmu(board.heap);
    CHECK(gmu.power_up().error == GmuPowerError::NotProbed && gmu.set_frequency(1) == adreno_gmu::DcvsStatus::NotReady);
  }
}

void test_gmu_interrupts_and_recovery() {
  Probed p(kA740);
  CHECK(p.gmu.power_up().ok());
  // Nothing pending: not ours.
  CHECK(!p.gmu.on_gmu_line() && !p.gmu.on_hfi_line());
  // A GMU watchdog bite (14.4): the status is cleared, the GMU marked hung.
  p.board.gmu.poke(p.board.g(greg::gmu::kGmuAoHostInterruptStatus), 1);
  CHECK(p.gmu.on_gmu_line());
  CHECK(p.board.gmu.writes_to(p.board.g(greg::gmu::kGmuAoHostInterruptClr)).back() == 1);
  CHECK(p.gmu.take_faults() && p.gmu.gmu_hung());
  // Power down of a hung GMU goes straight to forced off (15.7 step 2) and still leaves nothing on.
  const GmuPowerDownReport down = p.gmu.power_down(true, false);
  CHECK(down.slumber.failed == adreno_gmu::SlumberStep::GmuHung && down.slumber.forced && p.board.resources.all_off());
  CHECK(!p.gmu.gmu_hung() && p.gmu.power_up().ok());
  // A CM3 fault on the hfi line, then recovery (15.9): SQE halted, forced off, CX collapse reported Unsupported without a domain provider.
  p.board.gmu.poke(p.board.g(greg::gmu::kGmuGmu2hostIntrInfo), 1u << 23);
  CHECK(p.gmu.on_hfi_line());
  p.board.gmu.poke(p.board.g(greg::gmu::kGmuGmu2hostIntrInfo), 0);
  const GmuRecoveryReport recovery = p.gmu.recover();
  CHECK(recovery.was_on && recovery.gmu_hung && recovery.gmu.stop.forced && recovery.gmu.cx_off == ResourceStatus::Unsupported);
  CHECK(p.board.resources.all_off() && !p.gmu.powered());
  CHECK(p.gmu.power_up().ok());
  // Lines disabled: the routines answer false even with a status pending.
  (void)p.gmu.power_down(true, false);
  p.board.gmu.poke(p.board.g(greg::gmu::kGmuAoHostInterruptStatus), 1);
  CHECK(!p.gmu.on_gmu_line());
  // An OOB that is never acknowledged marks the GMU hung.
  CHECK(p.gmu.power_up().ok());
  p.board.firmware.oob_answers = false;
  CHECK(p.gmu.hold_gx() == GxAccess::Timeout && p.gmu.gmu_hung());
  p.board.firmware.oob_answers = true;
  (void)p.gmu.power_down(true, false);
  CHECK(p.board.resources.all_off());
  // The GPU-interrupt guard (6.3): keep-alive set, fence open, keep-alive cleared.
  CHECK(p.gmu.power_up().ok());
  adreno_gmu::GpuInterruptGuard guard = p.gmu.begin_gpu_interrupt();
  CHECK(guard.serviced && guard.keepalive_taken);
  p.gmu.end_gpu_interrupt(guard, false);
  CHECK(p.board.gmu.writes_to(p.board.g(greg::gmu::kGmuGmuPwrColKeepaliveA6xxA7xx)).back() == 0);
  (void)p.gmu.power_down(true, false);
}

void test_wrapper_a702() {
  Probed p(kA702, false);
  p.board.input.firmware = nullptr;
  p.board.input.gmu_memory = nullptr;
  p.board.input.command_db = nullptr;
  p.board.input.llcc = nullptr;
  p.board.set_gpu_opps({{320'000'000, 0, 0, 0, 0}, {845'000'000, 0, 0, 0, 0}, {1'123'200'000, 0, 0, 0, 0}});
  p.probe();
  CHECK(p.report.ok() && p.gmu.wrapper() && p.gmu.gpu_table().count == 4 && p.gmu.current_hz() == 1'123'200'000);
  const GmuPowerUpReport up = p.gmu.power_up();
  CHECK(up.ok() && p.board.log.contains("set_operating_point gpu@3d00000 1123200000 0"));
  CHECK(p.gmu.hold_gx() == GxAccess::Held);
  p.gmu.release_gx();
  CHECK(p.gmu.set_frequency(320'000'000) == adreno_gmu::DcvsStatus::Ok && p.board.log.contains("set_operating_point gpu@3d00000 320000000 0"));
  CHECK(p.gmu.set_frequency(320'000'000) == adreno_gmu::DcvsStatus::Unchanged);
  CHECK(p.gmu.acquire_perf_counter() == adreno_gmu::OobStatus::NotAvailable && !p.gmu.on_gmu_line());
  const GmuPowerDownReport down = p.gmu.power_down(true, false);
  CHECK(down.was_on && down.wrapper.ok() && p.board.resources.all_off());
  CHECK(p.gmu.set_frequency(845'000'000) == adreno_gmu::DcvsStatus::Deferred);
  CHECK(p.gmu.power_up().ok() && p.board.log.contains("set_operating_point gpu@3d00000 845000000 0"));
  // Recovery: bus halt with GX, the reset pulse, power down.
  const GmuRecoveryReport recovery = p.gmu.recover();
  CHECK(recovery.was_on && recovery.wrapper.ok() && !p.gmu.powered() && p.board.resources.all_off());
  CHECK(!p.board.gpu.writes_to(FakeAdrenoA7xxGmuBoard::W(greg::gpu::kGbifHalt)).empty());
  // A failing clock undoes the wrapper power-up.
  p.board.resources.fail("clock_enable", "iface", ResourceStatus::Failed);
  CHECK(p.gmu.power_up().error == GmuPowerError::Wrapper && p.board.resources.all_off() && !p.gmu.powered());
}

}  // namespace

int main() {
  test_probe_tables_a740();
  test_power_cycle_a740();
  test_a750_secure_ifpc();
  test_acd_and_aoss();
  test_fixed_tables();
  test_hfi_version_sources();
  test_probe_failures();
  test_resume_failures();
  test_gmu_interrupts_and_recovery();
  test_wrapper_a702();
  if (g_failed) {
    printf("AdrenoA7xxGmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxGmuTest: all passed\n");
  return 0;
}
