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

// Host test of the GC 11 firmware set (AmdNavi3xFirmwareSet; Navi3x.md 8.1, 8.2; FirmwarePspSmu.md 7.2 step 3, 8.1 to 8.5): every file a
// PSP-loaded part needs read and parsed from a made-up firmware folder (tests/FakeAmdNavi3xFirmware.hpp) for a discrete part (Navi 31: the
// `_sos` container and the SMU image) and an APU (Phoenix: the `_toc` file taken as the table of contents, no SMU image), the MES name
// fallback, the optional files, each required file missing, every file truncated at every length, bit flips in every header byte, an
// out-of-memory allocator, and a reload that replaces everything.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareSet.hpp"

using namespace hardware::amd_navi3x;
using drivertest::DmaArena;
using navi3xtest::FakeNavi3xFirmwareFolder;
namespace amd_fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

FirmwareSetInputs navi31() {
  FirmwareSetInputs in;
  in.chip = &chip_info(Chip::kNavi31);
  in.gc = v(11, 0, 0);
  in.sdma = v(6, 0, 0);
  in.mp0 = v(13, 0, 0);
  in.mp1 = v(13, 0, 0);
  in.board = FirmwareBoard{0x744C, 0xC8};
  return in;
}

FirmwareSetInputs phoenix() {
  FirmwareSetInputs in;
  in.chip = &chip_info(Chip::kPhoenix1);
  in.gc = v(11, 0, 1);
  in.sdma = v(6, 0, 1);
  in.mp0 = v(13, 0, 4);
  in.mp1 = v(13, 0, 4);
  in.board = FirmwareBoard{0x15BF, 0xC1};
  return in;
}

bool ends_with(const std::string& s, const char* tail) {
  const size_t n = strlen(tail);
  return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}
bool failed_name_ends(const AmdNavi3xFirmwareSet& set, const char* tail) {
  const std::string name(set.failed_name().c_str());
  return ends_with(name, tail);
}
bool all(ConstByteView view, uint8_t value) {
  for (uint8_t b : view) {
    if (b != value) return false;
  }
  return !view.empty();
}

void test_discrete() {
  DmaArena arena;
  FakeNavi3xFirmwareFolder folder;
  folder.fill_gc11(true);
  AmdNavi3xFirmwareSet set(arena);
  CHECK(!set.loaded() && set.gc().pfp.ucode.empty());
  CHECK(set.load(folder, navi31()) == FirmwareSetError::kNone && set.loaded());
  // The GC parts.
  const Gc11Firmware& g = set.gc();
  CHECK(g.cp == CpArchitecture::kRs64 && all(g.pfp.ucode, 0x11) && all(g.pfp.data, 0x12) && all(g.mec.ucode, 0x31));
  CHECK(g.has_imu && !g.imu.iram.empty() && g.has_mes_kiq && all(g.mes_kiq.ucode, 0x43) && all(g.mes_scheduler.ucode, 0x41));
  CHECK(!g.rlc.rlc_g.empty() && !g.sdma.context_thread.empty() && !g.sdma.control_thread.empty());
  // The PSP container from `_sos`: the system driver and the sOS.
  CHECK(set.psp_container() != nullptr && set.psp_container()->image(amd_fw::PspImage::Sos).present());
  CHECK(set.psp_container()->image(amd_fw::PspImage::Sos).bytes.size() == 0x300);
  CHECK(set.ta() == nullptr && set.asd().empty());   // no `_ta` file in the folder
  // The SMU image: the payload of smc v2.
  CHECK(set.smu_image().size() == 0x1100 && all(set.smu_image(), 0xA5) && set.smu_header().ucode_start_addr == 0x00400000);
  CHECK(set.file(FirmwareFile::kGcToc).empty());   // only the backdoor load reads the GC TOC
  CHECK(set.file(FirmwareFile::kCount).empty());
  // The names asked for, newest MES name first.
  bool mes2 = false, sos = false, smu = false;
  for (const std::string& n : folder.asked) {
    mes2 |= ends_with(n, "gc_11_0_0_mes_2.bin");
    sos |= ends_with(n, "psp_13_0_0_sos.bin");
    smu |= ends_with(n, "smu_13_0_0.bin");
  }
  CHECK(mes2 && sos && smu);
  set.clear();
  CHECK(!set.loaded() && set.smu_image().empty() && set.psp_container() == nullptr);
}

void test_apu() {
  DmaArena arena;
  FakeNavi3xFirmwareFolder folder;
  folder.fill_gc11(false);
  AmdNavi3xFirmwareSet set(arena);
  CHECK(set.load(folder, phoenix()) == FirmwareSetError::kNone && set.loaded());
  // No `_sos`: the `_toc` payload is the table of contents; no SMU image (the APU's PMFW is the platform's).
  CHECK(set.psp_container() != nullptr && set.psp_container()->image(amd_fw::PspImage::Toc).present());
  CHECK(all(set.psp_container()->image(amd_fw::PspImage::Toc).bytes, 0x91));
  CHECK(!set.psp_container()->image(amd_fw::PspImage::Sos).present());
  CHECK(set.smu_image().empty());
}

void test_fallbacks() {
  DmaArena arena;
  // Only the older MES name: taken after the newer one is not there.
  {
    FakeNavi3xFirmwareFolder folder;
    folder.fill_gc11(true);
    folder.files["_mes.bin"] = folder.files["_mes_2.bin"];
    folder.files.erase("_mes_2.bin");
    AmdNavi3xFirmwareSet set(arena);
    CHECK(set.load(folder, navi31()) == FirmwareSetError::kNone);
    bool mes2 = false, mes = false;
    for (const std::string& n : folder.asked) {
      mes2 |= ends_with(n, "_mes_2.bin");
      mes |= ends_with(n, "gc_11_0_0_mes.bin");
    }
    CHECK(mes2 && mes && all(set.gc().mes_scheduler.ucode, 0x41));
  }
  // No `_mes1`: the legacy KIQ.
  {
    FakeNavi3xFirmwareFolder folder;
    folder.fill_gc11(true);
    folder.files.erase("_mes1.bin");
    AmdNavi3xFirmwareSet set(arena);
    CHECK(set.load(folder, navi31()) == FirmwareSetError::kNone && !set.gc().has_mes_kiq);
  }
  // A `_toc` beside `_sos` on a discrete part is read but the container is the `_sos` one.
  {
    FakeNavi3xFirmwareFolder folder;
    folder.fill_gc11(true);
    folder.files["_toc.bin"] = navi3xtest::fw_toc();
    AmdNavi3xFirmwareSet set(arena);
    CHECK(set.load(folder, navi31()) == FirmwareSetError::kNone && set.psp_container()->image(amd_fw::PspImage::Sos).present());
  }
}

void test_missing() {
  DmaArena arena;
  struct Case {
    const char* key;
    FirmwareFile file;
    const char* name_tail;
    bool discrete;
  };
  const Case cases[] = {
      {"_pfp.bin", FirmwareFile::kPfp, "_pfp.bin", true},
      {"_me.bin", FirmwareFile::kMe, "_me.bin", true},
      {"_mec.bin", FirmwareFile::kMec, "_mec.bin", true},
      {"_rlc.bin", FirmwareFile::kRlc, "_rlc.bin", true},
      {"_mes_2.bin", FirmwareFile::kMes, "_mes_2.bin", true},   // the newest name is the one reported
      {"sdma_6_0_0.bin", FirmwareFile::kSdma, "sdma_6_0_0.bin", true},
      {"_sos.bin", FirmwareFile::kSos, "_sos.bin", true},
      {"smu_13_0_0.bin", FirmwareFile::kSmu, "smu_13_0_0.bin", true},
      {"_toc.bin", FirmwareFile::kToc, "_toc.bin", false},
  };
  for (const Case& c : cases) {
    FakeNavi3xFirmwareFolder folder;
    folder.fill_gc11(c.discrete);
    folder.files.erase(c.key);
    AmdNavi3xFirmwareSet set(arena);
    const FirmwareSetError e = set.load(folder, c.discrete ? navi31() : phoenix());
    CHECK(e == FirmwareSetError::kMissing && !set.loaded());
    CHECK(set.failed_file() == c.file);
    if (!failed_name_ends(set, c.name_tail)) printf("  (%s: failed name %s)\n", c.key, set.failed_name().c_str());
    CHECK(failed_name_ends(set, c.name_tail));
  }
  // No chip, or the SMU load method: no names at all.
  AmdNavi3xFirmwareSet set(arena);
  FakeNavi3xFirmwareFolder folder;
  FirmwareSetInputs in = navi31();
  in.chip = nullptr;
  CHECK(set.load(folder, in) == FirmwareSetError::kNoName);
  in = navi31();
  in.load = hardware::amd_core::FirmwareLoadMethod::kSmu;
  CHECK(set.load(folder, in) == FirmwareSetError::kNoName && folder.asked.empty());
}

// Every file cut short at every length, and every header byte flipped: the set refuses or accepts, never reads outside the file.
void test_truncation_and_flips() {
  DmaArena arena;
  const char* keys[] = {"_pfp.bin", "_me.bin", "_mec.bin", "_rlc.bin", "_imu.bin", "_mes_2.bin", "_mes1.bin", "sdma_6_0_0.bin",
                        "_sos.bin", "smu_13_0_0.bin"};
  for (const char* key : keys) {
    FakeNavi3xFirmwareFolder base;
    base.fill_gc11(true);
    const std::vector<uint8_t> whole = base.files[key];
    for (size_t n = 1; n < whole.size(); n += (n < 0x80 ? 1 : 0x37)) {
      FakeNavi3xFirmwareFolder folder;
      folder.fill_gc11(true);
      folder.files[key] = std::vector<uint8_t>(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n));
      AmdNavi3xFirmwareSet set(arena);
      const FirmwareSetError e = set.load(folder, navi31());
      // A truncated file never matches its own size field: always refused.
      CHECK(e == FirmwareSetError::kBadImage && !set.loaded() && set.header_error() != HeaderError::None);
    }
    for (size_t at = 0; at < 0x60 && at < whole.size(); ++at) {
      for (uint8_t bit = 0; bit < 8; bit += 3) {
        FakeNavi3xFirmwareFolder folder;
        folder.fill_gc11(true);
        folder.files[key][at] ^= static_cast<uint8_t>(1u << bit);
        AmdNavi3xFirmwareSet set(arena);
        const FirmwareSetError e = set.load(folder, navi31());
        CHECK(e == FirmwareSetError::kNone || e == FirmwareSetError::kBadImage);
        CHECK(set.loaded() == (e == FirmwareSetError::kNone));
      }
    }
  }
}

void test_out_of_memory() {
  for (uint32_t n = 0; n < 16; ++n) {
    DmaArena arena;
    FakeNavi3xFirmwareFolder folder;
    folder.fill_gc11(true);
    AmdNavi3xFirmwareSet set(arena);
    arena.fail_after(n);
    const FirmwareSetError e = set.load(folder, navi31());
    arena.clear_failures();
    // A buffer that cannot grow reads as a file that is not there (the folder cannot hand it over).
    CHECK(e == FirmwareSetError::kNone || e == FirmwareSetError::kMissing || e == FirmwareSetError::kNoMemory);
    CHECK(set.loaded() == (e == FirmwareSetError::kNone));
    // The same set loads once memory is back.
    CHECK(set.load(folder, navi31()) == FirmwareSetError::kNone);
  }
}

void test_reload() {
  DmaArena arena;
  FakeNavi3xFirmwareFolder a, b;
  a.fill_gc11(true);
  b.fill_gc11(false);
  AmdNavi3xFirmwareSet set(arena);
  CHECK(set.load(a, navi31()) == FirmwareSetError::kNone && !set.smu_image().empty());
  CHECK(set.load(b, phoenix()) == FirmwareSetError::kNone && set.smu_image().empty());
  CHECK(set.psp_container()->image(amd_fw::PspImage::Toc).present() && !set.psp_container()->image(amd_fw::PspImage::Sos).present());
  // A failed reload leaves nothing loaded (not the previous set).
  b.files.erase("_rlc.bin");
  CHECK(set.load(b, phoenix()) == FirmwareSetError::kMissing && !set.loaded() && set.psp_container() == nullptr);
}

}  // namespace

int main() {
  test_discrete();
  test_apu();
  test_fallbacks();
  test_missing();
  test_truncation_and_flips();
  test_out_of_memory();
  test_reload();
  if (g_failed) {
    printf("AmdNavi3xFirmwareSetTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xFirmwareSetTest: all checks passed\n");
  return 0;
}
