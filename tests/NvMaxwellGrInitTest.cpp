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

// The PGRAPH init of the Maxwell/Pascal unit against section 7.9 of docs/Hardware/Nvidia/MaxwellPascal.md: the exact write sequence of the
// dGPU steps 2-22 on GM204, GM107, GP100, GP104 and GP107 (with the 50 ms GR reset first), the GM20B order, the VBIOS P0260 table (step 6)
// with truncation and bit-flip runs, the GM107 init script of step 11 with 0x619444 kept, the FECS exception values of step 14, the ZBC
// defaults of step 23, and the failure paths (missing inputs write nothing, idle and scrub timeouts, a dead GPU, GP10B unsupported).
//
// Assumptions of this model: BAR0 is plain storage (reads 0 until written, so PGRAPH reads idle and the scrub bits read clear unless a
// test pokes them); the VBIOS images are built with tests/FakeNvVbiosImage.hpp from the BIT layout of VideoBios.md and the P table layouts
// of 7.9 steps 6 and 11; no real VBIOS was available.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using nvmaxtest::chip;
using nvvbiostest::VbiosBuilder;
using W = drivertest::RegisterModel::Write;

namespace {

constexpr uint32_t kRomSize = 0x2000, kBitAt = 0x100, kPData = 0x200, kP0260At = 0x400, kScriptTableAt = 0x500, kScriptAt = 0x600;
constexpr uint32_t kC0 = 0x11110000, kC1 = 0x22220000, kX0 = 0xa0, kX1 = 0xa1, kX2 = 0xa2;

struct Vbios {
  VbiosBuilder b{kRomSize};
  NvVbiosRom rom;
  NvVbiosBit bit;
  // A 'P' version 2 token of `length` bytes; P0260 with two entries and three extras; the GM107 script table and script.
  explicit Vbios(uint16_t length = 0x64, bool script = true) {
    b.image(0, kRomSize / 512, kImageTypePcAt, true);
    b.bit(kBitAt, {{'P', 2, length, kPData}});
    b.u32(kPData + kBitPP0260Field, kP0260At);
    b.bytes(kP0260At, {0x10, 4, 2, 3});
    b.u32(kP0260At + 4, kC0);
    b.u32(kP0260At + 8, kC1);
    b.u32(kP0260At + 12, kX0);
    b.u32(kP0260At + 16, kX1);
    b.u32(kP0260At + 20, kX2);
    if (script) {
      b.u32(kPData + kBitPGrScriptField, kScriptTableAt);
      b.bytes(kScriptTableAt, {0x20, 8, 0, 0});
      b.u32(kScriptTableAt + 4, kScriptAt);
      // ZM_REG 0x619444 = 5; ZM_REG 0x003000 = 1; DONE
      b.bytes(kScriptAt, {0x7a, 0x44, 0x94, 0x61, 0x00, 0x05, 0x00, 0x00, 0x00, 0x7a, 0x00, 0x30, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x71});
    }
  }
  bool open() { return rom.open(b.view()) == NvVbiosRomStatus::Ok && bit.open(rom) == NvVbiosBitStatus::Ok; }
};

NvMaxwellGrTopology topology(const NvMaxwellChip& c) {
  NvMaxwellGrTopology t;
  t.gpc_nr = 2;
  t.rop_nr = 2;
  t.ppc_nr = c.ppc_per_gpc;
  t.tpc_nr[0] = 3;
  t.tpc_nr[1] = 2;
  t.tpc_max = 3;
  t.tpc_total = 5;
  t.ppc_tpc_mask[0][0] = 0x7;
  t.ppc_tpc_mask[1][0] = 0x3;
  t.ppc_tpc_nr[0][0] = 3;
  t.ppc_tpc_nr[1][0] = 2;
  t.ppc_tpc_min = 2;
  t.ppc_tpc_max = 3;
  t.pes_mask[0] = 0x1;
  t.pes_mask[1] = 0x3;
  if (nvmaxwell_gr_build_maps(c, &t) != NvMaxwellStatus::Ok) {
    printf("test set-up: build_maps failed\n");
    ++nvmaxtest::g_failed;
  }
  return t;
}

const NvMaxwellGrListEntry kNonctx[] = {{0x406100, 0x11, 2, 4, 0}, {0x41a800, 0x22, 1, 4, 0}};

struct Rig {
  explicit Rig(uint16_t chipset) : c(chip(chipset)), topo(topology(c)), zbc(c) {
    bar0.poke(reg::kPmcBoot0, nvmaxtest::boot0(chipset));
    bar0.poke(0x100c80, 0x12345678);
    bar0.poke(0x100cc4, 0x00040000);
    bar0.poke(0x100cc8, 0x0000abcd);
    bar0.poke(0x100ccc, 0x0000beef);
    bar0.poke(0x100800, 4);
    bar0.poke(0x100804, 3);
    bar0.poke(reg::kRingEnumLtc, 0x13);
    bar0.poke(reg::kRingEnumFbp, 0x2);
    bar0.poke(0x619444, 0x1234);
    in.topology = &topo;
    in.scratch = &scratch;
    in.zbc = &zbc;
    in.gr_engine = 0;
    if (c.gr != NvMaxwellGr::Gm107) in.nonctx = ArrayView<const NvMaxwellGrListEntry>(kNonctx);
    else {
      in.gm107_debug_write = 0x1000u;
      in.gm107_debug_read = 0x1001u;
    }
  }
  bool with_vbios(Vbios& v) {
    if (!v.open()) return false;
    in.rom = &v.rom;
    in.bit = &v.bit;
    env.rom = &v.rom;
    env.bar0 = &bar0;
    env.time = &time;
    env.vga = &vga;
    env.chipset = c.chipset;
    env.bios_major = 0x82;
    in.scripts = &env;
    return true;
  }
  NvMaxwellChip c;
  NvMaxwellGrTopology topo;
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  NvMaxwellRegWrites scratch;
  NvMaxwellZbc zbc;
  NvVbiosVga vga{bar0, 0x117};
  NvVbiosScriptEnvironment env;
  NvMaxwellGrInitInputs in;
};

void add_list(std::vector<W>& w, ArrayView<const NvMaxwellGrListEntry> list) {
  for (const NvMaxwellGrListEntry& e : list)
    for (uint32_t i = 0; i < e.count; ++i) w.push_back({e.address + i * uint32_t{e.stride}, e.value});
}
void add_zcull(std::vector<W>& w, const NvMaxwellChip& c, const NvMaxwellGrTopology& t) {
  static NvMaxwellRegWrites z;
  CHECK(nvmaxwell_gr_zcull(c, t, &z) == NvMaxwellStatus::Ok);
  for (const NvMaxwellRegWrite& x : z.view()) w.push_back({x.offset, x.value});
}
void add_p0260(std::vector<W>& w) {
  w.push_back({0x419ed8, kC0});
  for (uint32_t x : {kX0, kX1, kX2}) w.push_back({0x419ee0, x});
  w.push_back({0x419ad0, kC1});
  for (uint32_t x : {kX0, kX1, kX2}) w.push_back({0x419ad4, x});
}

// A masked write on plain storage: the register keeps what an earlier write in `w` left in the other bits.
void masked(std::vector<W>& w, uint32_t offset, uint32_t mask, uint32_t value) {
  uint64_t old = 0;
  for (const W& x : w)
    if (x.offset == offset) old = x.value;
  w.push_back({offset, (old & ~uint64_t{mask}) | (value & mask)});
}

// The writes of steps 2-22 as section 7.9 lists them, for a dGPU (the ZBC tables follow).
std::vector<W> dgpu_expected(const NvMaxwellChip& c, const NvMaxwellGrTopology& t, bool nouveau, bool p0260) {
  std::vector<W> w;
  const bool gm107 = c.gr == NvMaxwellGr::Gm107;
  masked(w, 0x400500, 0x10001, 0);
  if (gm107) {
    w.insert(w.end(), {{0x418880, 0}, {0x418890, 0}, {0x418894, 0}, {0x4188b4, 0x1000}, {0x4188b8, 0x1001}});
    add_list(w, ArrayView<const NvMaxwellGrListEntry>(kNvMaxwellGm107GrInit));
  } else {
    w.insert(w.end(), {{0x418880, 0x12345678 & 0xf0001fff}, {0x418890, 0}, {0x418894, 0}, {0x4188b4, 0xabcd}, {0x4188b8, 0xbeef},
                       {0x4188b0, 0x00040000}});
    add_list(w, ArrayView<const NvMaxwellGrListEntry>(kNonctx));
  }
  if (p0260) add_p0260(w);
  masked(w, 0x503018, 1, 1);
  add_zcull(w, c, t);
  w.push_back({0x4188ac, 4});
  if (!gm107) w.push_back({0x41833c, 3});
  const uint32_t fbps = gm107 ? 2 : c.is_pascal() ? 3 : 0x13;
  masked(w, 0x408850, 0xf, fbps);
  masked(w, 0x408958, 0xf, fbps);
  if (gm107) {
    w.insert(w.end(), {{0x619444, 5}, {0x003000, 1}});
    if (c.has_display()) w.push_back({0x619444, 0x1234});   // restored around the script
  }
  if (c.gr == NvMaxwellGr::Gp102 || c.gr == NvMaxwellGr::Gp104 || c.gr == NvMaxwellGr::Gp107 || c.gr == NvMaxwellGr::Gp108)
    w.push_back({0x4181d0, 0x31});
  w.insert(w.end(), {{0x400500, 0x00010001}, {0x400100, 0xffffffff}, {0x40013c, 0xffffffff}, {0x400124, 2}});
  w.push_back({0x409c24, c.is_pascal() ? 0x000e0002u : nouveau ? 0x000e0001u : 0x000e0000u});
  if (!gm107) {
    w.push_back({0x405848, 0xc0000000});
    masked(w, 0x40584c, 1, 1);
  }
  w.insert(w.end(), {{0x404000, 0xc0000000}, {0x404600, 0xc0000000}, {0x408030, 0xc0000000}, {0x406018, 0xc0000000},
                     {0x404490, 0xc0000000}, {0x407020, 0x40000000}, {0x405840, 0xc0000000}, {0x405844, 0x00ffffff}});
  masked(w, 0x419cc0, 8, 8);
  if (c.gr == NvMaxwellGr::Gp100) masked(w, 0x419c9c, 0x30000, 0x30000);
  for (uint32_t g = 0; g < t.gpc_nr; ++g)
    for (uint32_t p = 0; p < t.ppc_nr; ++p)
      if (t.ppc_tpc_mask[g][p]) w.push_back({0x503000 + 0x8000 * g + 0x200 * p + 0x38, 0xc0000000});
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    const uint32_t gpc = 0x500000 + 0x8000 * g;
    w.insert(w.end(), {{gpc + 0x420, 0xc0000000}, {gpc + 0x900, 0xc0000000}, {gpc + 0x1028, 0xc0000000}, {gpc + 0x824, 0xc0000000}});
    for (uint32_t tpc = 0; tpc < t.tpc_nr[g]; ++tpc) {
      const uint32_t b = 0x504000 + 0x8000 * g + 0x800 * tpc;
      w.insert(w.end(), {{b + 0x508, 0xffffffff}, {b + 0x50c, 0xffffffff}, {b + 0x224, 0xc0000000}, {b + 0x084, 0xc0000000},
                         {b + 0x430, 0xc0000000}, {b + 0x644, 0x00dffffe}, {b + 0x64c, c.is_pascal() ? 0x105u : 0x5u}});
    }
    w.insert(w.end(), {{gpc + 0x2c90, 0xffffffff}, {gpc + 0x2c94, 0xffffffff}});
  }
  for (uint32_t u = 0; u < t.rop_nr; ++u) {
    const uint32_t r = 0x410000 + 0x400 * u;
    w.insert(w.end(), {{r + 0x144, 0x40000000}, {r + 0x070, 0x40000000}, {r + 0x204, 0xffffffff}, {r + 0x208, 0xffffffff}});
  }
  for (uint32_t o : {0x400108u, 0x400138u, 0x400118u, 0x400130u, 0x40011cu, 0x400134u}) w.push_back({o, 0xffffffff});
  if (!c.is_pascal()) w.push_back({0x400054, 0x2c350f63});
  return w;
}

bool starts_with(const nvmaxtest::Bar0& bar0, const std::vector<W>& wanted, uint64_t from = 0) {
  const std::vector<W> all = bar0.writes();
  if (all.size() < from + wanted.size()) {
    printf("  only %zu writes, %zu wanted\n", all.size() - from, wanted.size());
    return false;
  }
  for (uint64_t i = 0; i < wanted.size(); ++i) {
    if (all[from + i].offset != wanted[i].offset || all[from + i].value != wanted[i].value) {
      printf("  write %llu: 0x%llx = 0x%llx, wanted 0x%llx = 0x%llx\n", (unsigned long long)i, (unsigned long long)all[from + i].offset,
             (unsigned long long)all[from + i].value, (unsigned long long)wanted[i].offset, (unsigned long long)wanted[i].value);
      return false;
    }
  }
  return true;
}

// The ZBC defaults follow the sequence: four colours and two depths in the manager, and writes after the sequence.
void check_zbc(Rig& r, const NvMaxwellGrInitReport& report, size_t sequence_writes) {
  CHECK(report.zbc_defaults_added);
  CHECK_EQ(r.zbc.used(NvMaxwellZbcKind::Color), 4u);
  CHECK_EQ(r.zbc.used(NvMaxwellZbcKind::Depth), 2u);
  CHECK(r.bar0.write_count() > sequence_writes);
}

void test_dgpu(uint16_t chipset, bool nouveau) {
  Rig r(chipset);
  Vbios v;
  const bool vbios = r.c.gr == NvMaxwellGr::Gm107 || r.c.gr == NvMaxwellGr::Gm200;
  if (vbios) CHECK(r.with_vbios(v));
  r.in.nouveau_firmware = nouveau;
  NvMaxwellGrInitReport report;
  CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::Ok);
  const std::vector<W> want = dgpu_expected(r.c, r.topo, nouveau, vbios);
  if (!starts_with(r.bar0, want)) {
    printf("FAILED sequence of chipset 0x%x\n", chipset);
    ++nvmaxtest::g_failed;
  }
  check_zbc(r, report, want.size());
  CHECK_EQ(report.p0260.present, vbios);
  if (vbios) {
    CHECK_EQ(report.p0260.entries, 2u);
    CHECK_EQ(report.p0260.extra_count(), 3u);
  }
  CHECK_EQ(report.script_ran, r.c.gr == NvMaxwellGr::Gm107);
  CHECK(r.bar0.violations().empty());
  // Done again on the same manager: the defaults are not added twice, the tables are reloaded.
  r.bar0.clear_log();
  CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::Ok);
  CHECK(!report.zbc_defaults_added);
  CHECK_EQ(r.zbc.used(NvMaxwellZbcKind::Color), 4u);
}

void test_gp107_reset_first() {
  Rig r(0x137);
  r.bar0.poke(reg::kPmcEnable, 0xffffffff);
  NvMaxwellGrInitReport report;
  CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::Ok);
  // The GR bit (12) goes off and on again, 50 ms apart, before 0x400500 is touched.
  const auto all = r.bar0.writes();
  CHECK(all.size() > 2);
  CHECK(all[0].offset == reg::kPmcEnable && (all[0].value & 0x1000) == 0);
  CHECK(all[1].offset == reg::kPmcEnable && (all[1].value & 0x1000) != 0);
  CHECK(r.time.total_delay_us() >= 50'000);
  CHECK(starts_with(r.bar0, dgpu_expected(r.c, r.topo, false, false), 2));
}

void test_gm20b() {
  Rig r(0x12b);
  NvMaxwellGrInitReport report;
  CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::Ok);
  std::vector<W> w;
  w.push_back({0x40802c, 1});
  add_list(w, ArrayView<const NvMaxwellGrListEntry>(kNonctx));
  w.insert(w.end(), {{0x418880, 0x12345678 & 0xf000187f}, {0x418890, 0}, {0x418894, 0}, {0x4188b0, 0x00040000}, {0x4188b4, 0xabcd},
                     {0x4188b8, 0xbeef}, {0x4188ac, 4}, {0x503018, 1}});
  add_zcull(w, r.c, r.topo);
  w.insert(w.end(), {{0x408850, 2}, {0x408958, 2}, {0x400500, 0x00010001}, {0x400100, 0xffffffff}, {0x40013c, 0xffffffff},
                     {0x409c24, 0x000f0000}, {0x404000, 0xc0000000}, {0x404600, 0xc0000000}, {0x419e44, 0x00dffffe},
                     {0x419e4c, 0x00000005}, {0x419d0c, 2}, {0x41ac94, 0x1f0000}});
  for (uint32_t o : {0x400108u, 0x400138u, 0x400118u, 0x400130u, 0x40011cu, 0x400134u}) w.push_back({o, 0xffffffff});
  CHECK(starts_with(r.bar0, w));
  check_zbc(r, report, w.size());
  CHECK_EQ(report.fecs_exceptions, 0x000f0000u);
  // The scrub waits: FECS, then GPCCS, 2 s each.
  for (uint32_t scrub : {0x40910cu, 0x41a10cu}) {
    Rig s(0x12b);
    s.bar0.poke(scrub, 0x2);
    CHECK(nvmaxwell_gr_init(s.c, s.bar0, s.time, s.in, &report) == NvMaxwellStatus::Timeout);
    CHECK(s.time.total_delay_us() >= 2'000'000);
    CHECK(s.bar0.writes_to(0x400500).empty());
  }
  // Nouveau's firmware does not run on GM20B.
  Rig n(0x12b);
  n.in.nouveau_firmware = true;
  CHECK(nvmaxwell_gr_init(n.c, n.bar0, n.time, n.in, &report) == NvMaxwellStatus::BadArgument);
  CHECK(n.bar0.writes().empty());
}

void test_p0260() {
  {
    Vbios v;
    CHECK(v.open());
    NvMaxwellP0260 t;
    CHECK(nvmaxwell_read_p0260(v.rom, v.bit, &t) == NvMaxwellStatus::Ok);
    CHECK(t.present);
    CHECK_EQ(t.version, 0x10u);
    CHECK_EQ(t.entries, 2u);
    CHECK_EQ(t.ignored, 0u);
    CHECK_EQ(t.control[0], kC0);
    CHECK_EQ(t.control[1], kC1);
    CHECK_EQ(t.extra_count(), 3u);
    nvmaxtest::Bar0 bar0;
    nvmaxwell_write_p0260(bar0, t);
    std::vector<W> w;
    add_p0260(w);
    CHECK(bar0.wrote_exactly(w));
  }
  {
    // Seven entries: five written, two counted; no extras.
    Vbios v;
    v.b.bytes(kP0260At, {0x10, 4, 7, 0});
    for (uint32_t e = 0; e < 7; ++e) v.b.u32(kP0260At + 4 + 4 * e, 0x100 + e);
    CHECK(v.open());
    NvMaxwellP0260 t;
    CHECK(nvmaxwell_read_p0260(v.rom, v.bit, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.entries, 5u);
    CHECK_EQ(t.ignored, 2u);
    CHECK_EQ(t.extra_count(), 0u);
    nvmaxtest::Bar0 bar0;
    nvmaxwell_write_p0260(bar0, t);
    CHECK(bar0.wrote_exactly({{0x419ed8, 0x100}, {0x419ad0, 0x101}, {0x419ae0, 0x102}, {0x419af0, 0x103}, {0x419af8, 0x104}}));
  }
  {
    // A longer header moves the entries.
    Vbios v;
    v.b.bytes(kP0260At, {0x10, 6, 1, 1});
    v.b.u32(kP0260At + 6, 0x77);
    v.b.u32(kP0260At + 10, 0x88);
    CHECK(v.open());
    NvMaxwellP0260 t;
    CHECK(nvmaxwell_read_p0260(v.rom, v.bit, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.control[0], 0x77u);
    nvmaxtest::Bar0 bar0;
    nvmaxwell_write_p0260(bar0, t);
    CHECK(bar0.wrote_exactly({{0x419ed8, 0x77}, {0x419ee0, 0x88}}));
  }
  {
    // No table: a short token, a pointer of 0, another version, no 'P' version 2.
    Vbios shorter(0x63);
    CHECK(shorter.open());
    NvMaxwellP0260 t;
    CHECK(nvmaxwell_read_p0260(shorter.rom, shorter.bit, &t) == NvMaxwellStatus::Ok);
    CHECK(!t.present);
    Vbios zero;
    zero.b.u32(kPData + kBitPP0260Field, 0);
    CHECK(zero.open());
    CHECK(nvmaxwell_read_p0260(zero.rom, zero.bit, &t) == NvMaxwellStatus::Ok);
    CHECK(!t.present);
    Vbios other;
    other.b.u8(kP0260At, 0x11);
    CHECK(other.open());
    CHECK(nvmaxwell_read_p0260(other.rom, other.bit, &t) == NvMaxwellStatus::Ok);
    CHECK(!t.present);
    CHECK_EQ(t.version, 0x11u);
    nvmaxtest::Bar0 bar0;
    nvmaxwell_write_p0260(bar0, t);
    CHECK(bar0.writes().empty());
    Vbios v1;
    v1.b.bit(kBitAt, {{'P', 1, 0x64, kPData}});
    CHECK(v1.open());
    CHECK(nvmaxwell_read_p0260(v1.rom, v1.bit, &t) == NvMaxwellStatus::Ok);
    CHECK(!t.present);
  }
  {
    // A header below 4 bytes, and a table past the image.
    Vbios v;
    v.b.u8(kP0260At + 1, 3);
    CHECK(v.open());
    NvMaxwellP0260 t;
    CHECK(nvmaxwell_read_p0260(v.rom, v.bit, &t) == NvMaxwellStatus::BadFirmware);
    CHECK(!t.present);
    Vbios past;
    past.b.u32(kPData + kBitPP0260Field, kRomSize - 12);   // 4 header bytes + 20 bytes of entries do not fit
    past.b.bytes(kRomSize - 12, {0x10, 4, 2, 3});
    CHECK(past.open());
    CHECK(nvmaxwell_read_p0260(past.rom, past.bit, &t) == NvMaxwellStatus::BadFirmware);
    CHECK(!t.present);
  }
  {
    // Truncation: the table at the end of the image with only its first k bytes inside; a cut table is BadFirmware, never a partial one.
    Vbios whole;
    CHECK(whole.open());
    const std::vector<uint8_t> table(whole.b.rom.begin() + kP0260At, whole.b.rom.begin() + kP0260At + 24);
    for (uint32_t k = 1; k <= 24; ++k) {
      Vbios v;
      const uint32_t at = kRomSize - k;
      v.b.u32(kPData + kBitPP0260Field, at);
      for (uint32_t i = 0; i < k; ++i) v.b.u8(at + i, table[i]);
      CHECK(v.b.rom.size() == kRomSize);
      CHECK(v.open());
      NvMaxwellP0260 t;
      const NvMaxwellStatus s = nvmaxwell_read_p0260(v.rom, v.bit, &t);
      if (k < 24) {
        CHECK(s == NvMaxwellStatus::BadFirmware);
        CHECK(!t.present);
      } else {
        CHECK(s == NvMaxwellStatus::Ok);
        CHECK(t.present && t.entries == 2 && t.extra_count() == 3);
      }
    }
  }
  {
    // Bit flips over the table: every result is consistent and the writes stay inside the five pairs.
    Vbios v;
    CHECK(v.open());
    for (uint32_t byte = kP0260At; byte < kP0260At + 24; ++byte) {
      for (uint32_t b = 0; b < 8; ++b) {
        VbiosBuilder flipped = v.b;
        flipped.rom[byte] ^= static_cast<uint8_t>(1u << b);
        NvVbiosRom rom;
        NvVbiosBit bit;
        CHECK(rom.open(flipped.view()) == NvVbiosRomStatus::Ok);
        CHECK(bit.open(rom) == NvVbiosBitStatus::Ok);
        NvMaxwellP0260 t;
        const NvMaxwellStatus s = nvmaxwell_read_p0260(rom, bit, &t);
        CHECK(s == NvMaxwellStatus::Ok || s == NvMaxwellStatus::BadFirmware);
        if (s != NvMaxwellStatus::Ok) CHECK(!t.present);
        CHECK(t.entries <= kP0260Pairs);
        nvmaxtest::Bar0 bar0;
        nvmaxwell_write_p0260(bar0, t);
        CHECK_EQ(bar0.write_count(), uint64_t{t.entries} * (1 + t.extra_count()));
        CHECK(bar0.violations().empty());
      }
    }
  }
}

void test_gr_script() {
  {
    Vbios v;
    CHECK(v.open());
    Optional<uint32_t> s;
    CHECK(nvmaxwell_read_gr_script(v.rom, v.bit, &s) == NvMaxwellStatus::Ok);
    CHECK(s.has_value() && s.value() == kScriptAt);
  }
  {
    // Another version, a header below 8, a script pointer of 0, a token shorter than 0x2c: no script.
    for (int variant = 0; variant < 4; ++variant) {
      Vbios v(variant == 3 ? 0x2b : 0x64);
      if (variant == 0) v.b.u8(kScriptTableAt, 0x21);
      if (variant == 1) v.b.u8(kScriptTableAt + 1, 7);
      if (variant == 2) v.b.u32(kScriptTableAt + 4, 0);
      CHECK(v.open());
      Optional<uint32_t> s = 5u;
      CHECK(nvmaxwell_read_gr_script(v.rom, v.bit, &s) == NvMaxwellStatus::Ok);
      CHECK(!s.has_value());
    }
  }
  {
    // A table past the image.
    Vbios v;
    v.b.u32(kPData + kBitPGrScriptField, kRomSize - 6);
    v.b.bytes(kRomSize - 6, {0x20, 8});
    CHECK(v.open());
    Optional<uint32_t> s;
    CHECK(nvmaxwell_read_gr_script(v.rom, v.bit, &s) == NvMaxwellStatus::BadFirmware);
  }
  {
    // A script that fails (an unknown opcode): the init stops with BadFirmware after the script, 0x619444 restored.
    Rig r(0x117);
    Vbios v;
    v.b.bytes(kScriptAt, {0x7a, 0x44, 0x94, 0x61, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01});
    CHECK(r.with_vbios(v));
    NvMaxwellGrInitReport report;
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadFirmware);
    CHECK(report.script_ran);
    CHECK(!report.script.ok());
    const auto to = r.bar0.writes_to(0x619444);
    CHECK(to.size() == 2 && to[0] == 5 && to[1] == 0x1234);
    CHECK(r.bar0.writes_to(0x409c24).empty());
  }
  {
    // A script but no environment, or one for another BAR0: nothing is written.
    Rig r(0x117);
    Vbios v;
    CHECK(r.with_vbios(v));
    r.in.scripts = nullptr;
    NvMaxwellGrInitReport report;
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadArgument);
    nvmaxtest::Bar0 other;
    r.env.bar0 = &other;
    r.in.scripts = &r.env;
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadArgument);
    CHECK(r.bar0.writes().empty());
  }
}

void test_fecs_exceptions() {
  uint32_t v = 0;
  CHECK(nvmaxwell_gr_fecs_exceptions(chip(0x117), true, &v) == NvMaxwellStatus::Ok);
  CHECK_EQ(v, 0x000e0001u);
  CHECK(nvmaxwell_gr_fecs_exceptions(chip(0x124), false, &v) == NvMaxwellStatus::Ok);
  CHECK_EQ(v, 0x000e0000u);
  CHECK(nvmaxwell_gr_fecs_exceptions(chip(0x124), true, &v) == NvMaxwellStatus::Ok);
  CHECK_EQ(v, 0x000e0001u);
  for (uint16_t pascal : {0x130, 0x132, 0x134, 0x136, 0x137, 0x138}) {
    CHECK(nvmaxwell_gr_fecs_exceptions(chip(pascal), false, &v) == NvMaxwellStatus::Ok);
    CHECK_EQ(v, 0x000e0002u);
    CHECK(nvmaxwell_gr_fecs_exceptions(chip(pascal), true, &v) == NvMaxwellStatus::BadArgument);
  }
  CHECK(nvmaxwell_gr_fecs_exceptions(chip(0x12b), false, &v) == NvMaxwellStatus::Ok);
  CHECK_EQ(v, 0x000f0000u);
  CHECK(nvmaxwell_gr_fecs_exceptions(chip(0x124), false, nullptr) == NvMaxwellStatus::BadArgument);
}

void test_failures() {
  NvMaxwellGrInitReport report;
  {
    // Missing inputs: nothing written.
    for (int missing = 0; missing < 8; ++missing) {
      Rig r(0x124);
      Vbios v;
      CHECK(r.with_vbios(v));
      if (missing == 0) r.in.topology = nullptr;
      if (missing == 1) r.in.scratch = nullptr;
      if (missing == 2) r.in.zbc = nullptr;
      if (missing == 3) r.in.rom = nullptr;
      if (missing == 4) r.in.bit = nullptr;
      if (missing == 5) r.in.gr_engine = 16;
      static const NvMaxwellGrListEntry bad[] = {{0x406102, 1, 1, 4, 0}};
      static const NvMaxwellGrListEntry past[] = {{0xfffffc, 1, 2, 4, 0}};
      if (missing == 6) r.in.nonctx = ArrayView<const NvMaxwellGrListEntry>(bad);
      if (missing == 7) r.in.nonctx = ArrayView<const NvMaxwellGrListEntry>(past);
      CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadArgument);
      CHECK(r.bar0.writes().empty());
    }
    Rig r(0x124);
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, nullptr) == NvMaxwellStatus::BadArgument);
  }
  {
    // GM200+ without sw_nonctx; GM107 with one, or without the debug words.
    Rig r(0x134);
    r.in.nonctx = {};
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::NoFirmware);
    Rig g(0x117);
    Vbios v;
    CHECK(g.with_vbios(v));
    g.in.nonctx = ArrayView<const NvMaxwellGrListEntry>(kNonctx);
    CHECK(nvmaxwell_gr_init(g.c, g.bar0, g.time, g.in, &report) == NvMaxwellStatus::BadArgument);
    g.in.nonctx = {};
    g.in.gm107_debug_read = Optional<uint32_t>();
    CHECK(nvmaxwell_gr_init(g.c, g.bar0, g.time, g.in, &report) == NvMaxwellStatus::BadArgument);
    CHECK(r.bar0.writes().empty() && g.bar0.writes().empty());
  }
  {
    // Bad topology: counts that do not add up, too many GPCs.
    Rig r(0x134);
    r.topo.tpc_total = 6;
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadTopology);
    r.topo.tpc_total = 5;
    r.topo.gpc_nr = 9;
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadTopology);
    CHECK(r.bar0.writes().empty());
  }
  {
    // A broken P0260 stops GM204 before its first write.
    Rig r(0x124);
    Vbios v;
    v.b.u8(kP0260At + 1, 2);
    CHECK(r.with_vbios(v));
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::BadFirmware);
    CHECK(r.bar0.writes().empty());
  }
  {
    // GP10B: 7.9 has no sequence.
    Rig r(0x13b);
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::Unsupported);
    CHECK(r.bar0.writes().empty());
  }
  {
    // GR busy: the idle wait of step 5 runs out after the list; FIFO access stays stopped.
    Rig r(0x134);
    r.bar0.poke(reg::kPmcEnable, 0xffffffff);
    r.bar0.poke(reg::kGrBusy, 1);
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::Timeout);
    CHECK(r.bar0.writes_to(0x406100).size() == 1);
    const auto fifo = r.bar0.writes_to(0x400500);
    CHECK(fifo.size() == 1 && fifo[0] == 0);
  }
  {
    // A dead GPU: the first masked write tells.
    Rig r(0x134);
    r.bar0.set_dead(true);
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::DeviceLost);
  }
  {
    // A PRI error from the FB MMU copy of step 3: nothing after it.
    Rig r(0x134);
    r.bar0.poke(0x100cc8, 0xbadf1100);
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::PrivError);
    CHECK(r.bar0.writes_to(0x4188b4).empty());
    CHECK(r.bar0.writes_to(0x406100).empty());
  }
  {
    // A lost GPU at the FBP read of step 10: nothing more is written.
    Rig r(0x134);
    r.bar0.poke(reg::kRingEnumLtc, 0xffffffff);
    CHECK(nvmaxwell_gr_init(r.c, r.bar0, r.time, r.in, &report) == NvMaxwellStatus::DeviceLost);
    CHECK(r.bar0.writes_to(0x408850).empty());
    CHECK(r.bar0.writes_to(0x409c24).empty());
  }
}

}  // namespace

int main() {
  test_dgpu(0x124, false);   // GM204
  test_dgpu(0x124, true);
  test_dgpu(0x117, true);    // GM107, nouveau's firmware
  test_dgpu(0x118, true);    // GM108
  test_dgpu(0x130, false);   // GP100
  test_dgpu(0x134, false);   // GP104
  test_dgpu(0x136, false);   // GP106
  test_gp107_reset_first();
  test_gm20b();
  test_p0260();
  test_gr_script();
  test_fecs_exceptions();
  test_failures();
  return nvmaxtest::report("NvMaxwellGrInitTest");
}
