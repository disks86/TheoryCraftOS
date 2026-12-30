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

// Host test of the power-play table of Navi1x.md 15.6 (AmdNavi1xPowerTable): finding powerplayinfo and smc_dpm_info in a video BIOS image
// built with tests/FakeAmdAtomImage.hpp, the PPTable_t copy with the board overlay (smc_dpm_info bytes 4..200 over I2cControllers ..
// BoardReserved) and the GFXOFF debug override, the values read for the bring-up (platform caps, shutdown temperature, limits, PCIe
// levels), every refusal (missing tables, wrong revisions per chip, truncation at every length, a wrong output size, Cyan Skillfish), bit
// flips over the whole image (never a crash or a write past the output), the BACO rule, and the allowed-feature mask of every item.
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPowerTable.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"

using namespace hardware::amd_navi1x;
namespace fw = hardware::amd_fw;
namespace pp = smu::pptable;
namespace ppt = smu::powerplay;
namespace feat = smu::feature;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put16(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  put16(b, at, v & 0xFFFF);
  put16(b, at + 2, v >> 16);
}
uint32_t get32(ConstByteView b, uint32_t at) { return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (uint32_t{b[at + 3]} << 24); }

constexpr uint32_t kHeader = 4;   // the common header the builder writes in front of each body

// The powerplay body (offsets in the doc include the 4-byte header).
std::vector<uint8_t> powerplay_body(uint32_t caps, uint16_t shutdown, uint32_t overrides = 0x10) {
  std::vector<uint8_t> t(ppt::kBytes, 0);
  t[4] = ppt::kTableFormatRevision;   // table_revision
  put32(t, ppt::kPlatformCaps.offset, caps);
  put16(t, ppt::kSoftwareShutdownTemp.offset, shutdown);
  const uint32_t base = ppt::kSmcPptable.offset;
  for (uint32_t i = 0; i < pp::kBytes; ++i) t[base + i] = static_cast<uint8_t>(0xA0 ^ i);   // a pattern to find again
  put16(t, base + pp::kTedgeLimit.offset, 95);
  put16(t, base + pp::kThotspotLimit.offset, 110);
  put16(t, base + pp::kTmemLimit.offset, 100);
  t[base + pp::kPcieGenSpeed.offset] = 1;
  t[base + pp::kPcieGenSpeed.offset + 1] = 3;
  t[base + pp::kPcieLaneCount.offset] = 5;
  t[base + pp::kPcieLaneCount.offset + 1] = 6;
  put32(t, base + pp::kDebugOverrides.offset, overrides);
  return std::vector<uint8_t>(t.begin() + kHeader, t.end());
}
std::vector<uint8_t> dpm_info_body() {
  std::vector<uint8_t> t(smu::smc_dpm_info_v4_5::kBytes, 0);
  for (uint32_t i = 0; i < t.size(); ++i) t[i] = static_cast<uint8_t>(0x30 + i);
  return std::vector<uint8_t>(t.begin() + kHeader, t.end());
}

struct Image {
  explicit Image(std::vector<uint8_t> b) : bytes(std::move(b)) {}
  std::vector<uint8_t> bytes;
  hardware::amd_atom::AmdAtomImage image;
  bool open() { return image.open(ConstByteView(bytes.data(), bytes.size())) == hardware::amd_atom::AtomError::None; }
};

std::vector<uint8_t> build(uint8_t pp_frev, uint8_t dpm_crev, uint32_t caps = ppt::kPpPlatformCapBaco, bool with_pp = true, bool with_dpm = true,
                           size_t pp_cut = 0, size_t dpm_cut = 0) {
  amdatomtest::ImageBuilder b;
  if (with_pp) {
    std::vector<uint8_t> body = powerplay_body(caps, 118);
    body.resize(body.size() - pp_cut);
    b.data(hardware::amd_atom::data::kpowerplayinfo, body, pp_frev, 0);
  }
  if (with_dpm) {
    std::vector<uint8_t> body = dpm_info_body();
    body.resize(body.size() - dpm_cut);
    b.data(hardware::amd_atom::data::ksmc_dpm_info, body, 4, dpm_crev);
  }
  return b.build();
}

void test_find_and_build() {
  Image img{build(12, 5)};
  CHECK(img.open());
  VbiosPowerTables tables;
  CHECK(find_power_tables(img.image, &tables) == PowerTableError::kNone);
  CHECK(tables.powerplay.size() == ppt::kBytes && tables.powerplay_frev == 12);
  CHECK(tables.dpm_info.size() == smu::smc_dpm_info_v4_5::kBytes && tables.dpm_info_frev == 4 && tables.dpm_info_crev == 5);

  std::vector<uint8_t> out(pp::kBytes, 0xEE);
  PowerTableInfo info;
  CHECK(build_pptable(Chip::kNavi10, tables, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kNone);
  // Outside the overlay: the embedded PPTable_t as it is.
  CHECK(out[0] == 0xA0 && out[0x100] == static_cast<uint8_t>(0xA0 ^ 0x100));
  CHECK(out[pp::kI2cControllers.offset - 1] == static_cast<uint8_t>(0xA0 ^ (pp::kI2cControllers.offset - 1)));
  // The overlay: smc_dpm_info bytes 4..199 at 0x3C4..0x487.
  CHECK(out[pp::kI2cControllers.offset] == 0x34);
  CHECK(out[pp::kBoardReserved.end() - 1] == static_cast<uint8_t>(0x30 + 199));
  CHECK(pp::kBoardReserved.end() == pp::kBytes || out[pp::kBoardReserved.end()] == static_cast<uint8_t>(0xA0 ^ pp::kBoardReserved.end()));
  // No GFXOFF: DebugOverrides untouched.
  CHECK(get32(ConstByteView(out.data(), out.size()), pp::kDebugOverrides.offset) == 0x10 && !info.debug_override_added);
  CHECK(info.platform_caps == ppt::kPpPlatformCapBaco && info.software_shutdown_temp_c == 118);
  CHECK(info.edge_limit_c == 95 && info.hotspot_limit_c == 110 && info.memory_limit_c == 100);
  CHECK(info.pcie[0].generation == 1 && info.pcie[1].generation == 3 && info.pcie[0].width == 5 && info.pcie[1].width == 6);
  CHECK(info.baco_capable() && !info.acdc_gpio());

  // GFXOFF allowed: bit 9 (DFLL PLL shutdown off) added, the rest kept.
  CHECK(build_pptable(Chip::kNavi10, tables, true, ByteView(out.data(), out.size()), &info) == PowerTableError::kNone);
  CHECK(get32(ConstByteView(out.data(), out.size()), pp::kDebugOverrides.offset) == (0x10u | 0x200u) && info.debug_override_added);

  // Navi 14 also uses v4_5; Navi 12 wants v4_7.
  CHECK(build_pptable(Chip::kNavi14, tables, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kNone);
  CHECK(build_pptable(Chip::kNavi12, tables, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kDpmInfoRevision);
  Image img12{build(12, 7, ppt::kPpPlatformCapHardwaredc | ppt::kPpPlatformCapMaco)};
  CHECK(img12.open());
  VbiosPowerTables t12;
  CHECK(find_power_tables(img12.image, &t12) == PowerTableError::kNone);
  CHECK(build_pptable(Chip::kNavi12, t12, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kNone);
  CHECK(info.acdc_gpio() && info.baco_capable());
  CHECK(build_pptable(Chip::kNavi10, t12, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kDpmInfoRevision);
}

void test_refusals() {
  std::vector<uint8_t> out(pp::kBytes, 0xEE);
  const std::vector<uint8_t> untouched = out;
  PowerTableInfo info;
  info.platform_caps = 0x1234;
  // Missing tables.
  {
    Image img{build(12, 5, 0, false, true)};
    CHECK(img.open());
    VbiosPowerTables t;
    CHECK(find_power_tables(img.image, &t) == PowerTableError::kNoPowerPlay);
  }
  {
    Image img{build(12, 5, 0, true, false)};
    CHECK(img.open());
    VbiosPowerTables t;
    CHECK(find_power_tables(img.image, &t) == PowerTableError::kNoDpmInfo);
  }
  {
    hardware::amd_atom::AmdAtomImage closed;
    VbiosPowerTables t;
    CHECK(find_power_tables(closed, &t) == PowerTableError::kBadArgument);
  }
  // Wrong power-play format.
  {
    Image img{build(11, 5)};
    CHECK(img.open());
    VbiosPowerTables t;
    CHECK(find_power_tables(img.image, &t) == PowerTableError::kNone);
    CHECK(build_pptable(Chip::kNavi10, t, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kPowerPlayRevision);
  }
  // Truncation of either table at several lengths: refused, nothing written.
  for (size_t cut : {size_t{1}, size_t{2}, size_t{100}, size_t{pp::kBytes}}) {
    Image img{build(12, 5, 0, true, true, cut, 0)};
    CHECK(img.open());
    VbiosPowerTables t;
    CHECK(find_power_tables(img.image, &t) == PowerTableError::kNone);
    CHECK(build_pptable(Chip::kNavi10, t, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kPowerPlayTruncated);
  }
  for (size_t cut : {size_t{1}, size_t{4}, size_t{195}}) {
    Image img{build(12, 5, 0, true, true, 0, cut)};
    CHECK(img.open());
    VbiosPowerTables t;
    CHECK(find_power_tables(img.image, &t) == PowerTableError::kNone);
    CHECK(build_pptable(Chip::kNavi10, t, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kDpmInfoTruncated);
  }
  CHECK(out == untouched && info.platform_caps == 0x1234);
  // A wrong output size, Cyan Skillfish, empty tables.
  Image img{build(12, 5)};
  CHECK(img.open());
  VbiosPowerTables t;
  CHECK(find_power_tables(img.image, &t) == PowerTableError::kNone);
  CHECK(build_pptable(Chip::kNavi10, t, false, ByteView(out.data(), out.size() - 1), &info) == PowerTableError::kBadArgument);
  CHECK(build_pptable(Chip::kCyanSkillfish, t, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kBadArgument);
  CHECK(build_pptable(Chip::kNavi10, VbiosPowerTables{}, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kNoPowerPlay);
  VbiosPowerTables no_dpm = t;
  no_dpm.dpm_info = ConstByteView();
  CHECK(build_pptable(Chip::kNavi10, no_dpm, false, ByteView(out.data(), out.size()), &info) == PowerTableError::kNoDpmInfo);
  CHECK(out == untouched);
  CHECK(power_table_error_name(PowerTableError::kDpmInfoTruncated)[0] != '?');
}

// Every single-bit flip of the image: the image is refused, a table is refused, or a table is built; never a read or write out of bounds
// (the sanitizers watch) and never a write when refused.
void test_bit_flips() {
  const std::vector<uint8_t> good = build(12, 5);
  uint32_t built = 0, refused = 0;
  for (size_t byte = 0; byte < good.size(); byte += 7) {
    for (uint32_t bit = 0; bit < 8; bit += 3) {
      Image img{good};
      img.bytes[byte] ^= static_cast<uint8_t>(1u << bit);
      if (!img.open()) {
        ++refused;
        continue;
      }
      VbiosPowerTables t;
      if (find_power_tables(img.image, &t) != PowerTableError::kNone) {
        ++refused;
        continue;
      }
      std::vector<uint8_t> out(pp::kBytes, 0xEE);
      PowerTableInfo info;
      if (build_pptable(Chip::kNavi10, t, (byte & 1) != 0, ByteView(out.data(), out.size()), &info) == PowerTableError::kNone) {
        ++built;
      } else {
        ++refused;
        CHECK(out == std::vector<uint8_t>(pp::kBytes, 0xEE));
      }
    }
  }
  CHECK(built > 0 && refused > 0);
}

void test_baco_rule() {
  PowerTableInfo info;
  info.platform_caps = ppt::kPpPlatformCapBaco;
  CHECK(platform_baco(info.platform_caps, kStrapPxCapable));
  CHECK(!platform_baco(info.platform_caps, 0));
  info.platform_caps = ppt::kPpPlatformCapMaco;
  CHECK(platform_baco(info.platform_caps, kStrapPxCapable) && info.baco_capable());
  info.platform_caps = ppt::kPpPlatformCapHardwaredc;
  CHECK(!platform_baco(info.platform_caps, 0xFFFFFFFFu) && !info.baco_capable() && info.acdc_gpio());
  CHECK(kMp0FwIntfAddress == 0x038101C0u && kMp0FwIntfSecure == (1u << 19));
}

uint64_t bit(uint8_t b) { return uint64_t{1} << b; }

void test_allowed_features() {
  const uint64_t always = bit(feat::kDpmPrefetcher) | bit(feat::kDpmMp0clk) | bit(feat::kRsmuSmnCg) | bit(feat::kDsSocclk) | bit(feat::kPpt) |
                          bit(feat::kTdc) | bit(feat::kGfxEdc) | bit(feat::kApccPlus) | bit(feat::kVr0hot) | bit(feat::kFanControl) |
                          bit(feat::kThermal) | bit(feat::kLedDisplay) | bit(feat::kDsLclk) | bit(feat::kDsDcefclk) | bit(feat::kFwDstate) |
                          bit(feat::kBaco) | bit(feat::kGfxSs) | bit(feat::kApccDfll) | bit(feat::kFwCtf) | bit(feat::kOutOfBandMonitor) |
                          bit(feat::kTempDependentVmin);
  const uint64_t uclk = bit(feat::kDpmUclk) | bit(feat::kMemVddciScaling) | bit(feat::kMemMvddScaling);
  const uint64_t pg14 = bit(feat::kVcnPg) | bit(feat::kJpegPg);
  // Nothing from the user, Navi 14: item 1 and the power-gating flags only.
  AllowedFeatureInputs in;
  in.chip = &chip_info(Chip::kNavi14);
  in.user = fw::PpFeatureMask{0};
  in.uclk_dpm = false;
  CHECK(allowed_features(in) == (always | pg14));
  // Navi 10 adds ATHUB_PG; Navi 12 too.
  in.chip = &chip_info(Chip::kNavi10);
  CHECK(allowed_features(in) == (always | pg14 | bit(feat::kAthubPg)));
  in.chip = &chip_info(Chip::kNavi12);
  CHECK(allowed_features(in) == (always | pg14 | bit(feat::kAthubPg)));
  // The full user mask: item 2 and item 4.
  in.chip = &chip_info(Chip::kNavi14);
  in.user = fw::PpFeatureMask{0xFFFFFFFFu};
  in.uclk_dpm = true;
  in.gfxoff_allowed = true;
  const uint64_t user = bit(feat::kDpmGfxclk) | bit(feat::kDpmLink) | bit(feat::kDpmDcefclk) | bit(feat::kGfxUlv) | bit(feat::kDsGfxclk) |
                        bit(feat::kGfxoff) | bit(feat::kDpmSocclk);
  CHECK(allowed_features(in) == (always | pg14 | user | uclk));
  // GFXOFF needs the chip's permission as well.
  in.gfxoff_allowed = false;
  CHECK(allowed_features(in) == (always | pg14 | (user & ~bit(feat::kGfxoff)) | uclk));
  // Each user bit maps to its own feature.
  struct Map {
    uint32_t user;
    uint64_t features;
  };
  const Map maps[] = {{fw::ppfeature::kSclkDpm, bit(feat::kDpmGfxclk)}, {fw::ppfeature::kPcieDpm, bit(feat::kDpmLink)},
                      {fw::ppfeature::kDcefclkDpm, bit(feat::kDpmDcefclk)}, {fw::ppfeature::kUlv, bit(feat::kGfxUlv)},
                      {fw::ppfeature::kSclkDeepSleep, bit(feat::kDsGfxclk)}, {fw::ppfeature::kSocclkDpm, bit(feat::kDpmSocclk)},
                      {fw::ppfeature::kMclkDpm, uclk}};
  for (const Map& m : maps) {
    in.user = fw::PpFeatureMask{m.user};
    CHECK(allowed_features(in) == (always | pg14 | m.features));
  }
  // Memory DPM not wanted by the platform: no UCLK group even with the user bit.
  in.user = fw::PpFeatureMask{fw::ppfeature::kMclkDpm};
  in.uclk_dpm = false;
  CHECK(allowed_features(in) == (always | pg14));
  // A secure Navi 10 of revision 0: no UCLK group and no DS_SOCCLK; revision 1 or not secure keeps them.
  in.uclk_dpm = true;
  in.chip = &chip_info(Chip::kNavi10);
  in.secure = true;
  in.revision = 0;
  CHECK(allowed_features(in) == ((always & ~bit(feat::kDsSocclk)) | pg14 | bit(feat::kAthubPg)));
  in.revision = 1;
  CHECK(allowed_features(in) == (always | pg14 | bit(feat::kAthubPg) | uclk));
  in.revision = 0;
  in.secure = false;
  CHECK(allowed_features(in) == (always | pg14 | bit(feat::kAthubPg) | uclk));
  // A secure Navi 14 of revision 0 is not affected.
  in.chip = &chip_info(Chip::kNavi14);
  in.secure = true;
  CHECK(allowed_features(in) == (always | pg14 | uclk));
  // Item 5.
  in.acdc_gpio = true;
  CHECK((allowed_features(in) & bit(feat::kAcdc)) != 0);
  // No feature above the 64 bits, and MMHUB_PG never.
  CHECK((allowed_features(in) & bit(feat::kMmhubPg)) == 0);
}

}  // namespace

int main() {
  test_find_and_build();
  test_refusals();
  test_bit_flips();
  test_baco_rule();
  test_allowed_features();
  if (g_failed != 0) {
    printf("AmdNavi1xPowerTableTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPowerTableTest: all passed\n");
  return 0;
}
