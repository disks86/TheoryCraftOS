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

// PowerVR Volcanic cores (PowerVrRogue/PvrRogueVolcanic) against a register model: the DDK core tables (lookup by B.N.C, quirks by full BVNC),
// identification from CORE_ID and the register window each core needs, the firmware file names, the register copies of every core family, the
// MMU page-size range values, RGXStart for five core families written out by hand from PowerVrRogue.Volcanic.md section 7 (META master and slave boot,
// RISC-V with ECC RAMs, HSV 4 with lockstep and page-table parity, 16 OS IDs, the 32-bit Swift layout of 27.x), every failure path of the start and
// stop sequences, RGXStop's idle masks and polls, and the interrupt and safety-event handling of section 14.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanic.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Offsets and values typed from docs/Hardware/Imagination/PowerVrRogue.VolcanicRegisters.md and PowerVrRogue.Volcanic.md, not read from the generated header.
constexpr uint64_t kCoreId = 0x0020, kSoftReset = 0x0100, kMmuPtParityClear = 0x0110, kMmuPtParityEnable = 0x0118, kMmuPtParityStatus = 0x0120;
constexpr uint64_t kEventEnable = 0x0128, kEventStatus = 0x0130, kEventClear = 0x0138, kFaultFwStatus = 0x0170, kFaultFwClear = 0x0178, kFpLs = 0x01A0;
constexpr uint64_t kMercer = 0x0630, kTexas = 0x0640, kSwift = 0x0650, kBg0 = 0x0B30, kBg1 = 0x0B38, kInt0 = 0x0B40, kInt1 = 0x0B48, kGarten = 0x0B50;
constexpr uint64_t kIrqStatus = 0x0BD0, kIrqClear = 0x0BE0, kMetaBoot = 0x0BF8, kRamStatus = 0x1148, kRamKick = 0x1158, kEventReduce = 0x2428;
constexpr uint64_t kResetVector = 0x70B0, kNmiVector = 0x70B8, kFwcoreBoot = 0x70C0, kJonesIdle = 0x8328, kSysBusSecure = 0xA100;
constexpr uint64_t kSlcStatus1 = 0xE210, kSlcStatus2 = 0xE218, kSlcIdle = 0xE230, kAceCtrl = 0xE320, kClk0 = 0x0000, kClk1 = 0x0080, kClk2 = 0x0090;

constexpr uint64_t kMercer0 = 0x1249249249249249ull, kMercer01 = 0x36DB6DB6DB6DB6DBull, kMercerAll = 0x7FFFFFFFFFFFFFFFull;
constexpr uint64_t kSwift64 = 0x7FFFFFFFFFFFFFFFull, kResetAll = 0x7FFFFFE0007BDEFFull;
constexpr uint64_t kJonesAll = 0x386000000800ull, kJonesExtra = 0x3860000088F2ull, kExtraGarten = 0x20000080F2ull, kGartenOnly = 0x2000000000ull;
constexpr uint64_t kCatalogue = 0x12'3456'7000ull, kCode = 0xE1'C000'0000ull;
constexpr uint64_t kRange1 = 0x6FFFFDC000ull, kRange4 = 0x3FFFF80000ull;
constexpr uint64_t kClk0On = 0x5555555555555555ull & 0xFFCF0303FF3F3303ull, kClk0OnPipe = 0x5555555555555555ull & 0xFFCF0303FFFF333Full;
constexpr uint64_t kClk1On = 0x5555555555555555ull & 0xFFFC3F3FFFFFFFFFull;
constexpr uint64_t kClk0Auto = 0xAAAAAAAAAAAAAAAAull & 0xFFCF0303FF3F3303ull, kClk0AutoPipe = 0xAAAAAAAAAAAAAAAAull & 0xFFCF0303FFFF333Full;
constexpr uint64_t kClk1Auto = 0xAAAAAAAAAAAAAAAAull & 0xFFFC3F3FFFFFFFFFull;
constexpr uint32_t kReady = (1u << 24) | (1u << 26);

// The register copies of one core family (section 5), typed from the copy table.
struct Copies {
  uint64_t ctx, cbase, remap, dm, range, datax, datat, ctrl0, ctrl1;
};
constexpr Copies kHsv1Mrua{0xE140, 0xE148, 0x7020, 0x93C0, 0xE350, 0x3000, 0x3040, 0x3080, 0x30C0};
constexpr Copies kHsv1NoMrua{0xE140, 0xE148, 0x7020, 0x93C0, 0xE350, 0x0A00, 0x0A08, 0x0A10, 0x0A18};
constexpr Copies kHsv3Mrua{0xF0000, 0xF0008, 0x7020, 0x93C0, 0xE350, 0xF3000, 0xF3040, 0xF3080, 0xF30C0};
constexpr Copies kHsv4{0xF0000, 0xF0008, 0xF4000, 0xF93C0, 0xE350, 0xF3000, 0xF3040, 0xF3080, 0xF30C0};
constexpr Copies kHsv5{0xF0000, 0xF0008, 0xF4000, 0xF93C0, 0xFE350, 0xF3000, 0xF3040, 0xF3080, 0xF30C0};
constexpr Copies kOsid16{0x1F0000, 0x1F0008, 0x1F4000, 0x1F93C0, 0x1FE350, 0xF3000, 0xF3040, 0xF3080, 0xF30C0};

PvrRogueVolcanicInfo core(uint16_t b, uint16_t v, uint16_t n, uint16_t c) {
  PvrRogueVolcanicInfo info;
  const bool found = PvrRogueVolcanicInfo::lookup(Bvnc{b, v, n, c}, info);
  CHECK(found);
  return info;
}

// A model of the register bank with every register the sequences touch, at its documented width, in the copies of `copies`.
struct Bank {
  RegisterModel regs;
  explicit Bank(const Copies& copies, bool swift64 = true, uint64_t length = 0x200000) : regs("volcanic", length, nullptr, true) {
    for (uint64_t r : {kCoreId, kSoftReset, kMmuPtParityClear, kMmuPtParityEnable, kMmuPtParityStatus, kMercer, kSlcStatus1, kSlcStatus2, kClk0, kClk1})
      regs.define(r).width(8);
    for (uint64_t r : {kEventEnable, kEventClear, kFaultFwClear, kFpLs, kTexas, kBg0, kBg1, kInt0, kInt1, kGarten, kIrqClear, kIrqClear + 0x10000,
                       kMetaBoot, kRamKick, kEventReduce, kResetVector, kNmiVector, kFwcoreBoot, kSysBusSecure, kAceCtrl, kClk2})
      regs.define(r).width(4);
    regs.define(kSwift).width(swift64 ? 8 : 4);
    regs.define(kEventStatus).width(4);
    regs.define(kFaultFwStatus).width(4);
    regs.define(kIrqStatus).width(4);
    regs.define(kIrqStatus + 0x10000).width(4);
    regs.define(kRamStatus).width(4).reset_value(0x3FF);
    regs.define(kJonesIdle).width(4).reset_value(0xFFEFF);
    regs.define(kSlcIdle).width(4).reset_value(0x1FFFFF);
    for (uint64_t i = 0; i < 16; ++i) regs.define(copies.remap + 8 * i).width(8);
    for (uint64_t i = 0; i < 4; ++i) regs.define(copies.range + 8 * i).width(8);
    for (uint64_t r : {copies.ctx, copies.cbase, copies.dm, copies.datax, copies.datat, copies.ctrl0}) regs.define(r).width(4);
    regs.define(copies.ctrl1).width(4).reset_value(kReady);
  }
};

uint64_t remap(uint64_t address, bool fetch) { return address | (0x2000ull << 44) | (fetch ? 1ull << 60 : 1ull << 61); }

void test_tables() {
  CHECK(kVolcanicCoreCount == 22 && kVolcanicConfigCount == 20);
  // Every core of the core table is found, by its full BVNC.
  const uint16_t cores[22][4] = {{27, 7, 254, 2},     {30, 3, 408, 101},   {30, 3, 816, 20},    {35, 2, 1632, 23},  {35, 2, 1632, 34},  {35, 2, 1632, 35},
                                 {35, 3, 408, 101},   {35, 3, 408, 35},    {35, 4, 1632, 23},   {38, 6, 2448, 402}, {70, 2, 2448, 1041}, {70, 2, 2448, 1360},
                                 {70, 2, 2448, 418},  {70, 3, 2448, 1042}, {70, 3, 2448, 1360}, {71, 2, 2448, 1212}, {71, 2, 408, 1013}, {71, 3, 3672, 2084},
                                 {72, 2, 408, 4039},  {73, 2, 2448, 1012}, {73, 2, 3264, 1012}, {76, 2, 16162, 1000}};
  // HSV, OS IDs, PIPEDM, RT, ECC, SPU, MMU and the processor of each row, typed from the core table.
  const uint8_t columns[22][8] = {{1, 8, 0, 0, 0, 1, 3, 'M'}, {1, 8, 0, 0, 0, 1, 4, 'M'}, {1, 8, 0, 0, 0, 1, 4, 'M'}, {1, 8, 0, 0, 0, 2, 4, 'M'},
                                  {1, 8, 0, 0, 1, 2, 4, 'R'}, {1, 8, 0, 0, 1, 2, 4, 'R'}, {1, 8, 0, 0, 0, 1, 4, 'M'}, {1, 8, 0, 0, 1, 1, 4, 'R'},
                                  {1, 8, 0, 0, 0, 2, 4, 'M'}, {1, 8, 0, 3, 0, 3, 4, 'M'}, {3, 8, 0, 0, 0, 3, 4, 'M'}, {3, 8, 0, 3, 0, 3, 4, 'M'},
                                  {2, 8, 0, 3, 0, 3, 4, 'M'}, {3, 8, 0, 0, 0, 3, 4, 'M'}, {3, 8, 0, 3, 0, 3, 4, 'M'}, {4, 8, 1, 3, 0, 2, 4, 'R'},
                                  {4, 8, 1, 0, 0, 1, 4, 'R'}, {4, 8, 2, 0, 0, 3, 4, 'R'}, {4, 8, 2, 0, 1, 1, 4, 'R'}, {5, 8, 2, 0, 0, 3, 4, 'R'},
                                  {5, 8, 2, 0, 0, 4, 4, 'R'}, {6, 16, 2, 0, 0, 4, 4, 'R'}};
  for (int i = 0; i < 22; ++i) {
    const PvrRogueVolcanicInfo info = core(cores[i][0], cores[i][1], cores[i][2], cores[i][3]);
    CHECK(info.host_security_version() == columns[i][0] && info.num_osids() == columns[i][1] && info.pipelined_dm_version() == columns[i][2]);
    CHECK(info.value(VValue::RayTracingArch) == columns[i][3] && info.value(VValue::EccRams) == columns[i][4] && info.num_spu() == columns[i][5]);
    CHECK(info.value(VValue::MmuVersion) == columns[i][6]);
    CHECK(info.processor() == (columns[i][7] == 'M' ? FirmwareProcessor::Meta : FirmwareProcessor::RiscV));
    CHECK(info.has(VFeature::SysBusSecureReset) && info.has(VFeature::AxiAce) && info.value(VValue::PhysBusWidth) == 40);
    CHECK(info.mrua() == (i != 0) && info.has(VFeature::AlbiorixTopInfrastructure) == (i != 0));
    CHECK(info.has(VQuirk::Ern65104) && info.has(VQuirk::Ern69700) == (i != 0) && info.has(VQuirk::Brn77899) == (i != 0));
    if (columns[i][7] == 'M') CHECK(info.value(VValue::Meta) == 219 && info.value(VValue::MetaCorememSize) == 96);
  }
  // V is not part of the configuration lookup; the quirks of an unlisted revision are the union of the rows with the same B.N.C.
  CHECK(core(35, 2, 1632, 23).has(VQuirk::Brn71157) && !core(35, 4, 1632, 23).has(VQuirk::Brn71157));
  const PvrRogueVolcanicInfo unknown_v = core(35, 9, 1632, 23);
  CHECK(unknown_v.has(VQuirk::Brn71157) && unknown_v.bvnc() == (Bvnc{35, 9, 1632, 23}));
  CHECK(core(71, 2, 408, 1013).has(VQuirk::Brn74812) && core(76, 2, 16162, 1000).has(VQuirk::Brn76858) && core(38, 6, 2448, 402).has(VQuirk::Brn72143));
  CHECK(core(72, 2, 408, 4039).has(VFeature::RiscvDualLockstep) && core(72, 2, 408, 4039).has(VFeature::MhParity));
  CHECK(core(72, 2, 408, 4039).value(VValue::FaultDecodeVersion) == 2 && core(35, 3, 408, 35).value(VValue::FaultDecodeVersion) == 1);
  CHECK(core(76, 2, 16162, 1000).has(VFeature::RiscvCatapult) && !core(73, 2, 2448, 1012).has(VFeature::RiscvCatapult));
  // Absent valued features give the fallback; unknown configurations are refused.
  CHECK(core(27, 7, 254, 2).has(VValue::Meta) && core(71, 2, 408, 1013).value(VValue::Meta, 77) == 77);
  PvrRogueVolcanicInfo none;
  CHECK(!PvrRogueVolcanicInfo::lookup(Bvnc{30, 3, 408, 102}, none) && !PvrRogueVolcanicInfo::lookup(Bvnc{36, 53, 104, 796}, none));
  CHECK(!PvrRogueVolcanicInfo::lookup(Bvnc{}, none));
}

void test_identify() {
  {
    Bank bank(kHsv1Mrua, true, 0x10000);
    bank.regs.poke(kCoreId, (30ull << 48) | (3ull << 32) | (408ull << 16) | 101);
    PvrRogueVolcanicInfo info;
    CHECK(identify_volcanic(bank.regs, info) == VolcanicError::None);
    CHECK(info.bvnc() == (Bvnc{30, 3, 408, 101}) && info.processor() == FirmwareProcessor::Meta);
    CHECK(read_volcanic_bvnc(bank.regs).packed() == 0x001E'0003'0198'0065ull);
  }
  {
    Bank bank(kHsv1Mrua, true, 0x10000);
    PvrRogueVolcanicInfo info = core(30, 3, 408, 101);
    CHECK(identify_volcanic(bank.regs, info) == VolcanicError::NoCoreId);
    CHECK(info.bvnc() == (Bvnc{30, 3, 408, 101}));   // untouched on failure
    bank.regs.poke(kCoreId, (36ull << 48) | (53ull << 32) | (104ull << 16) | 796);
    CHECK(identify_volcanic(bank.regs, info) == VolcanicError::UnknownCore);
  }
  // HSV > 1 needs the host-secure bank: 1 MiB, 2 MiB with 16 OS IDs.
  const struct { uint16_t b, v, n, c; uint64_t window; } windows[] = {
      {30, 3, 408, 101, 0x10000}, {70, 2, 2448, 418, 0x100000}, {71, 2, 408, 1013, 0x100000}, {76, 2, 16162, 1000, 0x200000}};
  for (const auto& w : windows) {
    CHECK(volcanic_register_window_bytes(core(w.b, w.v, w.n, w.c)) == w.window);
    Bank small(kHsv1Mrua, true, w.window / 2 < 0x10000 ? 0x10000 : w.window / 2);
    small.regs.poke(kCoreId, (uint64_t{w.b} << 48) | (uint64_t{w.v} << 32) | (uint64_t{w.n} << 16) | w.c);
    PvrRogueVolcanicInfo info;
    CHECK(identify_volcanic(small.regs, info) == (w.window == 0x10000 ? VolcanicError::None : VolcanicError::WindowTooSmall));
    Bank enough(kHsv1Mrua, true, w.window);
    enough.regs.poke(kCoreId, (uint64_t{w.b} << 48) | (uint64_t{w.v} << 32) | (uint64_t{w.n} << 16) | w.c);
    CHECK(identify_volcanic(enough.regs, info) == VolcanicError::None);
  }
  RegisterModel tiny("tiny", 0x1000);
  PvrRogueVolcanicInfo info;
  CHECK(identify_volcanic(tiny, info) == VolcanicError::WindowTooSmall);
}

void test_firmware_names() {
  VolcanicFirmwareNames names;
  CHECK(volcanic_firmware_names(Bvnc{35, 3, 408, 101}, false, false, names) && names.count == 3);
  CHECK(strcmp(names.names[0].c_str(), "rgx.fw.35.3.408.101") == 0);
  CHECK(strcmp(names.names[1].c_str(), "rgx.fw.35.3p.408.101") == 0);
  CHECK(strcmp(names.names[2].c_str(), "rgx.fw") == 0);
  CHECK(volcanic_firmware_names(Bvnc{76, 2, 16162, 1000}, true, true, names) && names.count == 3);
  CHECK(strcmp(names.names[0].c_str(), "rgx.fw.signed.76.2.16162.1000.vz") == 0);
  CHECK(strcmp(names.names[1].c_str(), "rgx.fw.signed.76.2p.16162.1000.vz") == 0);
  CHECK(strcmp(names.names[2].c_str(), "rgx.fw.signed.vz") == 0);
  CHECK(volcanic_firmware_names(Bvnc{65535, 65535, 65535, 65535}, true, true, names));   // the longest name fits
  CHECK(strcmp(names.names[1].c_str(), "rgx.fw.signed.65535.65535p.65535.65535.vz") == 0);
}

void check_copies(const PvrRogueVolcanicInfo& info, const Copies& want) {
  const VolcanicRegisterCopies got = volcanic_register_copies(info);
  CHECK(got.mmu_cbase_mapping_context == want.ctx && got.mmu_cbase_mapping == want.cbase && got.fwcore_addr_remap_config0 == want.remap);
  CHECK(got.fwcore_dmi_dmcontrol == want.dm && got.mmu_page_size_range_one == want.range);
  CHECK(got.meta_mslvdatax == want.datax && got.meta_mslvdatat == want.datat && got.meta_mslvctrl0 == want.ctrl0 && got.meta_mslvctrl1 == want.ctrl1);
}

void test_copies() {
  check_copies(core(27, 7, 254, 2), kHsv1NoMrua);
  check_copies(core(30, 3, 408, 101), kHsv1Mrua);
  check_copies(core(35, 3, 408, 35), kHsv1Mrua);
  check_copies(core(70, 2, 2448, 418), kHsv3Mrua);
  check_copies(core(70, 3, 2448, 1042), kHsv3Mrua);
  check_copies(core(71, 2, 408, 1013), kHsv4);
  check_copies(core(72, 2, 408, 4039), kHsv4);
  check_copies(core(73, 2, 2448, 1012), kHsv5);
  check_copies(core(76, 2, 16162, 1000), kOsid16);
}

void test_page_size_ranges() {
  const Optional<VolcanicPageSizeRanges> defaults = volcanic_page_size_ranges(0, 1);   // 4 KiB host, 16 KiB non-4K heap (section 9)
  CHECK(defaults.has_value());
  if (defaults) CHECK(defaults->values[0] == kRange1 && defaults->values[1] == 0 && defaults->values[2] == 0 && defaults->values[3] == kRange4);
  const Optional<VolcanicPageSizeRanges> same = volcanic_page_size_ranges(2, 2);   // the non-4K heap has the default size: range ONE unused
  CHECK(same.has_value());
  if (same) {
    CHECK(same->values[0] == (2ull << 38) && same->values[1] == (2ull << 38) && same->values[2] == (2ull << 38));
    CHECK(same->values[3] == (kRange4 | (2ull << 38)));
  }
  CHECK(!volcanic_page_size_ranges(6, 1).has_value() && !volcanic_page_size_ranges(0, 6).has_value());
  CHECK(volcanic_page_size_range(0x20'0000, 0x3F'FFFF, 5) == ((5ull << 38) | (1ull << 19) | 1));
}

// The common part of RGXStart steps 1 to 8 (SYS_BUS_SECURE, the SPU and Jones resets), with the Swift width of the core.
std::vector<W> reset_writes(bool riscv, bool swift64, bool lockstep = false) {
  std::vector<W> w = {{kSysBusSecure, 0}};
  if (lockstep) w.push_back({kFpLs, 3});
  if (riscv) w.push_back({kFwcoreBoot, 0});
  const uint64_t swift = swift64 ? kSwift64 : 0xFFFFFFFFull;
  for (const W& x : std::vector<W>{{kMercer, kMercer0}, {kMercer, kMercer01}, {kMercer, kMercerAll}, {kSwift, swift}, {kTexas, 0xFFFFFFFF},
                                   {kSoftReset, kJonesAll}, {kSoftReset, kJonesExtra}, {kSoftReset, kExtraGarten}, {kSoftReset, kGartenOnly},
                                   {kTexas, 0}, {kSwift, 0}, {kMercer, kMercer01}, {kMercer, kMercer0}, {kMercer, 0}})
    w.push_back(x);
  return w;
}

void append(std::vector<W>& to, std::initializer_list<W> more) { to.insert(to.end(), more.begin(), more.end()); }

void test_start_meta_master() {
  const PvrRogueVolcanicInfo info = core(30, 3, 408, 101);   // AXM-8-256: META, HSV 1, MRUA, no ECC RAMs, MMU 4
  Bank bank(kHsv1Mrua);
  FakeDriverTime time;
  VolcanicStartConfig config;
  config.info = &info;
  config.catalogue_physical = kCatalogue;
  CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::None);
  std::vector<W> want = reset_writes(false, true);
  append(want, {{kMetaBoot, 1}, {kGarten, 0}, {0xE350, kRange1}, {0xE358, 0}, {0xE360, 0}, {0xE368, kRange4}, {kAceCtrl, 0x78FF2},
                {0xE140, 0}, {0xE148, kCatalogue >> 12}, {kSoftReset, 0}});
  CHECK(bank.regs.wrote_exactly(want));
  if (g_failed) bank.regs.dump_writes();
  CHECK(time.total_delay_us() == 6 && time.delay_count() == 2);
  CHECK(bank.regs.read_count(kSoftReset) == 6 && bank.regs.read_count(kMercer) == 6 && bank.regs.read_count(kSwift) == 2);
  CHECK(bank.regs.read_count(kTexas) == 2 && bank.regs.read_count(kSysBusSecure) == 1 && bank.regs.read_count(0xE140) == 1);
  CHECK(bank.regs.violations().empty());
}

void test_start_meta_slave_boot() {
  const PvrRogueVolcanicInfo info = core(30, 3, 408, 101);
  Bank bank(kHsv1Mrua);
  bank.regs.poke(kHsv1Mrua.datax, 0x80000000u);   // TXUXXRXRQ reads back DREADY
  FakeDriverTime time;
  VolcanicStartConfig config;
  config.info = &info;
  config.catalogue_physical = kCatalogue;
  config.meta_slave_boot = true;
  config.separate_interface_context = true;
  config.trusted_device = true;
  CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::None);
  std::vector<W> want = reset_writes(false, true);
  append(want, {{kMetaBoot, 0}, {kGarten, 0}, {0xE350, kRange1}, {0xE358, 0}, {0xE360, 0}, {0xE368, kRange4}, {kAceCtrl, 0x78FF2},
                {0xE140, 0}, {0xE148, kCatalogue >> 12}, {0xE140, 7}, {0xE148, kCatalogue >> 12}, {kSoftReset, 0},
                // The slave port of HSV 1 MRUA cores: address to 0x3080, data to 0x3040 (section 6, the run-time path's registers).
                {0x3080, 0x04830030}, {0x3040, 0x4},
                {0x3080, 0x0480FFF0}, {0x3040, 0xC0000000}, {0x3080, 0x0480FFF8}, {0x3040, 0x5}, {0x3080, 0x0480FFF8 | 1},
                {0x3080, 0x048000E8}, {0x3040, 0x80},
                {0x3080, 0x04800000}, {0x3040, 1},
                {kSysBusSecure, 1}});
  CHECK(bank.regs.wrote_exactly(want));
  if (g_failed) bank.regs.dump_writes();
  CHECK(bank.regs.violations().empty());

  // The slave port never ready: every unit back in reset, the error returned.
  Bank stuck(kHsv1Mrua);
  stuck.regs.poke(kHsv1Mrua.ctrl1, 0);
  FakeDriverTime t2;
  CHECK(start_volcanic(stuck.regs, t2, config) == VolcanicError::SlavePortTimeout);
  CHECK(stuck.regs.writes().back().offset == kSoftReset && stuck.regs.writes().back().value == kResetAll);
  CHECK(t2.now_us() >= kPollTimeoutUs);

  // DREADY never set: 1000 reads, then the core register error.
  Bank slow(kHsv1Mrua);
  FakeDriverTime t3;
  CHECK(start_volcanic(slow.regs, t3, config) == VolcanicError::SlaveRegisterTimeout);
  CHECK(slow.regs.read_count(kHsv1Mrua.datax) == 1000);
  CHECK(slow.regs.writes().back().value == kResetAll);
}

void test_start_riscv_ecc() {
  const PvrRogueVolcanicInfo info = core(35, 3, 408, 35);   // RISC-V, HSV 1, ECC RAMs, multicore, power-island version 2
  Bank bank(kHsv1Mrua);
  FakeDriverTime time;
  VolcanicStartConfig config;
  config.info = &info;
  config.catalogue_physical = kCatalogue;
  config.code_gpu_address = kCode;
  CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::None);
  std::vector<W> want = reset_writes(true, true);
  append(want, {{kClk0, kClk0On}, {kClk1, kClk1On}, {kClk2, 0x55555555}, {kRamKick, 0xFF}, {kClk0, kClk0Auto}, {kClk1, kClk1Auto}, {kClk2, 0xAAAAAAAA},
                {kEventReduce, 0x4001}, {kEventEnable, 0x4000},
                {kResetVector, 0x30000000}, {kNmiVector, 0x30001000}, {0x7038, 0x120000E1C0000000ull}, {0x7070, 0x220000E1C0000000ull}, {kGarten, 0},
                {0xE350, kRange1}, {0xE358, 0}, {0xE360, 0}, {0xE368, kRange4}, {kAceCtrl, 0x78FF2}, {0xE140, 0}, {0xE148, kCatalogue >> 12},
                {kSoftReset, 0}, {0x93C0, 1}, {kFwcoreBoot, 1}});
  CHECK(bank.regs.wrote_exactly(want));
  if (g_failed) bank.regs.dump_writes();
  CHECK(remap(kCode, true) == 0x120000E1C0000000ull && remap(kCode, false) == 0x220000E1C0000000ull);
  CHECK(time.total_delay_us() == 9 && time.delay_count() == 3);
  CHECK(bank.regs.violations().empty());

  // JONES_RAM_STATUS never reports the kicked RAMs: RamInitTimeout after 1 s, every unit back in reset.
  Bank stuck(kHsv1Mrua);
  stuck.regs.poke(kRamStatus, 0x7F);
  FakeDriverTime t2;
  CHECK(start_volcanic(stuck.regs, t2, config) == VolcanicError::RamInitTimeout);
  CHECK(stuck.regs.writes().back().offset == kSoftReset && stuck.regs.writes().back().value == kResetAll);
  CHECK(stuck.regs.writes_to(kFwcoreBoot).size() == 1);   // the core is never booted
}

void test_start_riscv_lockstep() {
  const PvrRogueVolcanicInfo info = core(72, 2, 408, 4039);   // RISC-V lockstep, page-table parity, ECC, HSV 4, PIPEDM 2, power-island version 6
  Bank bank(kHsv4);
  FakeDriverTime time;
  VolcanicStartConfig config;
  config.info = &info;
  config.catalogue_physical = kCatalogue;
  config.code_gpu_address = kCode;
  config.trusted_device = true;   // step 20 applies to HSV 1 only
  CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::None);
  std::vector<W> want = reset_writes(true, true, true);
  append(want, {{kClk0, kClk0OnPipe}, {kClk1, kClk1On}, {kClk2, 0x55555555}, {kRamKick, 0xF7}, {kClk0, kClk0AutoPipe}, {kClk1, kClk1Auto},
                {kClk2, 0xAAAAAAAA}, {kEventReduce, 0x4001}, {kEventEnable, 0x4000}, {kMmuPtParityEnable, ~0ull},
                {kResetVector, 0x30000000}, {kNmiVector, 0x30001000}, {0xF4018, 0x120000E1C0000000ull}, {0xF4050, 0x220000E1C0000000ull}, {kGarten, 0},
                {0xE350, kRange1}, {0xE358, 0}, {0xE360, 0}, {0xE368, kRange4}, {kAceCtrl, 0x78FF2}, {0xF0000, 0}, {0xF0008, kCatalogue >> 12},
                {kSoftReset, 0}, {0xF93C0, 1}, {kFwcoreBoot, 1}});
  CHECK(bank.regs.wrote_exactly(want));
  if (g_failed) bank.regs.dump_writes();
  CHECK(bank.regs.violations().empty());
}

void test_start_sixteen_osids() {
  const PvrRogueVolcanicInfo info = core(76, 2, 16162, 1000);   // RISC-V, HSV 6, 16 OS IDs: everything in the bank at 0x1F0000
  Bank bank(kOsid16);
  FakeDriverTime time;
  VolcanicStartConfig config;
  config.info = &info;
  config.catalogue_physical = kCatalogue;
  config.code_gpu_address = kCode;
  config.default_page_code = 2;   // a 64 KiB host
  config.non4k_page_code = 2;
  CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::None);
  std::vector<W> want = reset_writes(true, true);
  append(want, {{kResetVector, 0x30000000}, {kNmiVector, 0x30001000}, {0x1F4018, 0x120000E1C0000000ull}, {0x1F4050, 0x220000E1C0000000ull}, {kGarten, 0},
                {0x1FE350, 2ull << 38}, {0x1FE358, 2ull << 38}, {0x1FE360, 2ull << 38}, {0x1FE368, kRange4 | (2ull << 38)}, {kAceCtrl, 0x78FF2},
                {0x1F0000, 0}, {0x1F0008, kCatalogue >> 12}, {kSoftReset, 0}, {0x1F93C0, 1}, {kFwcoreBoot, 1}});
  CHECK(bank.regs.wrote_exactly(want));
  if (g_failed) bank.regs.dump_writes();
  CHECK(bank.regs.violations().empty());
}

void test_start_27x() {
  const PvrRogueVolcanicInfo info = core(27, 7, 254, 2);   // META, no MRUA, no Albiorix (32-bit Swift), MMU 3 (no page-size ranges)
  Bank bank(kHsv1NoMrua, false);
  FakeDriverTime time;
  VolcanicStartConfig config;
  config.info = &info;
  config.catalogue_physical = kCatalogue;
  config.default_page_code = 9;   // no range registers on MMU 3: the code is not used and not checked
  CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::None);
  std::vector<W> want = reset_writes(false, false);
  append(want, {{kMetaBoot, 1}, {kGarten, 0}, {kAceCtrl, 0x78FF2}, {0xE140, 0}, {0xE148, kCatalogue >> 12}, {kSoftReset, 0}});
  CHECK(bank.regs.wrote_exactly(want));
  if (g_failed) bank.regs.dump_writes();
  CHECK(bank.regs.violations().empty());
}

void test_start_refusals() {
  const PvrRogueVolcanicInfo riscv = core(35, 3, 408, 35);
  const PvrRogueVolcanicInfo meta = core(30, 3, 408, 101);
  struct Case { const PvrRogueVolcanicInfo* info; uint64_t catalogue, code; bool slave; uint32_t page; };
  const Case cases[] = {
      {nullptr, kCatalogue, kCode, false, 0},
      {&meta, 0, 0, false, 0},
      {&meta, kCatalogue | 0x800, 0, false, 0},
      {&meta, 1ull << 40, 0, false, 0},
      {&riscv, kCatalogue, 0, false, 0},
      {&riscv, kCatalogue, kCode | 4, false, 0},
      {&riscv, kCatalogue, 1ull << 40, false, 0},
      {&riscv, kCatalogue, kCode, true, 0},   // slave boot is META only
      {&meta, kCatalogue, 0, false, 6},       // page-size code out of range on an MMU 4 core
  };
  for (const Case& c : cases) {
    Bank bank(kHsv1Mrua);
    FakeDriverTime time;
    VolcanicStartConfig config;
    config.info = c.info;
    config.catalogue_physical = c.catalogue;
    config.code_gpu_address = c.code;
    config.meta_slave_boot = c.slave;
    config.default_page_code = c.page;
    CHECK(start_volcanic(bank.regs, time, config) == VolcanicError::BadConfig);
    CHECK(bank.regs.write_count() == 0);
  }
  CHECK(strcmp(volcanic_error_name(VolcanicError::RamInitTimeout), "ECC RAM initialisation timeout") == 0);
}

void test_idle_masks() {
  CHECK(volcanic_jones_idle_mask(core(30, 3, 408, 101)) == 0x0FEFF);   // no ray tracing: without AXI2IMG, SI_AXI2IMG, RCE, ASC
  CHECK(volcanic_jones_idle_mask(core(38, 6, 2448, 402)) == 0x6FEFF);  // RAY_TRACING_ARCH 3 keeps RCE and ASC
  CHECK(volcanic_jones_idle_mask(core(71, 2, 408, 1013)) == 0x0FEDF);  // BRN74812: without IPP
  CHECK(volcanic_jones_idle_mask(core(71, 2, 2448, 1212)) == 0x6FEDF);
}

void test_stop() {
  // META: OS 0's pending interrupt acknowledged, the polls without and then with GARTEN, the thread-1 DM_ASSOC registers.
  {
    const PvrRogueVolcanicInfo info = core(30, 3, 408, 101);
    Bank bank(kHsv1Mrua);
    bank.regs.poke(kIrqStatus, 0x3);
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::None);
    CHECK(bank.regs.wrote_exactly({{kIrqClear, 3}, {kInt0, 0}, {kBg0, 0}, {kInt1, 0}, {kBg1, 0}, {0x3080, 0x04820500 | 1}}));
    if (g_failed) bank.regs.dump_writes();
    CHECK(bank.regs.read_count(kJonesIdle) == 3 && bank.regs.read_count(kSlcIdle) == 2);
    CHECK(bank.regs.read_count(kSlcStatus1) == 1 && bank.regs.read_count(kSlcStatus2) == 1 && bank.regs.read_count(kIrqStatus) == 2);
    CHECK(bank.regs.violations().empty());
  }
  // META halted at its breakpoint (TxVECINT_BHALT non-zero): the last JONES_IDLE poll is skipped.
  {
    const PvrRogueVolcanicInfo info = core(30, 3, 408, 101);
    Bank bank(kHsv1Mrua);
    bank.regs.poke(kHsv1Mrua.datax, 1);
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::None);
    CHECK(bank.regs.read_count(kJonesIdle) == 2);
    CHECK(bank.regs.writes_to(kIrqClear).empty());   // no interrupt pending
  }
  // RISC-V: no thread-1 registers, the processor poll always.
  {
    const PvrRogueVolcanicInfo info = core(71, 2, 408, 1013);
    Bank bank(kHsv4);
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::None);
    CHECK(bank.regs.wrote_exactly({{kInt0, 0}, {kBg0, 0}}));
    CHECK(bank.regs.read_count(kJonesIdle) == 3);
  }
  // Each poll timing out: the busy unit only (GARTEN and SOCIF busy do not matter before step 8).
  const PvrRogueVolcanicInfo info = core(71, 2, 408, 1013);
  {
    Bank bank(kHsv4);
    bank.regs.poke(kJonesIdle, 0xFFEFF & ~(1u << 9) & ~(1u << 7) & ~(1u << 5));   // IPP busy is ignored on BRN74812 cores
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::JonesBusy);   // GARTEN busy fails only the last poll
    CHECK(bank.regs.read_count(kSlcIdle) == 2 && bank.regs.read_count(kSlcStatus1) == 1);
  }
  {
    Bank bank(kHsv4);
    bank.regs.poke(kJonesIdle, 0xFFEFF & ~(1u << 3));   // PM busy
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::JonesBusy);
    CHECK(bank.regs.read_count(kSlcIdle) == 0 && time.now_us() >= kPollTimeoutUs);
  }
  {
    Bank bank(kHsv4);
    bank.regs.poke(kSlcIdle, 0x1FFFFF & ~(1u << 4));   // a cache bank busy
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::SlcBusy);
    Bank fine(kHsv4);
    fine.regs.poke(kSlcIdle, 0xFFF);   // ACE converters, OWDB and FBCDC_ARB are not waited for
    CHECK(stop_volcanic(fine.regs, time, info) == VolcanicError::None);
  }
  for (uint64_t status : {kSlcStatus1, kSlcStatus2}) {
    Bank bank(kHsv4);
    bank.regs.poke(status, 1ull << 30);   // one write outstanding
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, info) == VolcanicError::SlcTrafficPending);
    Bank counters(kHsv4);
    counters.regs.poke(status, 0xFFFFull << 48);   // XBAR timeouts / the SLC size field are not traffic
    CHECK(stop_volcanic(counters.regs, time, info) == VolcanicError::None);
  }
  {
    Bank bank(kHsv1Mrua);
    bank.regs.poke(kHsv1Mrua.ctrl1, 0);
    FakeDriverTime time;
    CHECK(stop_volcanic(bank.regs, time, core(30, 3, 408, 101)) == VolcanicError::SlavePortTimeout);
  }
}

void test_interrupts() {
  CHECK(volcanic_safety_event_mask(core(30, 3, 408, 101)) == 0);
  CHECK(!volcanic_handles_safety_events(core(30, 3, 408, 101)));
  CHECK(volcanic_safety_event_mask(core(35, 3, 408, 35)) == ((1u << 19) | (1u << 14)));   // watchdog with PIPEDM 0, ECC RAMs
  CHECK(volcanic_safety_event_mask(core(72, 2, 408, 4039)) == ((1u << 18) | (1u << 14)));  // watchdog with PIPEDM 2, lockstep
  CHECK(volcanic_handles_safety_events(core(35, 3, 408, 35)) && volcanic_handles_safety_events(core(72, 2, 408, 4039)));

  const PvrRogueVolcanicInfo ecc = core(35, 3, 408, 35);
  {
    Bank bank(kHsv1Mrua);
    VolcanicInterrupt irq = volcanic_interrupt(bank.regs, ecc);
    CHECK(!irq.ours && !irq.firmware && irq.safety_events == 0);
    bank.regs.poke(kIrqStatus, 1);
    bank.regs.poke(kEventStatus, 0xFFFFFFFF);
    irq = volcanic_interrupt(bank.regs, ecc);
    CHECK(irq.ours && irq.firmware && irq.safety_events == ((1u << 19) | (1u << 14)));
    CHECK(bank.regs.writes_to(kIrqClear).size() == 1 && bank.regs.writes_to(kIrqClear)[0] == 1);
    bank.regs.poke(kIrqStatus, 0);
    bank.regs.poke(kEventStatus, 1u << 14);
    irq = volcanic_interrupt(bank.regs, ecc);
    CHECK(irq.ours && !irq.firmware && irq.safety_events == (1u << 14));
  }
  {
    // OS 1's bank, 0x10000 up; an OS the core does not have is not read.
    Bank bank(kHsv1Mrua);
    bank.regs.poke(kIrqStatus + 0x10000, 2);
    const VolcanicInterrupt irq = volcanic_interrupt(bank.regs, core(30, 3, 408, 101), 1);
    CHECK(irq.ours && irq.firmware && bank.regs.writes_to(kIrqClear + 0x10000).size() == 1 && bank.regs.writes_to(kIrqClear + 0x10000)[0] == 2);
    CHECK(bank.regs.read_count(kEventStatus) == 0);   // no host safety events on this core
    bank.regs.clear_log();
    CHECK(!volcanic_interrupt(bank.regs, core(30, 3, 408, 101), 8).ours && bank.regs.accesses().empty());
  }

  // Safety decode (section 14 "Handling").
  struct Case { uint32_t pending, status; uint64_t parity; bool powered; VolcanicResetReason want; };
  const Case cases[] = {
      {1u << 14, 1u << 0, 0, true, VolcanicResetReason::FwEccErr},           // MMU detect
      {1u << 14, 1u << 16, 0, true, VolcanicResetReason::FwEccOk},           // MMU corrected
      {1u << 14, (1u << 16) | (1u << 1), 0, true, VolcanicResetReason::FwEccErr},
      {1u << 14, (1u << 2) | (1u << 17), 0, true, VolcanicResetReason::FwEccErr},   // an uncorrected error earlier keeps its reason
      {1u << 14, 1u << 3, 0, true, VolcanicResetReason::DclsErr},
      {1u << 14, 1u << 4, 0, true, VolcanicResetReason::FwParityErr},
      {1u << 14, 1u << 5, 0xF0, true, VolcanicResetReason::FwPteParityErr},
      {1u << 14, (1u << 5) | (1u << 6), 0x1, true, VolcanicResetReason::FwEccErr},  // the last one found wins
      {1u << 14, 1u << 19, 0, true, VolcanicResetReason::FwEccOk},           // SLC_CHEST_CORRECT is seen as position 3's twin
      {1u << 19, 0, 0, true, VolcanicResetReason::FwWatchdog},
      {1u << 19, 0, 0, false, VolcanicResetReason::None},                    // the firmware is OFF
      {(1u << 19) | (1u << 14), 1u << 3, 0, true, VolcanicResetReason::FwWatchdog},  // the watchdog overrides lockstep
      {(1u << 19) | (1u << 14), 1u << 0, 0, true, VolcanicResetReason::FwEccErr},    // but not an ECC error
      {(1u << 19) | (1u << 14), 1u << 5, 0, true, VolcanicResetReason::FwPteParityErr},
      {1u << 18, 0, 0, true, VolcanicResetReason::None},                     // not a safety bit on a PIPEDM 0 core
  };
  for (const Case& c : cases) {
    Bank bank(kHsv1Mrua);
    bank.regs.poke(kFaultFwStatus, c.status);
    bank.regs.poke(kMmuPtParityStatus, c.parity);
    const VolcanicResetReason got = volcanic_handle_safety_events(bank.regs, ecc, c.pending, c.powered);
    CHECK(got == c.want);
    if (got != c.want) printf("  pending %x status %x: %s\n", c.pending, c.status, volcanic_reset_reason_name(got));
    const uint32_t handled = c.pending & ((1u << 19) | (1u << 14));
    if (handled) {
      CHECK(bank.regs.writes_to(kEventClear).size() == 1 && bank.regs.writes_to(kEventClear)[0] == handled);
    } else {
      CHECK(bank.regs.write_count() == 0);
    }
    if (handled & (1u << 14)) {
      CHECK(bank.regs.writes_to(kFaultFwClear).size() == 1 && bank.regs.writes_to(kFaultFwClear)[0] == c.status);
    } else {
      CHECK(bank.regs.writes_to(kFaultFwClear).empty());
    }
    const bool pte = (handled & (1u << 14)) && (c.status & (1u << 5));
    CHECK(bank.regs.writes_to(kMmuPtParityClear).size() == (pte ? 1u : 0u));
    if (pte) CHECK(bank.regs.writes_to(kMmuPtParityClear)[0] == c.parity);
    CHECK(bank.regs.violations().empty());
  }
  // The watchdog bit of a PIPEDM 2 core is bit 18.
  Bank bank(kHsv4);
  CHECK(volcanic_handle_safety_events(bank.regs, core(72, 2, 408, 4039), 1u << 18, true) == VolcanicResetReason::FwWatchdog);
  CHECK(strcmp(volcanic_reset_reason_name(VolcanicResetReason::DclsErr), "lockstep mismatch") == 0);
}

}  // namespace

int main() {
  test_tables();
  test_identify();
  test_firmware_names();
  test_copies();
  test_page_size_ranges();
  test_start_meta_master();
  test_start_meta_slave_boot();
  test_start_riscv_ecc();
  test_start_riscv_lockstep();
  test_start_sixteen_osids();
  test_start_27x();
  test_start_refusals();
  test_idle_masks();
  test_stop();
  test_interrupts();
  if (g_failed) {
    printf("PvrRogueVolcanicTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueVolcanicTest: all passed\n");
  return 0;
}
