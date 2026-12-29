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

// NvKeplerVbios, nvk_devinit and nvk_ram_init (docs/Hardware/Nvidia/NVE0Kepler.md 7.2 and 7.4 step 3.1) on a BAR0 register model with
// the synthetic image of FakeNvKeplerVbios.hpp: the image shadowed from the platform copy and its tables, every refusal of the load
// (no source, dead device, no memory, no BIT, truncated and bit-flipped copies), the posted test deciding whether the boot scripts run,
// forced devinit, a failing script, the gk104 rammap scripts with 0x10f65c and the closing writes, the GDDR5 training upload written in
// the document's order, DDR3 and unknown types skipping it, a missing training slot, and the rammap's failure paths.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVbios.hpp"

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::KeplerVbios;
namespace vb = hardware::nv_vbios;

namespace {

struct Rig {
  explicit Rig(uint16_t chipset = 0xe4) : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x101000, 0x00400000);   // 27 MHz crystal, RAM strap 0
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x10f65c, 0x10);         // the current RAM configuration field: 1
  }
  NvKeplerStatus load(NvKeplerVbios& vbios, ConstByteView platform) {
    NvKeplerVbiosSources sources;
    sources.platform = platform;
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = 0x1180;
    return vbios.load(bar0, chip, 27000, ids, sources);
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
};

void load() {
  {
    Rig r;
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok && vbios.loaded());
    CHECK(vbios.source() == vb::NvVbiosShadowKind::Platform && vbios.score() > 0);
    CHECK(vbios.init() != nullptr && vbios.init()->script_table.present && vbios.init()->script_table.value == KeplerVbios::kScriptTable);
    CHECK(vbios.memory() != nullptr && vbios.memory()->m0205 == KeplerVbios::kM0205 && vbios.memory()->m0209 == KeplerVbios::kM0209);
    CHECK(vbios.perf_pointers().token_version == 2 && vbios.perf_pointers().rammap == KeplerVbios::kRammap);
    CHECK(vbios.has_ramcfg() && vbios.ramcfg().index == 0 && vbios.memory_type() == NvKeplerMemoryType::Gddr5);
    CHECK(vbios.pll_context().chipset == 0xe4 && vbios.pll_context().crystal_khz == 27000);
    CHECK(vbios.dcb() == nullptr && vbios.gpio_table() == nullptr);   // the image has none
    // Only the chosen chain stays allocated; clear() gives it back.
    CHECK(r.arena.live_heap_allocations() == 1);
    vbios.clear();
    CHECK(!vbios.loaded() && r.arena.live_heap_allocations() == 0);
  }
  {
    // No source gives an image (PRAMIN and PROM read zeros): NoFirmware, nothing kept.
    Rig r;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, ConstByteView()) == NvKeplerStatus::NoFirmware && !vbios.loaded());
    CHECK(r.arena.live_heap_allocations() == 0);
  }
  {
    Rig r;
    KeplerVbios image;
    r.bar0.set_dead(true);
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::DeviceLost);
  }
  {
    // Each of the allocations failing.
    for (uint32_t n = 0; n < 3; ++n) {
      Rig r;
      KeplerVbios image;
      NvKeplerVbios vbios(r.arena);
      r.arena.fail_after(n);
      CHECK(r.load(vbios, image.view()) == NvKeplerStatus::OutOfMemory && !vbios.loaded());
      r.arena.clear_failures();
      CHECK(r.arena.live_heap_allocations() == 0);
    }
  }
  {
    // A PC-AT image without a BIT: NoFirmware (every Kepler VBIOS has one).
    Rig r;
    KeplerVbios image;
    image.b.u8(KeplerVbios::kBit + 2, 'X');
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::NoFirmware && !vbios.loaded() && r.arena.live_heap_allocations() == 0);
  }
  {
    // Truncated copies: never Ok with a BIT that is not all there, never a read past the copy (ASan).
    KeplerVbios image;
    for (const uint32_t bytes : {0x20u, 0x60u, 0x104u, 0x120u, 0x1000u}) {
      Rig r;
      NvKeplerVbios vbios(r.arena);
      const NvKeplerStatus s = r.load(vbios, image.view().first(bytes));
      CHECK(s != NvKeplerStatus::Ok || vbios.bit().offset() + 12 <= bytes);
      vbios.clear();
    }
  }
  {
    // Bit flips anywhere in the first 0x700 bytes: the load ends with a status, the tables stay within the copy.
    KeplerVbios clean;
    for (uint32_t at = 0; at < 0x700; at += 7) {
      KeplerVbios image;
      image.b.u8(at, static_cast<uint8_t>(clean.b.rom[at] ^ (1u << (at % 8))));
      Rig r;
      NvKeplerVbios vbios(r.arena);
      const NvKeplerStatus s = r.load(vbios, image.view());
      CHECK(s == NvKeplerStatus::Ok || s == NvKeplerStatus::NoFirmware || s == NvKeplerStatus::BadFirmware);
      if (s == NvKeplerStatus::Ok) {
        NvKeplerRamInitReport report;
        (void)nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report);
      }
    }
  }
}

void devinit() {
  {
    // Posted (0x02240c bit 1): nothing runs.
    Rig r;
    r.bar0.poke(0x02240c, 0x2);
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerDevinitReport report;
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, false, &report) == NvKeplerStatus::Ok);
    CHECK(report.step == NvKeplerDevinitStep::Posted && report.state == vb::NvVbiosPostState::Posted && !report.forced);
    CHECK(r.bar0.writes_to(KeplerVbios::kBootScratch0).empty() && r.bar0.writes_to(KeplerVbios::kBootScratch1).empty());
    // Forced (a resume after suspend): the boot scripts run on a posted board.
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, true, &report) == NvKeplerStatus::Ok);
    CHECK(report.step == NvKeplerDevinitStep::Done && report.forced && report.state == vb::NvVbiosPostState::NeedsPost);
    CHECK(r.bar0.writes_to(KeplerVbios::kBootScratch0) == (std::vector<uint64_t>{0x11111111}));
  }
  {
    // Not posted: both boot scripts, in script-table order; no DCB, so no output scripts and no GPIO reset.
    Rig r;
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerDevinitReport report;
    r.bar0.clear_log();
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, false, &report) == NvKeplerStatus::Ok);
    CHECK(report.step == NvKeplerDevinitStep::Done && report.state == vb::NvVbiosPostState::NeedsPost && report.boot.ok());
    CHECK(!report.ran_outputs && !report.gpio_reset);
    CHECK(r.bar0.wrote_in_order({{KeplerVbios::kBootScratch0, 0x11111111}, {KeplerVbios::kBootScratch1, 0x22222222}}));
  }
  {
    // Not posted and no image, or an image without a script table: NoFirmware, no script register touched.
    Rig r;
    NvKeplerVbios vbios(r.arena);
    NvKeplerDevinitReport report;
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, false, &report) == NvKeplerStatus::NoFirmware);
    CHECK(report.step == NvKeplerDevinitStep::NoImage);
    // (The model keeps the last CRTC data byte the lock wrote, which the posted test would read as a mode: start from zero again.)
    r.bar0.poke(0x6013d5, 0);
    KeplerVbios image;
    image.b.u16(KeplerVbios::kInitToken, 0);
    image.seal();
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, false, &report) == NvKeplerStatus::NoFirmware);
    CHECK(report.step == NvKeplerDevinitStep::NoInitTable && r.bar0.writes_to(KeplerVbios::kBootScratch0).empty());
  }
  {
    // The second boot script starts with an undefined opcode: the first ran, the run stops there.
    Rig r;
    KeplerVbios image;
    image.b.u8(KeplerVbios::kBootScript1, 0x00);
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerDevinitReport report;
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, false, &report) == NvKeplerStatus::BadFirmware);
    CHECK(report.step == NvKeplerDevinitStep::BootScripts && report.boot.status == vb::NvVbiosScriptStatus::UnknownOpcode);
    CHECK(report.boot.offset == KeplerVbios::kBootScript1);
    CHECK(r.bar0.writes_to(KeplerVbios::kBootScratch0).size() == 1 && r.bar0.writes_to(KeplerVbios::kBootScratch1).empty());
  }
  {
    // All ones in the posted register: a lost device, never "posted".
    Rig r;
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    r.bar0.poke(0x02240c, 0xffffffffu);
    NvKeplerDevinitReport report;
    CHECK(nvk_devinit(r.chip, r.bar0, r.time, vbios, false, &report) == NvKeplerStatus::DeviceLost);
    CHECK(r.bar0.writes_to(KeplerVbios::kBootScratch0).empty());
  }
}

// The writes of 7.4 step 3.1.4 for the synthetic tables, in the document's order.
std::vector<RegisterModel::Write> training_writes() {
  auto t = [](uint32_t type, uint32_t i) { return uint64_t{KeplerVbios::training_value(type, i)}; };
  std::vector<RegisterModel::Write> w;
  for (uint32_t i = 0; i <= 0x2f; ++i) {
    for (const uint32_t j : {0u, 4u}) {
      w.push_back({0x10f968 + j, uint64_t{i} << 8});
      w.push_back({0x10f920 + j, t(8, i) << 4 | t(6, i)});
      w.push_back({0x10f918 + j, t(0, i)});
      w.push_back({0x10f920 + j, 0x100 | t(9, i) << 4 | t(7, i)});
      w.push_back({0x10f918 + j, t(1, i)});
    }
  }
  for (const uint32_t j : {0u, 4u}) {
    for (uint32_t i = 0; i <= 0xff; ++i) {
      w.push_back({0x10f968 + j, i});
      w.push_back({0x10f900 + j, t(4, i)});
    }
  }
  return w;
}

uint64_t first_write(const RegisterModel& m, uint64_t offset) {
  const auto all = m.writes();
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return all.size();
}

void ram_init() {
  {
    // GDDR5: scripts 0 and 2 (1 is the current configuration), the field restored, the closing writes, then the training upload.
    Rig r;
    r.bar0.poke(0x10f584, 0xffffffffu);
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    r.bar0.clear_log();
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::Ok);
    CHECK(report.rammap && report.scripts && report.script_count == 3 && report.current == 1);
    CHECK(report.type == NvKeplerMemoryType::Gddr5 && report.training == NvKeplerTraining::Uploaded);
    CHECK(r.bar0.wrote_in_order({{0x10f65c, 0x00}, {KeplerVbios::kRammapScratch, 0xa0}, {0x10f65c, 0x20},
                                 {KeplerVbios::kRammapScratch, 0xa2}, {0x10f65c, 0x10}}));
    CHECK(r.bar0.writes_to(KeplerVbios::kRammapScratch).size() == 2);
    CHECK(r.bar0.peek(0x10f584) == 0xeeffffffu && r.bar0.peek(0x10ecc0) == 0xffffffffu && (r.bar0.peek(0x10f160) & 0x10) != 0);
    CHECK(first_write(r.bar0, 0x10f160) < first_write(r.bar0, 0x10f968));
    const std::vector<RegisterModel::Write> want = training_writes();
    const uint64_t from = first_write(r.bar0, 0x10f968);
    CHECK(r.bar0.wrote_exactly(want, from));
    if (!r.bar0.wrote_exactly(want, from)) nvktest::dump_from(r.bar0, from);
  }
  {
    // DDR3 and another type: the scripts, no upload. A strap no M0203 entry names: type unknown, no upload either.
    for (const uint8_t type : {uint8_t{0x1}, uint8_t{0x2}}) {
      Rig r;
      KeplerVbios image(type);
      NvKeplerVbios vbios(r.arena);
      CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
      NvKeplerRamInitReport report;
      CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::Ok && report.scripts);
      CHECK(report.training == (type == 0x1 ? NvKeplerTraining::SkippedDdr3 : NvKeplerTraining::SkippedOtherType));
      CHECK(r.bar0.writes_to(0x10f968).empty() && r.bar0.writes_to(0x10f900).empty());
    }
    Rig r;
    r.bar0.poke(0x101000, 0x00400000 | (5u << 2));
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok && vbios.memory_type() == NvKeplerMemoryType::Unknown);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::Ok);
    CHECK(report.training == NvKeplerTraining::SkippedUnknownType && r.bar0.writes_to(0x10f968).empty());
  }
  {
    // GDDR5 with slot type 9 missing (mask 0x3d3 not met): BadFirmware, not one training register written.
    Rig r;
    KeplerVbios image;
    image.b.u8(KeplerVbios::kM0205 + 6 + 6 * 2, 0x03);
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::BadFirmware);
    CHECK(report.table == vb::NvVbiosTableStatus::Invalid && report.scripts);
    CHECK(r.bar0.writes_to(0x10f968).empty() && r.bar0.writes_to(0x10f918).empty() && r.bar0.writes_to(0x10f900).empty());
  }
  {
    // No rammap pointer: NoFirmware before anything is written.
    Rig r;
    KeplerVbios image;
    image.b.u32(KeplerVbios::kPerfToken + 4, 0);
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::NoFirmware && !report.rammap);
    CHECK(r.bar0.writes_to(0x10f65c).empty());
  }
  {
    // A rammap of an unknown version: BadFirmware.
    Rig r;
    KeplerVbios image;
    image.b.u8(KeplerVbios::kRammap, 0x12);
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::BadFirmware && !report.rammap);
    CHECK(r.bar0.writes_to(0x10f65c).empty());
  }
  {
    // A failing rammap script (script 2 undefined): the field restored, no closing writes, no upload.
    Rig r;
    KeplerVbios image;
    image.b.u8(KeplerVbios::kRammapScript0 + 0x20, 0x00);
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::BadFirmware && !report.scripts);
    CHECK(report.script.status == vb::NvVbiosScriptStatus::UnknownOpcode);
    CHECK(r.bar0.peek(0x10f65c) == 0x10 && r.bar0.writes_to(0x10ecc0).empty() && r.bar0.writes_to(0x10f968).empty());
  }
  {
    // A header shorter than 0x15 bytes carries no scripts: nothing to run, the upload still happens.
    Rig r;
    KeplerVbios image;
    image.b.u8(KeplerVbios::kRammap + 1, 0x10);
    image.b.u16(KeplerVbios::kRammap + 0x10, 100);   // the entry moves up to +0x10
    image.b.u16(KeplerVbios::kRammap + 0x12, 3000);
    image.seal();
    NvKeplerVbios vbios(r.arena);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::Ok && report.rammap && !report.scripts);
    CHECK(r.bar0.writes_to(KeplerVbios::kRammapScratch).empty() && report.training == NvKeplerTraining::Uploaded);
  }
  {
    // A lost device (0x10f65c all ones), and no image at all.
    Rig r;
    KeplerVbios image;
    NvKeplerVbios vbios(r.arena);
    NvKeplerRamInitReport report;
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::NoFirmware);
    CHECK(r.load(vbios, image.view()) == NvKeplerStatus::Ok);
    r.bar0.poke(0x10f65c, 0xffffffffu);
    CHECK(nvk_ram_init(r.chip, r.bar0, r.time, vbios, &report) == NvKeplerStatus::DeviceLost);
    CHECK(r.bar0.writes_to(KeplerVbios::kRammapScratch).empty());
  }
}

}  // namespace

int main() {
  load();
  devinit();
  ram_init();
  return nvktest::report("NvKeplerVbiosTest");
}
