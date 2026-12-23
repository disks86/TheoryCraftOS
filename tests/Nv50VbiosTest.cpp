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

// C1 and C2 of the NV50 unit against docs/Hardware/Nvidia/NV50Tesla.md 7.1 steps 2-3, 15.4 (GPIO reset), 15.5 and 16, with the VBIOS
// layouts of VideoBios.md: the image from the PROM window, from the PRAMIN copy (preferred on a tie, and over a copy with a bad
// checksum), from a platform copy and the PCI ROM; the directory and tables read; no image, no directory, a dead device; the posted
// test, the boot scripts in order with the private boot script, the IED output script with its OR, the GPIO reset, a forced POST; every
// failure (no VBIOS, no init table, a failing boot script, a failing output script); the GT215 absent-partition filter; allocation
// failure at every index; every truncated prefix and bit flips of every structure of the image.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50VbiosImage.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Vbios.hpp"

using namespace hardware::nv_nv50;
namespace vb = hardware::nv_vbios;
using drivertest::RegisterModel;
using nv50test::Nv50VbiosImage;
using nv50test::Nv50VbiosLayout;
using L = Nv50VbiosLayout;

namespace {

constexpr uint32_t kPromWindow = 0x300000, kPraminWindow = 0x700000, kVgaWindow = 0x619f04, kShadowBit = 0x088050;

// BAR0 with the parts the VBIOS reading and the posted test touch (VideoBios.md sections 5-7): the CRTC index/data pair of head 0,
// the PROM and PRAMIN windows as word storage, the display fuse.
struct Board {
  explicit Board(uint16_t chipset, bool posted = true) : chipset(chipset), chip(nv50test::chip(chipset)) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x00154c, 1u << 2);   // display present
    bar0.poke(0x001540, 0x00030000);
    bar0.poke(kShadowBit, 1);
    bar0.poke(0x001700, 0x1234);
    identity.chipset = chipset;
    identity.crystal_khz = 27000;
    crtc[0x00] = posted ? 0x5f : 0;
    crtc[0x1a] = posted ? 0x02 : 0;
    bar0.define(0x6013d4).width(1).on_write([this](uint64_t v) { index = static_cast<uint8_t>(v); });
    bar0.define(0x6013d5).width(1).on_read([this](uint64_t) -> uint64_t { return crtc[index]; });
    bar0.define(0x6013d5).on_write([this](uint64_t v) { crtc[index] = static_cast<uint8_t>(v); });
  }
  void put(uint32_t window, const std::vector<uint8_t>& image) {
    for (uint32_t at = 0; at < image.size(); at += 4) {
      uint32_t w = 0;
      for (uint32_t i = 0; i < 4 && at + i < image.size(); ++i) w |= uint32_t{image[at + i]} << (8 * i);
      bar0.poke(window + at, w);
    }
  }

  uint16_t chipset;
  Nv50Chip chip;
  Nv50Identity identity;
  RegisterModel bar0{"bar0", 0x1000000};
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{64ull << 20};
  uint8_t crtc[256] = {};
  uint8_t index = 0;
};

Nv50VbiosStatus load(Board& board, Nv50Vbios& vbios, const Nv50VbiosSources& sources = {}) {
  return vbios.load(board.bar0, board.chip, board.identity, sources, vb::NvVbiosPciIds{});
}

void from_prom() {
  Board board(0x84);
  const Nv50VbiosImage image;
  board.put(kPromWindow, image.rom);
  Nv50Vbios vbios(board.arena);
  CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
  CHECK(vbios.loaded() && vbios.source() == vb::NvVbiosShadowKind::Prom && vbios.score() == 4);
  CHECK(vbios.image().size() == L::kSize && vbios.image()[0x100] == 0xff);
  CHECK(vbios.bit() != nullptr && vbios.init() != nullptr && vbios.init()->script_table.value == L::kScriptTable);
  CHECK(vbios.version().major == 0x60 && vbios.version().chip == 0x84);
  CHECK(vbios.dcb() != nullptr && vbios.dcb()->output_count() == 1 && vbios.gpio_table() != nullptr && vbios.ccb() == nullptr);
  CHECK(vbios.tokens().display_table.present && vbios.tokens().display_table.value == L::kIed);
  CHECK(vbios.pll_context().chipset == 0x84 && vbios.pll_context().crystal_khz == 27000 && vbios.pll_context().bios_major == 0x60);
  CHECK(vbios.pll_limits_pointer() == 0);
  // The ROM shadow bit was cleared for the read and put back (VideoBios section 6, PROM window).
  CHECK(!board.bar0.writes_to(kShadowBit).empty() && board.bar0.peek(kShadowBit) == 1);
  CHECK(board.bar0.violations().empty());
  // The two 1 MiB shadow buffers are gone; only the image is kept, and clear() frees it.
  CHECK(board.arena.live_heap_allocations() == 1);
  vbios.clear();
  CHECK(!vbios.loaded() && vbios.image().empty() && board.arena.live_heap_allocations() == 0);
}

void pramin_and_choice() {
  const Nv50VbiosImage good;
  Nv50VbiosImage bad_checksum;
  bad_checksum.rom[0x3000] ^= 0x01;
  {
    // The PRAMIN copy scores 1 + 3, the PROM copy with a bad checksum 1 + 1: PRAMIN wins.
    Board board(0x94);
    board.put(kPraminWindow, good.rom);
    board.bar0.poke(kVgaWindow, 0x00ff0009);   // enabled, in VRAM, at 0xff0000 << 8
    board.put(kPromWindow, bad_checksum.rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok && vbios.source() == vb::NvVbiosShadowKind::Pramin && vbios.score() == 4);
    const std::vector<uint64_t> base = board.bar0.writes_to(0x001700);
    CHECK(base.size() == 2 && base[0] == 0xff000000ull >> 16 && base[1] == 0x1234);   // moved to the copy, then restored
  }
  {
    // A tie goes to the earlier source (PRAMIN before PROM).
    Board board(0x94);
    board.put(kPraminWindow, good.rom);
    board.bar0.poke(kVgaWindow, 0x00ff0009);
    board.put(kPromWindow, good.rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok && vbios.source() == vb::NvVbiosShadowKind::Pramin);
  }
  {
    // Only a bad PROM copy: still used (a PC-AT image with a bad sum scores, the PROM does not require the checksum).
    Board board(0x94);
    board.put(kPromWindow, bad_checksum.rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok && vbios.source() == vb::NvVbiosShadowKind::Prom && vbios.score() == 2);
  }
  {
    // The PCI ROM is consulted while the best score is below its threshold of 1: with nothing in the windows it is the image.
    Board board(0x94);
    Nv50VbiosSources sources;
    sources.pci_rom = ConstByteView(good.rom.data(), good.rom.size());
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios, sources) == Nv50VbiosStatus::Ok && vbios.source() == vb::NvVbiosShadowKind::PciRom);
  }
  {
    // A user override names the platform copy: the PROM is not even read.
    Board board(0x94);
    board.put(kPromWindow, good.rom);
    Nv50VbiosSources sources;
    sources.platform = ConstByteView(good.rom.data(), good.rom.size());
    sources.only = vb::NvVbiosShadowKind::Platform;
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios, sources) == Nv50VbiosStatus::Ok && vbios.source() == vb::NvVbiosShadowKind::Platform);
    CHECK(board.bar0.read_count(kPromWindow) == 0);
  }
}

void refusals() {
  {
    Board board(0x84);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::NoImage && !vbios.loaded());
    CHECK(board.arena.live_heap_allocations() == 0);
  }
  {
    // An image chain without BIT or BMP.
    Board board(0x84);
    Nv50VbiosImage image;
    for (uint32_t i = 0; i < 12; ++i) image.rom[L::kBit + i] = 0;
    image.fix_checksum();
    board.put(kPromWindow, image.rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::NoDirectory && !vbios.loaded() && vbios.image().empty());
    CHECK(board.arena.live_heap_allocations() == 0);
  }
  {
    Board board(0x84);
    board.put(kPromWindow, Nv50VbiosImage().rom);
    board.bar0.set_dead(true);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::DeviceLost);
  }
}

using W = RegisterModel::Write;

void devinit_runs() {
  {
    // Posted: no script, but the GPIO table is applied (line 3 of 0xe104, the 0xe100 control bits under their mask).
    Board board(0x84, true);
    board.put(kPromWindow, Nv50VbiosImage().rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::Ok);
    CHECK(report.state == vb::NvVbiosPostState::Posted && !report.ran_scripts && !report.ran_outputs);
    CHECK(report.gpio_reset && report.gpio == vb::NvVbiosGpioStatus::Ok);
    CHECK(board.bar0.writes_to(0x001580).empty() && !board.bar0.writes_to(0x00e104).empty() && !board.bar0.writes_to(0x00e100).empty());
  }
  for (bool forced : {false, true}) {
    // Not posted (or forced): script 0, script 1, the private boot script, then the IED script 0 with OR index 1.
    Board board(0x84, forced);
    board.put(kPromWindow, Nv50VbiosImage().rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
    board.bar0.clear_log();
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, forced, &report) == Nv50DevinitStatus::Ok);
    CHECK(report.state == vb::NvVbiosPostState::NeedsPost && report.forced == forced && report.ran_scripts && report.boot.ok());
    CHECK(report.ran_outputs && report.outputs.ok() && report.outputs.ran == 1);
    CHECK(board.bar0.wrote_in_order({{0x001580, 0x11}, {0x001584, 0x22}, {0x001588, 0x33}, {0x612800, 0x77}}));
    CHECK(board.bar0.writes_to(0x612000).empty());
    CHECK(report.gpio_reset);
    CHECK(board.bar0.violations().empty());
  }
  {
    // Without a DCB: the boot scripts run, the output pass and the GPIO reset do not.
    Board board(0x84, false);
    Nv50VbiosLayout layout;
    layout.dcb = false;
    board.put(kPromWindow, Nv50VbiosImage(layout).rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok && vbios.dcb() == nullptr);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::Ok);
    CHECK(report.ran_scripts && !report.ran_outputs && !report.gpio_reset);
    CHECK(board.bar0.writes_to(0x001588).size() == 1 && board.bar0.writes_to(0x00e100).empty());
  }
  {
    // Without the private boot script and the second entry: only script 0.
    Board board(0x84, false);
    Nv50VbiosLayout layout;
    layout.private_script = false;
    layout.second_script = false;
    board.put(kPromWindow, Nv50VbiosImage(layout).rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::Ok);
    CHECK(board.bar0.writes_to(0x001580).size() == 1 && board.bar0.writes_to(0x001584).empty() && board.bar0.writes_to(0x001588).empty());
  }
}

void devinit_failures() {
  {
    Board board(0x84, false);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::NoImage);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::NoVbios);
    CHECK(!report.ran_scripts && board.bar0.writes_to(0x00e100).empty());
  }
  {
    Board board(0x84, false);
    Nv50VbiosLayout layout;
    layout.init_token = false;
    board.put(kPromWindow, Nv50VbiosImage(layout).rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok && vbios.init() == nullptr);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::NoInitTable);
  }
  {
    // A boot script stops at an undefined opcode: the scripts after it and the output pass do not run.
    Board board(0x84, false);
    Nv50VbiosLayout layout;
    layout.script0 = {{0x001580, 0x11}, {0xffffffffu, 0x01}};
    board.put(kPromWindow, Nv50VbiosImage(layout).rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::ScriptFailed);
    CHECK(report.boot.status == vb::NvVbiosScriptStatus::UnknownOpcode && report.boot.offset == L::kScript0 + 9 && report.boot.opcode == 0x01);
    CHECK(board.bar0.writes_to(0x001584).empty() && !report.ran_outputs && !report.gpio_reset);
  }
  {
    // The output script fails.
    Board board(0x84, false);
    Nv50VbiosLayout layout;
    layout.output_writes = {{0xffffffffu, 0x01}};
    board.put(kPromWindow, Nv50VbiosImage(layout).rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::OutputFailed);
    CHECK(report.ran_outputs && !report.outputs.ok() && !report.gpio_reset);
    CHECK(board.bar0.writes_to(0x001588).size() == 1);
  }
}

// Section 16: on GT215, GT216 and GT218 a script write to a per-partition register of a partition the board lacks is dropped; the
// index is (address / stride) & 7 against popcount(0x1540 bits 23:16). Two partitions here: index 0 lands, index 2 is dropped.
void partition_filter() {
  for (uint16_t chipset : {uint16_t{0xa3}, uint16_t{0xa5}, uint16_t{0xa8}, uint16_t{0x94}, uint16_t{0xaf}}) {
    Board board(chipset, false);
    Nv50VbiosLayout layout;
    layout.script0 = {{0x100720, 0x1}, {0x100728, 0x2}, {0x111008, 0x3}, {0x111010, 0x4}};
    board.put(kPromWindow, Nv50VbiosImage(layout).rom);
    Nv50Vbios vbios(board.arena);
    CHECK(load(board, vbios) == Nv50VbiosStatus::Ok);
    Nv50DevinitReport report;
    CHECK(nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report) == Nv50DevinitStatus::Ok);
    const bool filtered = chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8;
    CHECK(board.bar0.writes_to(0x100720).size() == 1);
    CHECK(board.bar0.writes_to(0x100728).size() == (filtered ? 0u : 1u));
    // 0x111008 / 8 = index 1 (kept), 0x111010 / 8 = index 2 (dropped on the GT215 family).
    CHECK(board.bar0.writes_to(0x111008).size() == 1);
    CHECK(board.bar0.writes_to(0x111010).size() == (filtered ? 0u : 1u));
  }
}

void allocation_failures() {
  bool done = false;
  const Nv50VbiosImage image;
  for (uint32_t n = 0; !done && n < 16; ++n) {
    Board board(0x84);
    board.put(kPromWindow, image.rom);
    {
      Nv50Vbios vbios(board.arena);
      board.arena.fail_after(n);
      const Nv50VbiosStatus status = load(board, vbios);
      board.arena.clear_failures();
      CHECK(status == Nv50VbiosStatus::Ok || status == Nv50VbiosStatus::OutOfMemory);
      if (status == Nv50VbiosStatus::OutOfMemory) CHECK(!vbios.loaded() && board.arena.live_heap_allocations() == 0);
      done = status == Nv50VbiosStatus::Ok;
    }
    CHECK(board.arena.live_heap_allocations() == 0);
  }
  CHECK(done);
}

// Every truncated prefix and single-bit flips of every structure byte, read from a platform copy and POSTed on a board that needs it:
// nothing may crash or read outside the image (ASan), whatever the result.
void truncation_and_flips() {
  const Nv50VbiosImage image;
  Board board(0x84, false);
  auto run = [&](const std::vector<uint8_t>& bytes) {
    Nv50VbiosSources sources;
    sources.platform = ConstByteView(bytes.data(), bytes.size());
    sources.only = vb::NvVbiosShadowKind::Platform;
    Nv50Vbios vbios(board.arena);
    const Nv50VbiosStatus status = load(board, vbios, sources);
    Nv50DevinitReport report;
    const Nv50DevinitStatus devinit = nv50_devinit(board.chip, board.bar0, board.time, vbios, false, &report);
    if (status != Nv50VbiosStatus::Ok) CHECK(devinit == Nv50DevinitStatus::NoVbios);
    board.crtc[0x00] = board.crtc[0x1a] = 0;   // a script may have written them
    board.bar0.clear_log();
  };
  for (uint32_t length = 0; length < image.rom.size(); length += 0x40) {
    run(std::vector<uint8_t>(image.rom.begin(), image.rom.begin() + length));
  }
  struct Range { uint32_t from, to; };
  const Range ranges[] = {{0x00, 0x20}, {0x40, 0x58}, {L::kBit, L::kBit + 30}, {L::kVersion, L::kVersion + 5}, {L::kInit, L::kInit + 16},
                          {L::kIedPointer, L::kIedPointer + 2}, {L::kScriptTable, L::kScriptTable + 6}, {L::kScript0, L::kScript0 + 10},
                          {L::kDcb, L::kDcb + 31}, {L::kGpio, L::kGpio + 8}, {L::kIed, L::kIed + 7}, {L::kIedOutput, L::kIedOutput + 8},
                          {0x36, 0x38}};
  std::vector<uint8_t> bytes = image.rom;
  for (const Range& r : ranges) {
    for (uint32_t at = r.from; at < r.to; ++at) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        bytes[at] ^= static_cast<uint8_t>(1u << bit);
        run(bytes);
        bytes[at] ^= static_cast<uint8_t>(1u << bit);
      }
    }
  }
  CHECK(board.arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  from_prom();
  pramin_and_choice();
  refusals();
  devinit_runs();
  devinit_failures();
  partition_filter();
  allocation_failures();
  truncation_and_flips();
  return nv50test::report("Nv50VbiosTest");
}
