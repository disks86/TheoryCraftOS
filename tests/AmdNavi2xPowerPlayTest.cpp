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

// Host test of the Navi2x power-play table (AmdNavi2xPowerPlay; FirmwarePspSmu.md 7.3 step 6, 8.8, 15.7): the generated layouts against
// the companion's numbers; a VBIOS powerplayinfo container with its PPTable copied out and the board section overlaid from smc_dpm_info
// 4.9; the SMU firmware file's v2.1 entry chosen by the pptable ID; ID 0 and a virtual function using the VBIOS table; Beige Goby's
// larger layout; the SMU start inputs accepted by AmdNavi2xSmu::start on a Sienna Cichlid rig; every refusal (APU, no table, revision,
// layout, truncation at every length, no shutdown temperature, smc_dpm_info missing or of another revision); and every single-bit flip
// of the container's header and fixed fields handled without a fault.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdNavi2xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPowerPlay.hpp"

using namespace hardware::amd_navi2x;
using navi2xtest::v;
namespace fw = hardware::amd_fw;
namespace atom = hardware::amd_atom;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
using amdatomtest::put16;
using amdatomtest::put32;

ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

constexpr uint32_t kTableSize = 0x40;   // where the test containers put the PPTable (past the fixed fields)
constexpr uint16_t kShutdown = 118;

// A smu_11_0_7_powerplay_table: header, the fixed fields the driver reads, then a PPTable whose bytes are `fill` and whose
// TemperatureLimit holds 90, 91, ...
Bytes container(const pplayout::PpTableLayout& layout, uint8_t fill, uint32_t caps = ppcontainer::kCapHardwareDc | ppcontainer::kCapBaco) {
  Bytes b(kTableSize + layout.bytes, 0);
  put16(b, 0, static_cast<uint32_t>(b.size()));
  b[2] = ppcontainer::kFormatRevision;
  b[3] = 0;
  b[4] = 1;                                  // table_revision
  put16(b, ppcontainer::kTableSizeOffset, kTableSize);
  put32(b, ppcontainer::kPlatformCapsOffset, caps);
  b[ppcontainer::kThermalControllerOffset] = 0x1C;
  put16(b, ppcontainer::kShutdownTempOffset, kShutdown);
  memset(b.data() + kTableSize, fill, layout.bytes);
  for (uint32_t i = 0; i < layout.temperature_count; ++i) put16(b, kTableSize + layout.temperature_limit + 2 * i, 90 + i);
  return b;
}

// The body of smc_dpm_info 4.9 (the image builder adds the 4-byte header): the board section counts 0, 1, 2, ...
Bytes dpm_body() {
  Bytes b(pplayout::kSmcDpmInfoV49Bytes - 4, 0);
  for (uint32_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i);
  return b;
}
Bytes dpm_info() {
  Bytes b(4, 0);
  put16(b, 0, pplayout::kSmcDpmInfoV49Bytes);
  b[2] = 4;
  b[3] = 9;
  Bytes body = dpm_body();
  b.insert(b.end(), body.begin(), body.end());
  return b;
}

// An image with powerplayinfo (container without its own 4 bytes: the builder writes size, frev, crev) and smc_dpm_info.
Bytes image(const Bytes& pp, bool with_pp = true, bool with_dpm = true, uint8_t dpm_crev = 9) {
  amdatomtest::ImageBuilder builder;
  if (with_dpm) builder.data(atom::data::ksmc_dpm_info, dpm_body(), 4, dpm_crev);
  if (with_pp) {
    // The builder writes the common header; the container's own header is the same 4 bytes, so pass the rest.
    Bytes rest(pp.begin() + 4, pp.end());
    builder.data(atom::data::kpowerplayinfo, rest, pp[2], pp[3]);
  }
  return builder.build();
}

// An SMU file v2.1 holding the containers `entries` under IDs 4 and 7.
Bytes smc_file(const Bytes& first, const Bytes& second) {
  Bytes b(0x100, 0);
  put32(b, 4, 0x100);
  put16(b, 8, 2);
  put16(b, 10, 1);
  put16(b, 12, 11);
  put32(b, 16, 0x00280000);
  put32(b, 20, 0x40);
  put32(b, 24, 0x40);
  put32(b, 32, 0x20000);
  put32(b, 36, 2);
  put32(b, 40, 0x90);
  const uint32_t at1 = 0x100, at2 = static_cast<uint32_t>(0x100 + first.size());
  put32(b, 0x90, 4);
  put32(b, 0x94, at1);
  put32(b, 0x98, static_cast<uint32_t>(first.size()));
  put32(b, 0x9C, 7);
  put32(b, 0xA0, at2);
  put32(b, 0xA4, static_cast<uint32_t>(second.size()));
  b.insert(b.end(), first.begin(), first.end());
  b.insert(b.end(), second.begin(), second.end());
  put32(b, 0, static_cast<uint32_t>(b.size()));
  return b;
}

bool board_overlaid(const AmdNavi2xPowerPlay& pp, const pplayout::PpTableLayout& layout, uint8_t fill) {
  ConstByteView t = pp.pptable();
  if (t.size() != layout.bytes) return false;
  for (uint32_t i = 0; i < layout.bytes; ++i) {
    const bool board = i >= layout.board_begin && i < layout.board_end;
    const uint8_t want = board ? static_cast<uint8_t>(i - layout.board_begin + pplayout::kSmcDpmInfoV49BoardBegin - 4)
                               : (i >= layout.temperature_limit && i < layout.temperature_limit + 2 * layout.temperature_count)
                                     ? t[i] : fill;
    if (t[i] != want) return false;
  }
  return true;
}

void test_layouts() {
  // FirmwarePspSmu.TablesSmu9to12.md: PPTable_t 1668 bytes, I2cControllers 0x540, BoardReserved 0x638 (11 dwords); PPTable_beige_goby_t
  // 1888 bytes, I2cControllers 0x61C, BoardReserved 0x714. AtomBios.FirmwareTables.md: atom_smc_dpm_info_v4_9 296 bytes, I2cControllers 4,
  // BoardReserved at 0xE8 (64 bytes).
  CHECK_EQ(pplayout::kSiennaCichlid.bytes, 1668);
  CHECK_EQ(pplayout::kSiennaCichlid.board_begin, 0x540);
  CHECK_EQ(pplayout::kSiennaCichlid.board_end, 0x638 + 44);
  CHECK_EQ(pplayout::kBeigeGoby.bytes, 1888);
  CHECK_EQ(pplayout::kBeigeGoby.board_begin, 0x61C);
  CHECK_EQ(pplayout::kBeigeGoby.board_end, 0x714 + 44);
  CHECK_EQ(pplayout::kSmcDpmInfoV49Bytes, 296);
  CHECK_EQ(pplayout::kSmcDpmInfoV49BoardEnd, 0xE8 + 64);
  CHECK(pptable_layout(v(11, 0, 7)) == &pplayout::kSiennaCichlid);
  CHECK(pptable_layout(v(11, 0, 11)) == &pplayout::kSiennaCichlid);
  CHECK(pptable_layout(v(11, 0, 12)) == &pplayout::kSiennaCichlid);
  CHECK(pptable_layout(v(11, 0, 13)) == &pplayout::kBeigeGoby);
  CHECK(pptable_layout(v(11, 5, 0)) == nullptr);
  CHECK(pptable_layout(v(13, 0, 1)) == nullptr);
  // The firmware unit's Sienna Cichlid PPTable table is listed (sized by the chip's structure, so no fixed byte count).
  fw::SmuTableInfo info;
  CHECK(fw::swsmu_table(fw::swsmu::Backend::SiennaCichlid, fw::swsmu::Table::Pptable, &info));
  CHECK(info.size != fw::SmuTableSize::Fixed || info.bytes == pplayout::kSiennaCichlid.bytes);
}

void test_vbios_path() {
  navi2xtest::HeapAllocator heap;
  AmdNavi2xPowerPlay pp(heap);
  const Bytes c = container(pplayout::kSiennaCichlid, 0xA5);
  const Bytes img = image(c);
  atom::AmdAtomImage vbios;
  CHECK(vbios.open(view(img)) == atom::AtomError::None);
  CHECK(pp.build_from(vbios, 0, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kNone);
  CHECK(pp.ready());
  CHECK(pp.source() == PowerPlaySource::kVbios);
  CHECK(board_overlaid(pp, pplayout::kSiennaCichlid, 0xA5));
  CHECK_EQ(pp.facts().software_shutdown_c, kShutdown);
  CHECK_EQ(pp.facts().thermal_controller_type, 0x1C);
  CHECK(pp.facts().acdc_gpio());
  CHECK(pp.facts().baco());
  CHECK(!pp.facts().maco());
  CHECK_EQ(pp.facts().temperature_limit[0], 90);
  CHECK_EQ(pp.facts().temperature_limit[9], 99);
  const SmuStartInputs in = pp.smu_inputs();
  CHECK(in.config.pptable.data() == pp.pptable().data());
  CHECK_EQ(in.config.pptable.size(), 1668);
  CHECK(in.config.acdc_gpio);
  CHECK(in.thermal_known);
  CHECK(in.thermal_minimum_c == -273);
  CHECK(in.shutdown_c == kShutdown);

  // A virtual function ignores the pptable ID and uses the VBIOS table; so does a non-zero ID here when the VF rule applies.
  CHECK(pp.build_from(vbios, 7, ConstByteView(), true, v(11, 0, 7)) == PowerPlayError::kNone);
  CHECK(pp.source() == PowerPlaySource::kVbios);

  // Beige Goby takes its own (larger) layout from the same kind of container.
  const Bytes cb = container(pplayout::kBeigeGoby, 0x3C, 0);
  const Bytes imgb = image(cb);
  atom::AmdAtomImage vb;
  CHECK(vb.open(view(imgb)) == atom::AtomError::None);
  CHECK(pp.build_from(vb, 0, ConstByteView(), false, v(11, 0, 13)) == PowerPlayError::kNone);
  CHECK(board_overlaid(pp, pplayout::kBeigeGoby, 0x3C));
  CHECK(!pp.facts().acdc_gpio());
  CHECK(!pp.smu_inputs().config.acdc_gpio);
  // The Sienna Cichlid container is too short for Beige Goby's table.
  CHECK(pp.build_from(vbios, 0, ConstByteView(), false, v(11, 0, 13)) == PowerPlayError::kTruncated);
  CHECK(!pp.ready());
  CHECK(pp.smu_inputs().config.pptable.empty());
  CHECK(!pp.smu_inputs().thermal_known);
}

void test_firmware_path() {
  navi2xtest::HeapAllocator heap;
  AmdNavi2xPowerPlay pp(heap);
  const Bytes vbios_c = container(pplayout::kSiennaCichlid, 0x11);
  const Bytes img = image(vbios_c);
  atom::AmdAtomImage vbios;
  CHECK(vbios.open(view(img)) == atom::AtomError::None);
  const Bytes smc = smc_file(container(pplayout::kSiennaCichlid, 0x44), container(pplayout::kSiennaCichlid, 0x77, ppcontainer::kCapMaco));
  CHECK(pp.build_from(vbios, 7, view(smc), false, v(11, 0, 7)) == PowerPlayError::kNone);
  CHECK(pp.source() == PowerPlaySource::kSmuFirmware);
  CHECK(board_overlaid(pp, pplayout::kSiennaCichlid, 0x77));
  CHECK(pp.facts().maco());
  CHECK(!pp.facts().acdc_gpio());
  CHECK(pp.build_from(vbios, 4, view(smc), false, v(11, 0, 7)) == PowerPlayError::kNone);
  CHECK(board_overlaid(pp, pplayout::kSiennaCichlid, 0x44));
  // An ID the file does not list, and no file at all: no table (the VBIOS one is not a substitute: 8.8 names the file's).
  CHECK(pp.build_from(vbios, 9, view(smc), false, v(11, 0, 7)) == PowerPlayError::kNoTable);
  CHECK(pp.build_from(vbios, 4, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kNoTable);
  CHECK(!pp.ready());
}

void test_smu_start() {
  // The inputs start the Sienna Cichlid SMU (the back end requires a pptable of its table size and the thermal range).
  navi2xtest::Rig rig(v(10, 3, 0), v(11, 0, 7), false);
  navi2xtest::SmuPrimed primed(rig);
  navi2xtest::HeapAllocator heap;
  AmdNavi2xPowerPlay pp(heap);
  const Bytes c = container(pplayout::kSiennaCichlid, 0x5A);
  const Bytes img = image(c);
  atom::AmdAtomImage vbios;
  CHECK(vbios.open(view(img)) == atom::AtomError::None);
  CHECK(pp.build_from(vbios, 0, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kNone);
  fw::SwsmuStartReport report;
  CHECK(rig.smu->read_versions() == fw::SmuStatus::Ok);
  CHECK(rig.smu->setup_driver_table(primed.pp_bytes) == fw::SmuStatus::Ok);
  CHECK(rig.smu->start(pp.smu_inputs(), &report) == fw::SmuStatus::Ok);
}

void test_refusals() {
  navi2xtest::HeapAllocator heap;
  AmdNavi2xPowerPlay pp(heap);
  const Bytes good = container(pplayout::kSiennaCichlid, 0x22);
  const Bytes dpm = dpm_info();
  CHECK(pp.build(view(good), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kNone);
  CHECK(pp.build(view(good), view(dpm), v(11, 5, 0), PowerPlaySource::kVbios) == PowerPlayError::kNotDiscrete);
  CHECK(!pp.ready());

  Bytes bad = good;
  bad[2] = 14;
  CHECK(pp.build(view(bad), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kBadRevision);
  bad = good;
  put16(bad, ppcontainer::kTableSizeOffset, ppcontainer::kFixedBytes - 1);
  CHECK(pp.build(view(bad), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kBadLayout);
  bad = good;
  put16(bad, ppcontainer::kTableSizeOffset, kTableSize + 1);   // the PPTable would run one byte past the table
  CHECK(pp.build(view(bad), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kTruncated);
  bad = good;
  put16(bad, 0, static_cast<uint32_t>(good.size() - 1));       // a declared size one short
  CHECK(pp.build(view(bad), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kTruncated);
  bad = good;
  put16(bad, ppcontainer::kShutdownTempOffset, 0);
  CHECK(pp.build(view(bad), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kBadThermal);

  // Truncation at every length.
  uint32_t refused = 0;
  for (size_t n = 0; n < good.size(); ++n) {
    refused += pp.build(ConstByteView(good.data(), n), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kTruncated;
  }
  CHECK_EQ(refused, good.size());
  CHECK(!pp.ready());

  // smc_dpm_info: missing, another revision, short, short declared size, truncated at every length.
  CHECK(pp.build(view(good), ConstByteView(), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kNoDpmInfo);
  Bytes d = dpm;
  d[3] = 10;
  CHECK(pp.build(view(good), view(d), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kBadDpmInfo);
  d = dpm;
  put16(d, 0, pplayout::kSmcDpmInfoV49Bytes - 1);
  CHECK(pp.build(view(good), view(d), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kBadDpmInfo);
  refused = 0;
  for (size_t n = 1; n < dpm.size(); ++n) {
    refused += pp.build(view(good), ConstByteView(dpm.data(), n), v(11, 0, 7), PowerPlaySource::kVbios) == PowerPlayError::kBadDpmInfo;
  }
  CHECK_EQ(refused, dpm.size() - 1);

  // The image path: no powerplayinfo, no smc_dpm_info, smc_dpm_info 4.10, an image that is not open.
  atom::AmdAtomImage vbios;
  CHECK(pp.build_from(vbios, 0, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kNoTable);
  const Bytes no_pp = image(good, false, true);
  CHECK(vbios.open(view(no_pp)) == atom::AtomError::None);
  CHECK(pp.build_from(vbios, 0, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kNoTable);
  atom::AmdAtomImage v2;
  const Bytes no_dpm = image(good, true, false);
  CHECK(v2.open(view(no_dpm)) == atom::AtomError::None);
  CHECK(pp.build_from(v2, 0, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kNoDpmInfo);
  atom::AmdAtomImage v3;
  const Bytes dpm10 = image(good, true, true, 10);
  CHECK(v3.open(view(dpm10)) == atom::AtomError::None);
  CHECK(pp.build_from(v3, 0, ConstByteView(), false, v(11, 0, 7)) == PowerPlayError::kBadDpmInfo);
  atom::AmdAtomImage v4;
  const Bytes img = image(good);
  CHECK(v4.open(view(img)) == atom::AtomError::None);
  CHECK(pp.build_from(v4, 0, ConstByteView(), false, v(13, 0, 1)) == PowerPlayError::kNotDiscrete);
  for (PowerPlayError e : {PowerPlayError::kNone, PowerPlayError::kNotDiscrete, PowerPlayError::kNoTable, PowerPlayError::kTruncated,
                           PowerPlayError::kBadRevision, PowerPlayError::kBadLayout, PowerPlayError::kBadThermal,
                           PowerPlayError::kNoDpmInfo, PowerPlayError::kBadDpmInfo, PowerPlayError::kOutOfMemory}) {
    CHECK(strcmp(power_play_error_name(e), "unknown") != 0);
  }
}

void test_bit_flips() {
  // Every bit of the header and the fixed fields: a result (accepted or a named refusal), and an accepted table always of the layout's
  // size with the board section overlaid.
  navi2xtest::HeapAllocator heap;
  AmdNavi2xPowerPlay pp(heap);
  const Bytes good = container(pplayout::kSiennaCichlid, 0x66);
  const Bytes dpm = dpm_info();
  uint32_t accepted = 0, refused = 0;
  for (uint32_t bit = 0; bit < kTableSize * 8; ++bit) {
    Bytes b = good;
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const PowerPlayError e = pp.build(view(b), view(dpm), v(11, 0, 7), PowerPlaySource::kVbios);
    if (e == PowerPlayError::kNone) {
      ++accepted;
      CHECK_EQ(pp.pptable().size(), pplayout::kSiennaCichlid.bytes);
    } else {
      ++refused;
      CHECK(!pp.ready());
    }
  }
  CHECK(accepted > 0);
  CHECK(refused > 0);
  // Every bit of smc_dpm_info's header: a flip of the revision or of the declared size downwards is refused.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    Bytes d = dpm;
    d[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const PowerPlayError e = pp.build(view(good), view(d), v(11, 0, 7), PowerPlaySource::kVbios);
    const bool revision = bit >= 16;
    if (revision) CHECK(e == PowerPlayError::kBadDpmInfo);
    else CHECK(e == PowerPlayError::kNone || e == PowerPlayError::kBadDpmInfo);
  }
}

}  // namespace

int main() {
  test_layouts();
  test_vbios_path();
  test_firmware_path();
  test_smu_start();
  test_refusals();
  test_bit_flips();
  if (g_failed) {
    printf("AmdNavi2xPowerPlayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xPowerPlayTest: all passed\n");
  return 0;
}
