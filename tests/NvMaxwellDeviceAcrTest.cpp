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
// VRAM kept and no falcon register written; with the files present the device builds the WPR image in VRAM. On a board without falcon
// models the HS load's instance bind never reaches state 5 (8.7 step 2): the start fails as "ACR load", the unload is attempted (8.6 step
// 6) and everything is given back. With the board's ACR falcons (FakeNvMaxwellAcr: the PMU, SEC2 and its RTOS, the WPR query, VRAM as the
// PRAMIN writes left it) the load succeeds inside the device: the HS image is found through the ACR instance block in VRAM and its page
// tables, the WPR image is in place in VRAM, the protected region is the one the device reported, SEC2's RTOS comes up on GP104 and its
// interrupt bit joins the stall tree; stop() runs SEC2 UNLOAD and ucode_unload (GP104 0x1d on the PMU, GM204 0 on the PMU), and a second
// start (a resume) loads again. Failures inside the device: an HS load that halts with an error, a protected region other than the one
// asked for, an unload that fails, an RTOS that halts while the device runs (service() reports it and the PGRAPH boot is refused). A
// broken file fails the start before any falcon write, and memory running out at every allocation of the start leaves the board as it
// was (OutOfMemory, or, for a firmware file buffer, the file reported missing: IFirmwareSource cannot tell the two apart).
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeNvMaxwellAcr.hpp"
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellAcr;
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

bool clean(const FakeNvMaxwellBoard& b, const FakeNvMaxwellAcr& acr) {
  bool ok = true;
  for (const std::string& v : b.bar0.violations()) {
    printf("  bar0 violation: %s\n", v.c_str());
    ok = false;
  }
  for (const std::string& v : acr.violations()) {
    printf("  acr violation: %s\n", v.c_str());
    ok = false;
  }
  return ok;
}

uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24;
}

// 8.6 steps 1-4 and 6 inside the device on the board's falcons.
void test_load_succeeds(uint16_t chipset, uint16_t device, nvmfw::FirmwareSet& fw) {
  const bool v1 = chipset >= 0x132;
  FakeNvMaxwellBoard b(chipset, device);
  FakeNvMaxwellAcr acr(b);
  b.model_gr();   // the GR topology (a GPU without GPCs is refused); without the register lists PGRAPH is skipped
  use(b, fw);
  {
    NvMaxwellDevice d(config_for(b, device));
    const NvMaxwellStatus s = d.start();
    if (s != NvMaxwellStatus::Ok) printf("  start: %s (%s)\n", nvmaxwell_status_name(s), d.status());
    CHECK(s == NvMaxwellStatus::Ok);
    CHECK(d.running());
    CHECK(d.acr_state() == NvMaxwellAcrState::Loaded);
    CHECK(d.acr_missing()[0] == '\0');
    CHECK_EQ(acr.loads, 1u);
    CHECK_EQ(acr.unloads, 0u);
    // H1: the falcon was bound to the device's ACR instance block in VRAM, and the HS image's data was found through its space.
    CHECK(d.acr_memory().instance.valid);
    CHECK_EQ(acr.instance, d.acr_memory().instance.address);
    CHECK(d.acr_memory().space_ready);
    CHECK_EQ(d.acr_memory().hs_images, 2u);
    // H2: the region the device gave the HS ACR is the region the HS ACR protected, inside the device's WPR area in VRAM.
    const NvMaxwellAcrReport& r = d.acr_report();
    CHECK_EQ(acr.wpr_start, r.wpr_start);
    CHECK_EQ(acr.wpr_end, r.wpr_end);
    CHECK(d.acr_memory().wpr.valid);
    CHECK(r.wpr_start >= d.acr_memory().wpr.address);
    CHECK(r.wpr_end <= d.acr_memory().wpr.address + d.acr_memory().wpr.bytes);
    if (v1) {
      CHECK_EQ(acr.shadow, r.shadow_start);
      CHECK_EQ(r.shadow_start, d.acr_memory().wpr.address);   // 8.5: the shadow half below the WPR
    }
    // The WPR image written through PRAMIN is in VRAM where the HS ACR reads it: the header list ends within its 11 entries, the first
    // header is SEC2's on GP104 (not lazy, 8.4) and FECS's on GM204; the blob's bytes match what the device built.
    CHECK(acr.image_in_place);
    CHECK_EQ(acr.first_falcon, v1 ? nvmfw::kLsfSec2 : nvmfw::kLsfFecs);
    const std::vector<uint8_t> image = acr.vram(v1 ? r.shadow_start : r.wpr_start, r.blob_bytes);
    const uint32_t stride = v1 ? 24 : 20;
    uint32_t headers = 0;
    while (headers < 11 && le32(image, stride * headers) != 0xffffffffu) ++headers;
    CHECK_EQ(headers, v1 ? 3u : 2u);   // GP104: SEC2, FECS, GPCCS; GM204: FECS, GPCCS
    // 8.8: SEC2's RTOS runs on GP104 and its PTOP interrupt bit (15) is allowed with the others.
    if (v1) {
      CHECK_EQ(acr.rtos_starts, 1u);
      CHECK(acr.sec2->starts() == 2);   // the HS load, then the RTOS
      bool allowed = false;   // Pascal's EN_SET (0x000160, 5.1)
      for (uint64_t v : b.bar0.writes_to(0x000160)) allowed |= (v & 0x8000u) != 0;
      CHECK(allowed);
    } else {
      CHECK(acr.pmu->starts() == 1);
    }
    // Without the register lists of 8.1 (GP104) or a VBIOS image (GM204) the GR stage is skipped for a reason other than the ACR.
    CHECK(std::string(d.gr_missing()).find("no ACR") == std::string::npos);
    CHECK(d.gr_missing()[0] != '\0');

    // 8.6 step 6: stop() unloads (GP104: SEC2 UNLOAD, then unload_bl + ucode_unload on the PMU expecting 0x1d; GM204: ucode_unload on
    // the PMU expecting 0).
    d.stop();
    CHECK(d.last_acr_unload() == NvMaxwellStatus::Ok);
    CHECK_EQ(acr.unloads, 1u);
    CHECK_EQ(acr.unload_commands, v1 ? 1u : 0u);
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    CHECK(!d.acr_memory().wpr.valid && d.acr_memory().hs_images == 0);

    // A resume: prepared and loaded again from the files (VRAM did not survive).
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.acr_state() == NvMaxwellAcrState::Loaded);
    CHECK_EQ(acr.loads, 2u);
    CHECK(acr.image_in_place);
    CHECK_EQ(acr.wpr_start, d.acr_report().wpr_start);
    if (v1) CHECK_EQ(acr.rtos_starts, 2u);
    d.stop();
    CHECK(d.last_acr_unload() == NvMaxwellStatus::Ok);
    CHECK_EQ(acr.unloads, 2u);
  }
  CHECK(clean(b, acr));
  CHECK(b.untouched());
}

// The HS load halts with an error (H2), or protects a region other than the one asked for (8.6 step 3, the WPR check): the start fails as
// "ACR load", the unload is still run, nothing is kept.
void test_load_refused(uint16_t chipset, uint16_t device, nvmfw::FirmwareSet& fw, bool skewed) {
  FakeNvMaxwellBoard b(chipset, device);
  FakeNvMaxwellAcr acr(b);
  if (skewed) acr.skew = 0x20000;   // the register reports 64 KiB units (8.5)
  else acr.load_mailbox = 0x0b;
  use(b, fw);
  {
    NvMaxwellDevice d(config_for(b, device));
    const NvMaxwellStatus s = d.start();
    if (s == NvMaxwellStatus::Ok || !starts(d.status(), "ACR load: "))
      printf("  %x %s: %s (%s), loads %u\n", chipset, skewed ? "skewed" : "mailbox", nvmaxwell_status_name(s), d.status(), acr.loads);
    CHECK(s != NvMaxwellStatus::Ok);
    CHECK(!d.running());
    CHECK(starts(d.status(), "ACR load: "));
    CHECK_EQ(acr.loads, 1u);
    CHECK_EQ(acr.unloads, 1u);   // stop() ran ucode_unload after the failed load
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    CHECK(!d.acr_memory().wpr.valid && d.acr_memory().hs_images == 0);
  }
  CHECK(clean(b, acr));
  CHECK(b.untouched());
}

// ucode_unload halts with a value other than the chip's success value: stop() reports it, the memory is still given back.
void test_unload_fails(uint16_t chipset, uint16_t device, nvmfw::FirmwareSet& fw) {
  FakeNvMaxwellBoard b(chipset, device);
  FakeNvMaxwellAcr acr(b);
  acr.unload_mailbox = 0x77;
  b.model_gr();
  use(b, fw);
  {
    NvMaxwellDevice d(config_for(b, device));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    d.stop();
    CHECK(d.last_acr_unload() != NvMaxwellStatus::Ok);
    CHECK_EQ(acr.unloads, 1u);
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    CHECK(!d.acr_memory().wpr.valid);
  }
  CHECK(clean(b, acr));
  CHECK(b.untouched());
}

// GP104: SEC2's RTOS halts while the device runs. The interrupt (SEC2's PTOP bit in PMC_INTR, the falcon's halt in IRQSTAT) is serviced:
// the ACR turns Failed, the bit is blocked so it cannot storm, and stop() still unloads through the PMU.
void test_rtos_halts() {
  nvmfw::FirmwareSet fw("gp104", true, false, true, true, true);
  FakeNvMaxwellBoard b(0x134, 0x1b80);
  FakeNvMaxwellAcr acr(b);
  b.model_gr();
  use(b, fw);
  {
    NvMaxwellDevice d(config_for(b, 0x1b80));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    CHECK(d.acr_state() == NvMaxwellAcrState::Loaded);
    acr.sec2->halt(0x55);
    b.pend(0x8000);
    (void)d.service();
    CHECK(d.acr_state() == NvMaxwellAcrState::Failed);
    CHECK_EQ(d.counters().rtos_events, 1u);
    CHECK_EQ(d.counters().rtos_errors, 1u);
    // The bit is blocked (EN_CLEAR, 0x000180): a second pass does not reach the ACR again.
    bool blocked = false;
    for (uint64_t v : b.bar0.writes_to(0x000180)) blocked |= (v & 0x8000u) != 0;
    CHECK(blocked);
    (void)d.service();
    CHECK_EQ(d.counters().rtos_events, 1u);
    d.stop();
    CHECK(d.acr_state() == NvMaxwellAcrState::Idle);
    CHECK(!d.acr_memory().wpr.valid);
  }
  CHECK(b.untouched());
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
  {
    nvmfw::FirmwareSet fw("gm204", false, false, true, false, true);
    test_load_succeeds(0x124, 0x13c2, fw);
    test_load_refused(0x124, 0x13c2, fw, false);
    test_load_refused(0x124, 0x13c2, fw, true);
    test_unload_fails(0x124, 0x13c2, fw);
  }
  {
    nvmfw::FirmwareSet fw("gp104", true, false, true, true, true);
    test_load_succeeds(0x134, 0x1b80, fw);
    test_load_refused(0x134, 0x1b80, fw, false);
    test_load_refused(0x134, 0x1b80, fw, true);
    test_unload_fails(0x134, 0x1b80, fw);
  }
  test_rtos_halts();
  test_broken_file();
  test_out_of_memory();
  return nvmaxtest::report("NvMaxwellDeviceAcrTest");
}
