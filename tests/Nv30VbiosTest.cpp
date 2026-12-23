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

// The VBIOS and the POST of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md section 7 step 6, "Memory probing on NV30-family POST",
// section 15 "Writing a PLL"): the image from the PROM window with its tables, the boot scripts run only when the board is not POSTed (or
// when forced), the PLL opcode through the family's write procedure on the two-register chips, COMPUTE_MEM with the NV20 method through a
// framebuffer model, the BIT 'M' reset script, every refusal, and the image truncated and bit-flipped.
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Vbios.hpp"

using namespace hardware::nv_nv30;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using L = nv30test::Nv30VbiosLayout;

namespace {

ev::NvEvoNv04Config display(uint8_t chipset) {
  ev::NvEvoNv04Config config;
  const auto chip = ev::nv_evo_identify_chipset(chipset);
  CHECK(chip.has_value());
  if (chip.has_value()) CHECK(ev::nv_evo_nv04_config(chip.value(), 0x0300, config) == ev::NvEvoStatus::Ok);
  return config;
}

// BAR1 as COMPUTE_MEM sees it: 32-bit words; `missing_above` makes every word at or above that offset read 0 (no memory chips there).
class Framebuffer final : public vb::INvVbiosFramebuffer {
 public:
  uint64_t missing_above = ~uint64_t{0};
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  uint32_t read32(uint32_t offset) override {
    if (offset >= missing_above) return 0;
    const auto f = words_.find(offset);
    return f == words_.end() ? 0 : f->second;
  }
  void write32(uint32_t offset, uint32_t value) override {
    writes.push_back({offset, value});
    words_[offset] = value;
  }

 private:
  std::map<uint32_t, uint32_t> words_;
};

struct Board {
  explicit Board(uint8_t chipset) : chip(nv30test::chip(chipset)), config(display(chipset)) {
    identity.chipset = chipset;
    identity.boot0 = uint32_t{chipset} << 20 | 0xa1;
    identity.straps = 0x00400000;
    identity.crystal_khz = 27000;
    bar0.registers.poke(0x000000, identity.boot0);
    bar0.registers.poke(0x10020c, 128u << 20);
    bar0.registers.poke(0x001850, 1);
  }
  void put(const std::vector<uint8_t>& image) {
    for (uint32_t at = 0; at < image.size(); at += 4) {
      uint32_t w = 0;
      for (uint32_t i = 0; i < 4 && at + i < image.size(); ++i) w |= uint32_t{image[at + i]} << (8 * i);
      bar0.registers.poke(0x300000 + at, w);
    }
  }
  Nv30VbiosStatus load(Nv30Vbios& vbios) { return vbios.load(bar0, chip, identity, Nv30VbiosSources{}, vb::NvVbiosPciIds{}); }

  Nv30Chip chip;
  Nv30Identity identity;
  ev::NvEvoNv04Config config;
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
};

void load_from_prom() {
  Board b(0x35);
  b.put(nv30test::Nv30VbiosImage().rom);
  Nv30Vbios vbios(b.arena);
  CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
  CHECK(vbios.loaded() && vbios.source() == vb::NvVbiosShadowKind::Prom);
  CHECK(vbios.image().size() == L::kSize);
  CHECK(vbios.bit() != nullptr && vbios.init() != nullptr && vbios.init()->script_table.value == L::kScriptTable);
  CHECK(vbios.version().chip == 0x35 && vbios.bios_chip() == 0x35);
  CHECK(vbios.memory() != nullptr && vbios.memory_reset_script() == L::kReset);
  CHECK(vbios.pll_context().chipset == 0x35 && vbios.pll_context().crystal_khz == 27000);
  CHECK(vbios.dcb() == nullptr && vbios.ccb() == nullptr);
  // No PLL limits table: the fall-back limits of the chip.
  vb::NvVbiosPllLimits limits;
  CHECK(vbios.pll_limits(false, 0x680500, &limits));
  CHECK(limits.vco1_max != 0);
  // Only the image is kept.
  CHECK(b.arena.live_heap_allocations() == 1);
  vbios.clear();
  CHECK(!vbios.loaded() && vbios.image().empty() && vbios.memory_reset_script() == 0 && b.arena.live_heap_allocations() == 0);
  CHECK(vbios.bios_chip() == 0x35);   // the chipset when no image is there
}

void load_failures() {
  {
    Board b(0x40);   // nothing in the PROM window
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::NoImage);
    CHECK(!vbios.loaded() && b.arena.live_heap_allocations() == 0);
  }
  {
    Board b(0x40);
    b.bar0.set_dead(true);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::DeviceLost);
  }
  {
    // An image without BIT or BMP.
    Board b(0x40);
    nv30test::Nv30VbiosImage image;
    for (uint32_t i = 0; i < 12; ++i) image.rom[L::kBit + i] = 0;
    image.fix_checksum();
    b.put(image.rom);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::NoDirectory);
    CHECK(b.arena.live_heap_allocations() == 0);
  }
  CHECK(nv30_vbios_status_name(Nv30VbiosStatus::NoImage)[0] != '?');
  CHECK(nv30_post_status_name(Nv30PostStatus::ScriptFailed)[0] != '?');
}

void post_runs_only_when_needed() {
  Board b(0x35);
  b.put(nv30test::Nv30VbiosImage().rom);
  Nv30Vbios vbios(b.arena);
  CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
  Nv30PostReport report;
  CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, true, false, &report) == Nv30PostStatus::Ok);
  CHECK(!report.ran_scripts && b.bar0.registers.writes_to(0x001580).empty());
  // Not POSTed: script 0, then the private boot script.
  CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, false, false, &report) == Nv30PostStatus::Ok);
  CHECK(report.ran_scripts && report.boot.ok());
  CHECK(b.bar0.registers.wrote_in_order({{0x001580, 0x11}, {0x001588, 0x33}}));
  CHECK(b.bar0.registers.writes_to(0x00158c).empty());   // the memory reset script is not a boot script
  // Forced (resume from suspend).
  b.bar0.registers.clear_log();
  CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, true, true, &report) == Nv30PostStatus::Ok);
  CHECK(report.ran_scripts && b.bar0.registers.writes_to(0x001580).size() == 1);
}

void post_failures() {
  {
    Board b(0x35);
    Nv30Vbios vbios(b.arena);
    Nv30PostReport report;
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, false, false, &report) == Nv30PostStatus::NoVbios);
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, true, false, &report) == Nv30PostStatus::Ok);   // posted: no image needed
  }
  {
    Board b(0x35);
    L layout;
    layout.init_token = false;
    b.put(nv30test::Nv30VbiosImage(layout).rom);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
    b.bar0.registers.clear_log();
    Nv30PostReport report;
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, false, false, &report) == Nv30PostStatus::NoInitTable);
    CHECK(b.bar0.registers.write_count() == 0);
  }
  {
    // An opcode the specification does not define stops the scripts.
    Board b(0x35);
    L layout;
    layout.script0 = {{'z', 0x001580, 0x11}, {'b', 0, 0x01}};
    b.put(nv30test::Nv30VbiosImage(layout).rom);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
    Nv30PostReport report;
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, false, false, &report) == Nv30PostStatus::ScriptFailed);
    CHECK(report.boot.status == vb::NvVbiosScriptStatus::UnknownOpcode);
    CHECK(b.bar0.registers.writes_to(0x001588).empty());   // the private script does not run after a failure
  }
}

void post_pll_opcode() {
  // NV35, PLL opcode: the VideoBios unit computes the setting; a single-stage result it writes itself, a two-stage one comes to the family
  // host (status file, integration request R8: the document wants every PLL of the two-register chips written by the family).
  Board b(0x35);
  L layout;
  layout.script0 = {{'p', 0x680500, 25000}};   // 250 MHz core
  b.put(nv30test::Nv30VbiosImage(layout).rom);
  Nv30Vbios vbios(b.arena);
  CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
  Nv30PostReport report;
  CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, false, false, &report) == Nv30PostStatus::Ok);
  CHECK(report.boot.ok());
  CHECK(!b.bar0.registers.writes_to(0x680500).empty());
}

void host_pll_high() {
  // The family host on NV35: the limits, the NV04 search, the high-register procedure (POWERCTRL_1 around it, section 15).
  Board b(0x35);
  b.put(nv30test::Nv30VbiosImage().rom);
  Nv30Vbios vbios(b.arena);
  CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
  b.bar0.registers.clear_log();
  Nv30ScriptHost host(vbios, b.bar0, b.time, b.config, nullptr);
  CHECK(host.program_pll(false, 0x680500, 250000) == vb::NvVbiosHostStatus::Ok);
  CHECK(host.plls_programmed() == 1);
  CHECK(!b.bar0.registers.writes_to(0x680500).empty());
  const ev::NvEvoNv04PllCoeffs c = ev::nv_evo_nv04_pll_decode(b.config, ev::NvEvoNv04PllId::Core,
                                                              ev::nv_evo_nv04_pll_read(b.bar0, b.config, ev::NvEvoNv04PllId::Core));
  const uint32_t khz = ev::nv_evo_nv04_pll_khz(c, 27000);
  CHECK(khz > 245000 && khz < 255000);
  // A register that is no PLL of the chip, and a frequency no setting reaches.
  CHECK(host.program_pll(false, 0x004004, 250000) == vb::NvVbiosHostStatus::Failed);
  CHECK(host.program_pll(false, 0x680500, 1) == vb::NvVbiosHostStatus::Failed);
  CHECK(host.plls_programmed() == 1);
  // No CCB: no I2C; no framebuffer lent.
  uint8_t byte = 0;
  CHECK(host.i2c_transfer(0, 0x50, ConstByteView(), ByteView(&byte, 1)) == vb::NvVbiosHostStatus::Unavailable);
  CHECK(host.framebuffer() == nullptr);
}

void host_pll_curie_low() {
  // NV40: a control register key names the coefficient register after it.
  CHECK(nv30_pll_coefficient_register(0x004000) == 0x004004 && nv30_pll_coefficient_register(0x004020) == 0x004024);
  CHECK(nv30_pll_coefficient_register(0x004008) == 0x00400c && nv30_pll_coefficient_register(0x004058) == 0x00405c);
  CHECK(nv30_pll_coefficient_register(0x680500) == 0x680500);
  Board b(0x40);
  L layout;
  layout.chip = 0x40;
  b.put(nv30test::Nv30VbiosImage(layout).rom);
  Nv30Vbios vbios(b.arena);
  CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
  Nv30ScriptHost host(vbios, b.bar0, b.time, b.config, nullptr);
  CHECK(host.program_pll(false, 0x004000, 400000) == vb::NvVbiosHostStatus::Ok);
  const uint32_t coef = static_cast<uint32_t>(b.bar0.registers.peek(0x004004));
  const uint32_t ctrl = static_cast<uint32_t>(b.bar0.registers.peek(0x004000));
  CHECK(coef != 0 && (ctrl & 0xc0000000u) == 0xc0000000u);
  const uint32_t khz = nv30_curie_double_khz(ctrl, coef, 27000);
  CHECK(khz > 390000 && khz < 410000);
}

void post_compute_mem() {
  // NV30, NV20 method: CFG0 bits 9:8 set, fb[off - 4] = off for off = 128, 96, 64 MiB, then the check read.
  {
    Board b(0x30);
    L layout;
    layout.chip = 0x30;
    layout.script0 = {{'c', 0, 0}};
    b.put(nv30test::Nv30VbiosImage(layout).rom);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
    Framebuffer fb;
    Nv30PostReport report;
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, &fb, false, false, &report) == Nv30PostStatus::Ok);
    CHECK(fb.writes.size() == 3);
    CHECK(fb.writes[0].first == (128u << 20) - 4 && fb.writes[0].second == 128u << 20);
    CHECK(fb.writes[2].first == (64u << 20) - 4 && fb.writes[2].second == 64u << 20);
    CHECK((b.bar0.registers.peek(0x100200) & 0x300) == 0x300);
  }
  {
    // The upper half answers nothing: the mask bits are cleared.
    Board b(0x30);
    L layout;
    layout.chip = 0x30;
    layout.script0 = {{'c', 0, 0}};
    b.put(nv30test::Nv30VbiosImage(layout).rom);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
    Framebuffer fb;
    fb.missing_above = 64u << 20;
    Nv30PostReport report;
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, &fb, false, false, &report) == Nv30PostStatus::Ok);
    CHECK((b.bar0.registers.peek(0x100200) & 0x300) == 0);
  }
  {
    // Without a framebuffer the opcode cannot run.
    Board b(0x30);
    L layout;
    layout.chip = 0x30;
    layout.script0 = {{'c', 0, 0}};
    b.put(nv30test::Nv30VbiosImage(layout).rom);
    Nv30Vbios vbios(b.arena);
    CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
    Nv30PostReport report;
    CHECK(nv30_post(b.chip, b.bar0, b.time, vbios, b.config, nullptr, false, false, &report) == Nv30PostStatus::ScriptFailed);
  }
}

void reset_script_through_interpreter() {
  // The Curie memory reset script (section 9 step 6) runs through the same interpreter the reclock uses.
  Board b(0x43);
  L layout;
  layout.chip = 0x43;
  b.put(nv30test::Nv30VbiosImage(layout).rom);
  Nv30Vbios vbios(b.arena);
  CHECK(b.load(vbios) == Nv30VbiosStatus::Ok);
  vb::NvVbiosVga vga(b.bar0, 0x43);
  vb::NvVbiosScriptEnvironment env;
  env.rom = &vbios.rom();
  env.bar0 = &b.bar0;
  env.time = &b.time;
  env.vga = &vga;
  env.chipset = 0x43;
  env.init = vbios.init();
  vb::NvVbiosScriptInterpreter interpreter(env);
  vb::INvVbiosScriptCall& call = interpreter;
  CHECK(call.run_script_at(vbios.memory_reset_script()));
  CHECK(b.bar0.registers.peek(0x00158c) == 0x44);
}

// The image is untrusted (contract section 7.3): every truncated prefix of the table area and of the whole image, and every single-bit
// flip of the table area (BIT, version, init, memory token, scripts: below 0x600), loaded from the platform copy. Never a crash or an
// out-of-bounds read (ASan), the image buffer is the only allocation kept, and clear() frees it. A loaded image answers its accessors.
void load_truncated_and_flipped() {
  Board b(0x43);
  L layout;
  layout.chip = 0x43;
  const std::vector<uint8_t> good = nv30test::Nv30VbiosImage(layout).rom;
  Nv30Vbios vbios(b.arena);
  auto load_copy = [&](const std::vector<uint8_t>& image) {
    Nv30VbiosSources sources;
    sources.platform = ConstByteView(image.data(), image.size());
    sources.only = vb::NvVbiosShadowKind::Platform;
    const Nv30VbiosStatus status = vbios.load(b.bar0, b.chip, b.identity, sources, vb::NvVbiosPciIds{});
    if (status == Nv30VbiosStatus::Ok) {
      CHECK(vbios.loaded() && vbios.image().size() <= image.size());
      vb::NvVbiosPllLimits limits;
      (void)vbios.pll_limits(false, 0x004000, &limits);
      (void)vbios.pll_limits(true, 0x01, &limits);
      (void)vbios.memory_reset_script();
      (void)vbios.bios_chip();
      CHECK(b.arena.live_heap_allocations() == 1);
    } else {
      CHECK(!vbios.loaded() && b.arena.live_heap_allocations() == 0);
    }
    vbios.clear();
    CHECK(b.arena.live_heap_allocations() == 0);
    return status;
  };
  CHECK(load_copy(good) == Nv30VbiosStatus::Ok);
  constexpr uint32_t kTables = 0x600;
  for (uint32_t n = 0; n < kTables; ++n) {
    const std::vector<uint8_t> cut(good.begin(), good.begin() + n);
    CHECK(load_copy(cut) != Nv30VbiosStatus::Ok || n >= L::kBit);
  }
  for (uint32_t n = kTables; n < good.size(); n += 0x100) {
    const std::vector<uint8_t> cut(good.begin(), good.begin() + n);
    (void)load_copy(cut);
  }
  std::vector<uint8_t> flipped = good;
  for (uint32_t at = 0; at < kTables; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      flipped[at] ^= static_cast<uint8_t>(1u << bit);
      (void)load_copy(flipped);
      flipped[at] ^= static_cast<uint8_t>(1u << bit);
    }
  }
  // The ROM signature is checked: a flip of either 0x55 0xaa byte is refused.
  for (uint32_t at = 0; at < 2; ++at) {
    flipped[at] ^= 0x01;
    CHECK(load_copy(flipped) != Nv30VbiosStatus::Ok);
    flipped[at] ^= 0x01;
  }
}

}  // namespace

int main() {
  load_from_prom();
  load_failures();
  load_truncated_and_flipped();
  post_runs_only_when_needed();
  post_failures();
  post_pll_opcode();
  host_pll_high();
  host_pll_curie_low();
  post_compute_mem();
  reset_script_through_interpreter();
  return nv30test::report("Nv30VbiosTest");
}
