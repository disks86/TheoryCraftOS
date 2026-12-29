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

// The ACR stage of the device (docs/Hardware/Nvidia/MaxwellPascal.md 7 step 6, 8.6) on the board model (FakeNvMaxwellBoard): GM107 has
// no ACR and runs without one; GM204 and GP104 without linux-firmware's files run without PGRAPH and name the first missing file, with no
// VRAM kept and no falcon register written; with the files present the device builds the WPR image in VRAM, and since the board has no
// falcon model yet (S1 of the status file) the HS load's instance bind never reaches state 5 (8.7 step 2): the start fails as "ACR load",
// the unload is attempted (8.6 step 6) and everything is given back. A broken file fails the start before any falcon write, and memory
// running out at every allocation of the start leaves the board as it was (OutOfMemory, or, for a firmware file buffer, the file reported
// missing: IFirmwareSource cannot tell the two apart).
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;

namespace {

constexpr uint32_t kPmuBase = 0x10a000, kSec2Base = 0x087000;

bool starts(const char* text, const char* prefix) { return std::string(text).rfind(prefix, 0) == 0; }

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

// Writes into a falcon's register window [base, base + 0x1000).
size_t falcon_writes(const FakeNvMaxwellBoard& b, uint32_t base) {
  size_t n = 0;
  for (const auto& w : b.bar0.writes()) n += w.offset >= base && w.offset < base + 0x1000;
  return n;
}

void use(FakeNvMaxwellBoard& b, nvmfw::FirmwareSet& fw) { b.firmware = *fw.source; }

void test_gm107_no_acr() {
  FakeNvMaxwellBoard b(0x117, 0x1380);
  {
    NvMaxwellDevice d(config_for(b, 0x1380));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.running());
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    CHECK(d.acr_missing()[0] == '\0');
    CHECK(!d.acr_memory().wpr.valid);
    CHECK(falcon_writes(b, kPmuBase) == 0);
    d.stop();
    CHECK(d.last_acr_unload() == NvMaxwellStatus::Ok);
  }
  CHECK(b.untouched());
}

void test_no_firmware(uint16_t chipset, uint16_t device, const char* chip) {
  FakeNvMaxwellBoard b(chipset, device);
  {
    NvMaxwellDevice d(config_for(b, device));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.running());
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    // The first file 8.1 lists for the chip's ACR (the HS load's boot loader).
    const std::string missing = d.acr_missing();
    CHECK(missing.find(chip) != std::string::npos);
    CHECK(missing.find("acr/") != std::string::npos);
    CHECK(std::string(d.status()).find("without the ACR firmware") != std::string::npos);
    // prepare() only reads the GPU before it has every file: nothing was asked of VRAM, no falcon was touched.
    CHECK(!d.acr_memory().wpr.valid && !d.acr_memory().space_ready);
    CHECK(falcon_writes(b, kPmuBase) == 0);
    CHECK(falcon_writes(b, kSec2Base) == 0);
    // A start with the files missing behaves on resume the same way.
    d.stop();
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
  }
  CHECK(b.untouched());
}

// GM204: the HS load on the PMU (8.6 step 3), whose bind (8.7 step 2, GM200 through ICD 0x200 = 0x30e, 0x20c bits 14:12) never reports 5.
void test_load_fails(uint16_t chipset, uint16_t device, nvmfw::FirmwareSet& fw, uint32_t hs_base) {
  FakeNvMaxwellBoard b(chipset, device);
  use(b, fw);
  {
    NvMaxwellDevice d(config_for(b, device));
    const NvMaxwellStatus s = d.start();
    CHECK(s == NvMaxwellStatus::Timeout);
    CHECK(!d.running());
    CHECK(d.stage() == NvMaxwellStage::None);
    CHECK(starts(d.status(), "ACR load: "));
    // The HS falcon was reset and its instance bind asked for (8.7 steps 1-2) before the failure.
    CHECK(falcon_writes(b, hs_base) > 0);
    // stop() ran the unload (8.6 step 6), which fails the same way on this board, and released the ACR's memory.
    CHECK(d.last_acr_unload() != NvMaxwellStatus::Ok);
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    CHECK(!d.acr_memory().wpr.valid && d.acr_memory().hs_images == 0);
  }
  CHECK(b.untouched());
}

void test_gm204_wpr_written() {
  // The WPR image goes into VRAM through the PRAMIN window (0x001700 / 0x700000) before the HS run: the window was moved and written.
  nvmfw::FirmwareSet fw("gm204", false, false, true, false, true);
  FakeNvMaxwellBoard b(0x124, 0x13c2);
  use(b, fw);
  NvMaxwellDevice d(config_for(b, 0x13c2));
  b.bar0.clear_log();
  CHECK(d.start() == NvMaxwellStatus::Timeout);
  size_t window = 0;
  for (const auto& w : b.bar0.writes()) window += w.offset >= 0x700000 && w.offset < 0x800000;
  CHECK(window > 0);
  CHECK(!b.bar0.writes_to(0x001700).empty());
}

void test_broken_file() {
  nvmfw::FirmwareSet fw("gm204", false, false, true, false, true);
  nvmfw::File* load = fw.find("acr/ucode_load.bin");
  CHECK(load != nullptr);
  if (!load) return;
  load->bytes.resize(0x40);   // the headers point past the end
  fw.rebuild();
  FakeNvMaxwellBoard b(0x124, 0x13c2);
  use(b, fw);
  {
    NvMaxwellDevice d(config_for(b, 0x13c2));
    CHECK(d.start() == NvMaxwellStatus::BadFirmware);
    CHECK(starts(d.status(), "ACR firmware: "));
    CHECK(falcon_writes(b, kPmuBase) == 0);
    CHECK(d.last_acr_unload() == NvMaxwellStatus::Ok);   // nothing was loaded, so nothing was unloaded
  }
  CHECK(b.untouched());
}

void test_out_of_memory() {
  nvmfw::FirmwareSet fw("gp104", true, false, true, true, true);
  uint32_t runs = 0, soft = 0;
  bool reached_load = false;
  for (uint32_t n = 0; n < 2000 && !reached_load; ++n) {
    FakeNvMaxwellBoard b(0x134, 0x1b80);
    use(b, fw);
    {
      NvMaxwellDevice d(config_for(b, 0x1b80));
      b.arena.fail_after(n);
      const NvMaxwellStatus s = d.start();
      b.arena.clear_failures();
      reached_load = s == NvMaxwellStatus::Timeout;
      if (s == NvMaxwellStatus::Ok) {
        // IFirmwareSource::read() answers only true or false, so a file buffer that could not grow reads as a missing file: the device
        // then runs without the ACR, names the file and keeps nothing of it.
        CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
        CHECK(d.acr_missing()[0] != '\0');
        CHECK(!d.acr_memory().wpr.valid);
        ++soft;
      } else if (!reached_load) {
        if (s != NvMaxwellStatus::OutOfMemory) printf("  allocation %u: %s (%s)\n", n, nvmaxwell_status_name(s), d.status());
        CHECK(s == NvMaxwellStatus::OutOfMemory);
      }
    }
    if (!b.untouched()) {
      printf("  allocation %u: the board was not given back\n", n);
      CHECK(false);
    }
    ++runs;
  }
  CHECK(reached_load);
  CHECK(runs > 10);
  CHECK(soft < runs);
}

}  // namespace

int main() {
  test_gm107_no_acr();
  test_no_firmware(0x124, 0x13c2, "gm204");
  test_no_firmware(0x134, 0x1b80, "gp104");
  {
    nvmfw::FirmwareSet fw("gm204", false, false, true, false, true);
    test_load_fails(0x124, 0x13c2, fw, kPmuBase);
  }
  {
    // GP104: the HS load on SEC2 (PTOP base 0x087000), whose bind status (0x0dc) never reads 5.
    nvmfw::FirmwareSet fw("gp104", true, false, true, true, true);
    test_load_fails(0x134, 0x1b80, fw, kSec2Base);
  }
  test_gm204_wpr_written();
  test_broken_file();
  test_out_of_memory();
  return nvmaxtest::report("NvMaxwellDeviceAcrTest");
}
