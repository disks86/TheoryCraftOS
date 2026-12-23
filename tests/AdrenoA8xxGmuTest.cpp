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

// The A8xx GMU (AdrenoA8xxGmu; docs/Hardware/Qualcomm/AdrenoA8xx.md section 7 "GMU resume", section 8 "GMU firmware format and boot" and
// "HFI on A8xx", section 14 "GMU interrupts", section 15 "IFPC and slumber" and recovery) on the device board: the GMU firmware model, the
// resource control, cmd-db, the secure world and the GMU's address space.
//
// Covered: every refusal of prepare() with nothing left mapped (each GMU mapping failing in turn, a damaged image, a missing rail, no operating
// point), the resume of every chip (the boot handshake, the A8xx HFI start: the TABLE-form performance table first, CLX only on the A840 and
// X2, IFPC only on chips with the quirk, thin memory on the A850 family, CORE_FW_START then START; the secure-init request word; the slice mask
// on GEN1 and GEN2 and the refusal of an empty fuse with everything off again), slumber and its PREPARE_SLUMBER, the forced power-off of a
// hung GMU, recovery, the line gate of the fast routines, and a failed firmware start undone.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoA8xxDeviceBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::FakeAdrenoA8xxDeviceBoard;
using drivertest::FakeAdrenoGmuFirmware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The GMU on the board, without the rest of the device.
struct Rig {
  explicit Rig(Chip which) : board(drivertest::a8xx_chip(which)) {
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces;
    spaces.gpu = &board.window;
    spaces.gmu = &board.gmu_window;
    spaces.gmu_offset = FakeAdrenoA8xxDeviceBoard::kGmuOffset;
    spaces.cx_misc = &board.cx_mem;
    bound = map.bind(*gmu_chip(board.chip), adreno_gmu::PowerControl::Gmu, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
  }
  GmuPrepareReport prepare() { return gmu.prepare(board.soc(), ConstByteView(board.gmu_file.data(), board.gmu_file.size())); }
  uint32_t count(uint32_t id) const {
    uint32_t n = 0;
    for (const FakeAdrenoGmuFirmware::Message& m : board.firmware.received) n += m.id == id;
    return n;
  }
  bool feature(uint32_t f) const {
    for (const FakeAdrenoGmuFirmware::Message& m : board.firmware.received)
      if (m.id == adreno_gmu::kHfiFeatureCtrl && !m.payload.empty() && m.payload[0] == f) return true;
    return false;
  }
  std::vector<uint32_t> ids() const {
    std::vector<uint32_t> out;
    for (const FakeAdrenoGmuFirmware::Message& m : board.firmware.received) out.push_back(m.id);
    return out;
  }

  FakeAdrenoA8xxDeviceBoard board;
  adreno_gmu::AdrenoGmuRegisterMap map;
  AdrenoA8xxAperture aperture{board.window};
  AdrenoA8xxGmu gmu{board.chip, map, aperture, board.time};
  bool bound = false;
};

void test_prepare_refusals() {
  {
    Rig rig(Chip::A830);
    GmuSoc soc = rig.board.soc();
    soc.memory = nullptr;
    CHECK(rig.gmu.prepare(soc, ConstByteView(rig.board.gmu_file.data(), rig.board.gmu_file.size())).status == GmuPrepareStatus::Input);
    soc = rig.board.soc();
    soc.command_db = nullptr;
    CHECK(rig.gmu.prepare(soc, ConstByteView(rig.board.gmu_file.data(), rig.board.gmu_file.size())).status == GmuPrepareStatus::Input);
    soc = rig.board.soc();
    soc.gmu_node = nullptr;
    CHECK(rig.gmu.prepare(soc, ConstByteView(rig.board.gmu_file.data(), rig.board.gmu_file.size())).status == GmuPrepareStatus::Input);
    CHECK(!rig.gmu.prepared());
    CHECK(rig.board.gmu_memory.regions.empty());
  }
  // Each GMU mapping failing in turn: refused, nothing left mapped; then the full count succeeds.
  bool reached = false;
  for (int n = 0; n < 16 && !reached; ++n) {
    Rig rig(Chip::A830);
    rig.board.gmu_memory.fail_at = n;
    const GmuPrepareReport report = rig.prepare();
    if (report.ok()) {
      reached = true;
      CHECK(rig.gmu.prepared());
      rig.gmu.release();
      CHECK(rig.board.gmu_memory.regions.empty());
      break;
    }
    CHECK(report.status == GmuPrepareStatus::Buffers);
    CHECK(rig.board.gmu_memory.regions.empty());
    CHECK(rig.board.gmu_memory.violations.empty());
  }
  CHECK(reached);
  {
    // A damaged image: truncated inside its first block header.
    Rig rig(Chip::A830);
    const GmuPrepareReport report = rig.gmu.prepare(rig.board.soc(), ConstByteView(rig.board.gmu_file.data(), 6));
    CHECK(report.status == GmuPrepareStatus::Image);
    CHECK(rig.board.gmu_memory.regions.empty());
  }
  {
    // Every truncation and every bit flip of the image: never a crash, a refusal releases everything.
    Rig probe(Chip::A830);
    const std::vector<uint8_t> file = probe.board.gmu_file;
    for (size_t cut = 0; cut < file.size(); ++cut) {
      Rig rig(Chip::A830);
      const GmuPrepareReport report = rig.gmu.prepare(rig.board.soc(), ConstByteView(file.data(), cut));
      if (!report.ok()) CHECK(rig.board.gmu_memory.regions.empty());
    }
    for (size_t bit = 0; bit < file.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = file;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      Rig rig(Chip::A830);
      const GmuPrepareReport report = rig.gmu.prepare(rig.board.soc(), ConstByteView(flipped.data(), flipped.size()));
      if (!report.ok()) CHECK(rig.board.gmu_memory.regions.empty());
    }
  }
  {
    // No gfx.lvl in cmd-db.
    Rig rig(Chip::A830);
    rig.board.cmd_db.resources.erase("gfx.lvl");
    const GmuPrepareReport report = rig.prepare();
    CHECK(report.status == GmuPrepareStatus::Votes);
    CHECK(report.votes == adreno_gmu::VoteStatus::NoResource);
    CHECK(rig.board.gmu_memory.regions.empty());
  }
  {
    // An operating point above every gfx corner.
    Rig rig(Chip::A830);
    rig.board.gpu_points[2].level = 400;
    CHECK(rig.prepare().status == GmuPrepareStatus::Votes);
  }
  {
    // No usable operating point (the speed bin filters all of them out).
    Rig rig(Chip::A830);
    for (auto& point : rig.board.gpu_points) point.supported_hw = 0x2;
    GmuSoc soc = rig.board.soc();
    soc.supported_hw = 0x1;
    CHECK(rig.gmu.prepare(soc, ConstByteView(rig.board.gmu_file.data(), rig.board.gmu_file.size())).status == GmuPrepareStatus::FrequencyTable);
    CHECK(rig.board.gmu_memory.regions.empty());
  }
}

void test_resume_every_chip() {
  for (const ChipInfo& chip : chip_catalog()) {
    Rig rig(chip.chip);
    CHECK(rig.bound);
    rig.board.set_slice_fuse(all_slices(chip));
    const GmuPrepareReport prepared = rig.prepare();
    CHECK(prepared.ok());
    if (!prepared.ok()) {
      printf("  %s: prepare %s\n", chip.name, gmu_prepare_status_name(prepared.status));
      continue;
    }
    const GmuResumeReport report = rig.gmu.resume();
    CHECK(report.ok());
    if (!report.ok()) printf("  %s: resume step %s\n", chip.name, adreno_gmu::resume_step_name(report.gmu.failed));
    CHECK(rig.gmu.running());
    // HFI on A8xx: the performance table as TABLE type 1 first; CORE_FW_START then START last.
    const std::vector<uint32_t> ids = rig.ids();
    CHECK(!ids.empty() && ids.front() == adreno_gmu::kHfiTable);
    if (!rig.board.firmware.received.empty()) {
      const FakeAdrenoGmuFirmware::Message& first = rig.board.firmware.received.front();
      CHECK(first.payload.size() > 1 && first.payload[1] == adreno_gmu::kTableGpuPerf);
    }
    // (Then the DCVS unit's first GX_BW_PERF_VOTE of the boot level.)
    CHECK(ids.size() >= 3 && ids[ids.size() - 3] == adreno_gmu::kHfiCoreFwStart && ids[ids.size() - 2] == adreno_gmu::kHfiStart &&
          ids.back() == adreno_gmu::kHfiGxBwPerfVote);
    CHECK(rig.count(adreno_gmu::kHfiBwTable) == 1);
    // Step 4: CLX and limits only where the chip has the tables; step 5: IFPC only with the quirk; step 6: thin memory on the A850 family.
    CHECK((rig.count(adreno_gmu::kHfiClxTable) == 1) == has_clx(chip));
    CHECK(rig.feature(adreno_gmu::kFeatureClx) == has_clx(chip));
    CHECK(rig.feature(adreno_gmu::kFeatureIffPclx) == has_clx(chip));
    CHECK(rig.feature(adreno_gmu::kFeatureIfpc) == has_ifpc(chip));
    CHECK(rig.feature(adreno_gmu::kFeatureThinMemCfg) == is_a850_family(chip));
    // Section 7 step 2: ALWAYS_EN | TSENSE_EN, and CLX_EN where the chip has a CLX table.
    const std::string init = has_clx(chip) ? "init 0xd" : "init 0x9";
    bool found = false;
    for (const std::string& call : rig.board.secure.calls) found |= call == init;
    CHECK(found);
    // Every slice: the fuse says all of them.
    CHECK(rig.gmu.slice_mask() == all_slices(chip));
    CHECK(rig.board.firmware.violations.empty());
    CHECK(rig.board.gmu_memory.violations.empty());
    // Slumber: PREPARE_SLUMBER, the RSC asleep, everything off.
    const adreno_gmu::SlumberReport slumber = rig.gmu.suspend(true, false, false);
    CHECK(slumber.ok());
    if (!slumber.ok()) printf("  %s: slumber step %s\n", chip.name, adreno_gmu::slumber_step_name(slumber.failed));
    CHECK(rig.count(adreno_gmu::kHfiPrepareSlumber) == 1);
    CHECK(rig.board.firmware.rsc_sleeps == 1);
    CHECK(rig.board.resources.all_off());
    CHECK(!rig.gmu.running());
    CHECK(rig.gmu.suspends() == 1);
    CHECK(rig.aperture.cached() == AdrenoA8xxAperture::kUnknown);
    // And back: the RSC is woken first.
    CHECK(rig.gmu.resume().ok());
    CHECK(rig.board.firmware.rsc_wakes == 1);
    (void)rig.gmu.suspend(true, false, false);
    CHECK(rig.board.resources.all_off());
    rig.gmu.release();
    CHECK(rig.board.gmu_memory.regions.empty());
  }
}

void test_secure_init_once_and_without_secure_world() {
  Rig rig(Chip::A830);
  CHECK(rig.prepare().ok());
  CHECK(rig.gmu.resume().ok());
  (void)rig.gmu.suspend(true, false, false);
  CHECK(rig.gmu.resume().ok());
  uint32_t inits = 0;
  for (const std::string& call : rig.board.secure.calls) inits += call.rfind("init", 0) == 0;
  CHECK(inits == 1);   // once per boot of the system
  (void)rig.gmu.suspend(true, false, false);

  // No secure monitor: SW_FUSE_VALUE = 7 is written and ray tracing is assumed.
  Rig bare(Chip::A830);
  bare.board.with_secure = false;
  CHECK(bare.prepare().ok());
  const GmuResumeReport report = bare.gmu.resume();
  CHECK(report.ok());
  CHECK(report.gmu.secure.wrote_fuse);
  CHECK(bare.board.cx_mem.peek(uint64_t{adreno_gmu::reg::cx_misc::kCxMiscSwFuseValue} * 4) == 7);
  CHECK(report.ray_tracing);
  (void)bare.gmu.suspend(true, false, false);

  // A failed secure call aborts the resume, and nothing stays on.
  Rig failing(Chip::A830);
  failing.board.secure.init_registers = adreno_gmu::SecureStatus::Failed;
  CHECK(failing.prepare().ok());
  const GmuResumeReport refused = failing.gmu.resume();
  CHECK(!refused.ok());
  CHECK(refused.gmu.failed == adreno_gmu::ResumeStep::SecureInit);
  CHECK(failing.board.resources.all_off());
  CHECK(!failing.gmu.running());
}

void test_slices() {
  // GEN2 (A840): the fuse masked to the chip's slices.
  {
    Rig rig(Chip::A840);
    rig.board.set_slice_fuse(0x5);
    CHECK(rig.prepare().ok());
    const GmuResumeReport report = rig.gmu.resume();
    CHECK(report.ok());
    CHECK(report.slice_mask == (0x5u & all_slices(rig.board.chip)));
    CHECK(rig.aperture.slice_mask() == report.slice_mask);
    (void)rig.gmu.suspend(true, false, false);
  }
  // GEN2 with a fuse that reads nothing: refused, the GMU forced off, everything off.
  {
    Rig rig(Chip::A840);
    rig.board.set_slice_fuse(0);
    CHECK(rig.prepare().ok());
    const GmuResumeReport report = rig.gmu.resume();
    CHECK(report.gmu.ok());
    CHECK(!report.slices_valid);
    CHECK(!report.ok());
    CHECK(rig.board.resources.all_off());
    CHECK(!rig.gmu.running());
  }
  // GEN1 (A830): every slice whatever the fuse says.
  {
    Rig rig(Chip::A830);
    rig.board.set_slice_fuse(0x1);
    CHECK(rig.prepare().ok());
    CHECK(rig.gmu.resume().slice_mask == all_slices(rig.board.chip));
    (void)rig.gmu.suspend(true, false, false);
  }
}

void test_failed_boot_undone() {
  // The firmware never answers the handshake: the resume fails and everything is off.
  Rig rig(Chip::A830);
  rig.board.firmware.boots = false;
  CHECK(rig.prepare().ok());
  const GmuResumeReport report = rig.gmu.resume();
  CHECK(report.gmu.failed == adreno_gmu::ResumeStep::FirmwareStart);
  CHECK(rig.board.resources.all_off());
  CHECK(!rig.gmu.line_enabled(adreno_gmu::GmuLine::Gmu));
  CHECK(!rig.gmu.line_enabled(adreno_gmu::GmuLine::Hfi));
  // The HFI start never completes.
  Rig hfi(Chip::A830);
  hfi.board.firmware.hfi_starts = false;
  CHECK(hfi.prepare().ok());
  const GmuResumeReport hfi_report = hfi.gmu.resume();
  // (The model's HFI_CTRL_STATUS never reads 1: the firmware-start step's wait for the HFI queues fails.)
  CHECK(hfi_report.gmu.failed == adreno_gmu::ResumeStep::FirmwareStart);
  CHECK(hfi.board.resources.all_off());
  // A clock that does not switch on.
  Rig clock(Chip::A830);
  clock.board.resources.fail("clock_enable", "gmu", driver::ResourceStatus::Failed);
  CHECK(clock.prepare().ok());
  CHECK(!clock.gmu.resume().ok());
  CHECK(clock.board.resources.all_off());
}

void test_forced_off_and_recovery() {
  Rig rig(Chip::A830);
  CHECK(rig.prepare().ok());
  CHECK(rig.gmu.resume().ok());
  // A hung GMU: forced off directly, no PREPARE_SLUMBER.
  const adreno_gmu::SlumberReport forced = rig.gmu.suspend(true, false, true);
  CHECK(forced.forced);
  CHECK(forced.failed == adreno_gmu::SlumberStep::GmuHung);
  CHECK(rig.count(adreno_gmu::kHfiPrepareSlumber) == 0);
  CHECK(rig.board.resources.all_off());
  // Recovery of a running GMU: stopped, CX collapse reported Unsupported without a domain provider, then it comes back.
  CHECK(rig.gmu.resume().ok());
  rig.board.gx_forced_on = true;
  const adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport recovery = rig.gmu.recover(false);
  CHECK(recovery.sqe_halted);
  CHECK(recovery.cx_off == driver::ResourceStatus::Unsupported);
  CHECK(rig.board.resources.all_off());
  CHECK(rig.board.gpu.peek(reg::gpu::kCpSqeCntl) == 3);
  rig.board.gx_forced_on = false;
  CHECK(rig.gmu.resume().ok());
  (void)rig.gmu.suspend(true, false, false);
}

void test_line_gate() {
  Rig rig(Chip::A830);
  CHECK(rig.prepare().ok());
  // Before the resume both lines are disabled: the routines touch nothing.
  const uint64_t reads = rig.board.gmu.read_count(rig.map.gmu_byte(adreno_gmu::reg::gmu::kGmuAoHostInterruptStatus));
  CHECK(!rig.gmu.on_gmu_line());
  CHECK(!rig.gmu.on_hfi_line());
  CHECK(rig.board.gmu.read_count(rig.map.gmu_byte(adreno_gmu::reg::gmu::kGmuAoHostInterruptStatus)) == reads);
  CHECK(rig.gmu.resume().ok());
  CHECK(rig.gmu.line_enabled(adreno_gmu::GmuLine::Gmu));
  CHECK(rig.gmu.line_enabled(adreno_gmu::GmuLine::Hfi));
  // A watchdog bite on the AO line: the fault bit for the thread half.
  rig.board.gmu.poke(rig.map.gmu_byte(adreno_gmu::reg::gmu::kGmuAoHostInterruptStatus), adreno_gmu::kAoWdogBite);
  CHECK(rig.gmu.on_gmu_line());
  CHECK((rig.gmu.take_faults() & adreno_gmu::kFaultWatchdog) != 0);
  CHECK(rig.gmu.take_faults() == 0);
  // A CM3 fault on the HFI line (Linux's bit).
  rig.board.gmu.poke(rig.map.gmu_byte(adreno_gmu::reg::gmu::kGmuGmu2hostIntrInfo), adreno_gmu::kCm3FaultLinux);
  CHECK(rig.gmu.on_hfi_line());
  CHECK((rig.gmu.take_faults() & adreno_gmu::kFaultCm3) != 0);
  (void)rig.gmu.suspend(true, false, false);
  CHECK(!rig.gmu.line_enabled(adreno_gmu::GmuLine::Gmu));
  CHECK(!rig.gmu.on_gmu_line());
}

void test_frequency() {
  Rig rig(Chip::A830);
  CHECK(rig.prepare().ok());
  // Suspended: remembered only.
  CHECK(rig.gmu.set_frequency(600'000'000) == adreno_gmu::DcvsStatus::Deferred);
  CHECK(rig.gmu.resume().ok());
  const uint32_t votes = rig.count(adreno_gmu::kHfiGxBwPerfVote);
  CHECK(rig.gmu.set_frequency(900'000'000) == adreno_gmu::DcvsStatus::Ok);
  CHECK(rig.count(adreno_gmu::kHfiGxBwPerfVote) == votes + 1);
  CHECK(rig.gmu.gpu_table().count == 4);
  (void)rig.gmu.suspend(true, false, false);
}

}  // namespace

int main() {
  test_prepare_refusals();
  test_resume_every_chip();
  test_secure_init_once_and_without_secure_world();
  test_slices();
  test_failed_boot_undone();
  test_forced_off_and_recovery();
  test_line_gate();
  test_frequency();
  if (g_failed) {
    printf("AdrenoA8xxGmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxGmuTest: all passed\n");
  return 0;
}
