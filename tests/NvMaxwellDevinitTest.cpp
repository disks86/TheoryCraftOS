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

// Posting of the Maxwell/Pascal unit against section 7.2 of docs/Hardware/Nvidia/MaxwellPascal.md: the engine fuses applied to the copy
// engines and the display, the posted decision (0x02240c bit 1, the CR00/CR1A fall-back, the resume rule, Tegra), the GM107 boot scripts on
// the host interpreter, and the GM200+ PMU devinit with the chip's PMU reset (PMC bit 0x2000 or the GP102 engine reset), the DMEM argument
// slots, the completion bit and PRE_OS; plus the failure paths. The VBIOS images are built with the VideoBios unit's image builder
// (tests/FakeNvVbiosImage.hpp, read only), written from VideoBios.md.
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using nvmaxtest::chip;
using nvvbiostest::VbiosBuilder;

namespace {

// --- Engines (7.2 fuses) ---

void test_engines() {
  NvMaxwellEngines e;
  {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_read_engines(chip(0x117), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, 0x5u);
    CHECK(e.display);
    CHECK_EQ(e.nvdec_mask, 1u);
    CHECK_EQ(e.nvenc_mask, 0x3u);
    bar0.poke(0x021c00, 0x1);
    CHECK(nvmaxwell_read_engines(chip(0x117), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, 0x4u);
    bar0.poke(0x021c00, 0x5);
    bar0.poke(0x021c04, 0x1);
    CHECK(nvmaxwell_read_engines(chip(0x117), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, 0u);
    CHECK(!e.display);
    CHECK(bar0.writes().empty());
  }
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(0x021c00, 0x4);   // CE2 fused off on GM204 (mask 0x7)
    CHECK(nvmaxwell_read_engines(chip(0x124), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, 0x3u);
    bar0.poke(0x021c00, 0x2);   // bit 1 means nothing
    CHECK(nvmaxwell_read_engines(chip(0x130), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, 0x3fu);
    bar0.poke(0x021c00, 0x1);
    CHECK(nvmaxwell_read_engines(chip(0x138), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, 0xeu);
    CHECK(e.display);
    CHECK_EQ(e.nvenc_mask, 0u);   // GP108: no NVENC
  }
  for (uint16_t chipset : {0x12b, 0x13b}) {
    nvmaxtest::Bar0 bar0;
    bar0.poke(0x021c00, 0xff);
    CHECK(nvmaxwell_read_engines(chip(chipset), bar0, &e) == NvMaxwellStatus::Ok);
    CHECK_EQ(e.ce_mask, chipset == 0x12b ? 0x4u : 0x1u);
    CHECK(!e.display);
    CHECK(bar0.accesses().empty());
  }
  {
    nvmaxtest::Bar0 dead;
    dead.set_dead(true);
    CHECK(nvmaxwell_read_engines(chip(0x124), dead, &e) == NvMaxwellStatus::DeviceLost);
    nvmaxtest::Bar0 pri;
    pri.poke(0x021c04, 0xbadf1100);
    CHECK(nvmaxwell_read_engines(chip(0x124), pri, &e) == NvMaxwellStatus::PrivError);
    CHECK(nvmaxwell_read_engines(chip(0x124), pri, nullptr) == NvMaxwellStatus::BadArgument);
  }
}

// --- Posted decision ---

// A BAR0 with the CRTC index/data pair of the NV50+ VGA window (0x6013d4 / 0x6013d5).
struct VgaBar0 : nvmaxtest::Bar0 {
  uint8_t crtc[256] = {};
  VgaBar0() {
    define(0x6013d5).width(1);
    define(0x6013d4).width(1).on_write([this](uint64_t index) { poke(0x6013d5, crtc[index & 0xff]); });
  }
};

void test_post_decision() {
  NvMaxwellPostDecision d = NvMaxwellPostDecision::Posted;
  {
    VgaBar0 bar0;
    NvVbiosVga vga(bar0, 0x124);
    CHECK(nvmaxwell_post_decision(chip(0x124), bar0, vga, false, &d) == NvMaxwellStatus::Ok);
    CHECK(d == NvMaxwellPostDecision::NeedsPost);
    bar0.crtc[0x1a] = 0x02;   // the x86 VBIOS set a mode, but forgot the bit
    CHECK(nvmaxwell_post_decision(chip(0x124), bar0, vga, false, &d) == NvMaxwellStatus::Ok);
    CHECK(d == NvMaxwellPostDecision::Posted);
    bar0.poke(0x021c04, 1);   // no display engine: the CRTC is not looked at
    CHECK(nvmaxwell_post_decision(chip(0x124), bar0, vga, false, &d) == NvMaxwellStatus::Ok);
    CHECK(d == NvMaxwellPostDecision::NeedsPost);
    bar0.poke(kDevinitDone, 0x2);
    CHECK(nvmaxwell_post_decision(chip(0x124), bar0, vga, false, &d) == NvMaxwellStatus::Ok);
    CHECK(d == NvMaxwellPostDecision::Posted);
    CHECK(nvmaxwell_post_decision(chip(0x124), bar0, vga, true, &d) == NvMaxwellStatus::Ok);   // resume: posted again
    CHECK(d == NvMaxwellPostDecision::NeedsPost);
    CHECK(strcmp(nvmaxwell_post_decision_name(d), "needs devinit") == 0);
  }
  for (uint16_t chipset : {0x12b, 0x13b}) {
    nvmaxtest::Bar0 bar0;
    NvVbiosVga vga(bar0, chipset);
    CHECK(nvmaxwell_post_decision(chip(chipset), bar0, vga, false, &d) == NvMaxwellStatus::Ok);
    CHECK(d == NvMaxwellPostDecision::NoDevinit);
    CHECK(bar0.accesses().empty());
  }
  {
    nvmaxtest::Bar0 dead;
    dead.set_dead(true);
    NvVbiosVga vga(dead, 0x117);
    CHECK(nvmaxwell_post_decision(chip(0x117), dead, vga, false, &d) == NvMaxwellStatus::DeviceLost);
    NvVbiosVga wrong(dead, 0x124);
    CHECK(nvmaxwell_post_decision(chip(0x117), dead, wrong, false, &d) == NvMaxwellStatus::BadArgument);
    nvmaxtest::Bar0 pri;
    pri.poke(kDevinitDone, 0xbadf0100);
    NvVbiosVga vga2(pri, 0x134);
    CHECK(nvmaxwell_post_decision(chip(0x134), pri, vga2, false, &d) == NvMaxwellStatus::PrivError);
  }
}

// --- GM107 host devinit ---

constexpr uint32_t kScriptTable = 0x1000, kScript0 = 0x1100, kRomSize = 0x2000;

struct HostRig {
  VbiosBuilder b{kRomSize};
  NvVbiosRom rom;
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  NvVbiosVga vga{bar0, 0x117};
  NvVbiosInitTable init;
  NvVbiosScriptEnvironment env;
  HostRig() {
    b.image(0, kRomSize / 512, kImageTypePcAt, true);
    b.u16(kScriptTable, kScript0);
    b.u16(kScriptTable + 2, 0);
    b.bytes(kScript0, {0x7a, 0x00, 0x30, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x71});   // ZM_REG 0x003000 = 1; DONE
    init.source = NvVbiosInitTable::Source::BitI;
    init.length = 0x10;
    init.script_table = {true, kScriptTable};
    env.bar0 = &bar0;
    env.time = &time;
    env.vga = &vga;
    env.chipset = 0x117;
    env.bios_major = 0x82;
    env.init = &init;
  }
  bool open() {
    env.rom = &rom;
    return rom.open(b.view()) == NvVbiosRomStatus::Ok;
  }
};

void test_host_devinit() {
  {
    HostRig rig;
    CHECK(rig.open());
    NvMaxwellDevinitInputs inputs;
    inputs.scripts = &rig.env;
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(0x117), rig.bar0, rig.time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::Ok);
    CHECK(report.ran);
    CHECK(report.scripts.ok());
    CHECK(rig.bar0.wrote_exactly({{0x003000, 1}}));
    // Posted: nothing runs.
    CHECK(nvmaxwell_devinit(chip(0x117), rig.bar0, rig.time, NvMaxwellPostDecision::Posted, inputs, &report) == NvMaxwellStatus::Ok);
    CHECK(!report.ran);
    CHECK_EQ(rig.bar0.write_count(), 1u);
    // An environment for another BAR0 or chip, or none.
    nvmaxtest::Bar0 other;
    CHECK(nvmaxwell_devinit(chip(0x117), other, rig.time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_devinit(chip(0x118), rig.bar0, rig.time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_devinit(chip(0x117), rig.bar0, rig.time, NvMaxwellPostDecision::NeedsPost, {}, &report) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_devinit(chip(0x117), rig.bar0, rig.time, NvMaxwellPostDecision::NeedsPost, inputs, nullptr) == NvMaxwellStatus::BadArgument);
    CHECK(other.writes().empty());
  }
  {
    HostRig rig;   // a script cut off by the end of the image
    rig.b.u16(kScriptTable, kRomSize - 3);
    rig.b.bytes(kRomSize - 3, {0x7a, 0x00, 0x30});
    CHECK(rig.open());
    NvMaxwellDevinitInputs inputs;
    inputs.scripts = &rig.env;
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(0x117), rig.bar0, rig.time, NvMaxwellPostDecision::NeedsPost, inputs, &report) ==
          NvMaxwellStatus::BadFirmware);
    CHECK(report.scripts.status == NvVbiosScriptStatus::Truncated);
    CHECK(rig.bar0.writes().empty());
  }
}

// --- GM200+ PMU devinit ---

constexpr uint32_t kFalconTable = 0x1100, kDevinitApp = 0x1200, kPreOsApp = 0x1400, kTables = 0x1600, kBootScripts = 0x1700;

void pmu_descriptor(VbiosBuilder& b, uint32_t at, uint32_t init, uint32_t args, uint32_t imem_base, uint8_t seed) {
  b.u32(at + 0x08, init);
  b.u32(at + 0x0c, args);
  b.u32(at + 0x10, imem_base);
  b.u32(at + 0x18, 0);
  b.u32(at + 0x1c, 0x40);      // boot code: 0x40 bytes
  b.u32(at + 0x20, 0x80);      // main code: 0x80 bytes
  b.u32(at + 0x24, 0xc0);      // data at d + 0x30 + 0xc0
  b.u32(at + 0x28, 0x400);
  b.u32(at + 0x2c, 0x10);
  for (uint32_t i = 0; i < 0xd0; ++i) b.u8(at + 0x30 + i, static_cast<uint8_t>(seed + i));
}

VbiosBuilder pmu_image(bool with_devinit = true) {
  VbiosBuilder b(kRomSize);
  b.image(0, kRomSize / 512, kImageTypePcAt, true);
  b.bytes(kFalconTable, {1, 6, 6, 2, 2, 0x3c});
  b.bytes(kFalconTable + 6, {with_devinit ? kFalconAppDevinit : uint8_t{0x02}, 0});
  b.u32(kFalconTable + 8, kDevinitApp);
  b.bytes(kFalconTable + 12, {kFalconAppPreOs, 0});
  b.u32(kFalconTable + 14, kPreOsApp);
  pmu_descriptor(b, kDevinitApp, 0x100, 0x800, 0x0, 0x10);
  pmu_descriptor(b, kPreOsApp, 0x200, 0x900, 0x1000, 0x80);
  for (uint32_t i = 0; i < 0x20; ++i) b.u8(kTables + i, static_cast<uint8_t>(0xe0 + i));
  for (uint32_t i = 0; i < 0x10; ++i) b.u8(kBootScripts + i, static_cast<uint8_t>(0x30 + i));
  return b;
}

NvVbiosInitTable pmu_init_table() {
  NvVbiosInitTable t;
  t.source = NvVbiosInitTable::Source::BitI;
  t.length = 0x1c;
  t.has_pmu_images = true;
  t.devinit_image = {true, kTables};
  t.devinit_image_size = {true, 0x20};
  t.boot_scripts = {true, kBootScripts};
  t.boot_scripts_size = {true, 0x10};
  return t;
}

// The PMU as 7.2 describes it: DMEM behind 0x10a1c0 / 0x10a1c4 (bit 24 auto-increment), IMEM writes only logged, mailbox bit 13 set when
// the CPU is started (unless `completes` is false). PMC_BOOT_0 reads the chip.
class Pmu final : public nvmaxtest::Bar0 {
 public:
  explicit Pmu(uint16_t chipset) : dmem(0x10000, 0) { poke(reg::kPmcBoot0, nvmaxtest::boot0(chipset)); poke(reg::kPmcEnable, 0xffffffff); }
  std::vector<uint8_t> dmem;
  bool completes = true;
  uint32_t starts = 0;
  uint32_t word(uint32_t at) const {
    return uint32_t{dmem[at]} | uint32_t{dmem[at + 1]} << 8 | uint32_t{dmem[at + 2]} << 16 | uint32_t{dmem[at + 3]} << 24;
  }
  void set_word(uint32_t at, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) dmem[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset == 0x10a1c4) {
      const uint32_t v = word(address_ & 0xfffc);
      if (increment_) address_ += 4;
      return v;
    }
    return nvmaxtest::Bar0::read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    nvmaxtest::Bar0::write(offset, bytes, value);
    if (offset == 0x10a1c0) {
      address_ = static_cast<uint32_t>(value & 0xfffc);
      increment_ = (value & 0x01000000) != 0;
    } else if (offset == 0x10a1c4) {
      set_word(address_ & 0xfffc, static_cast<uint32_t>(value));
      if (increment_) address_ += 4;
    } else if (offset == 0x10a100 && value == 2) {
      ++starts;
      if (completes) poke(0x10a040, peek(0x10a040) | 0x2000);
    }
  }

 private:
  uint32_t address_ = 0;
  bool increment_ = false;
};

void args(Pmu& pmu) {
  pmu.set_word(0x808, 0x900);   // args + 0x08: the slot table P
  pmu.set_word(0x908, 0xa00);   // P + 0x08: the opcode tables
  pmu.set_word(0x910, 0xb00);   // P + 0x10: the boot scripts
}

void test_pmu_devinit() {
  const VbiosBuilder image = pmu_image();
  NvVbiosRom rom;
  CHECK(rom.open(image.view()) == NvVbiosRomStatus::Ok);
  NvVbiosFalconTable falcons;
  CHECK(parse_falcon_table(rom, kFalconTable, &falcons) == NvVbiosTableStatus::Ok);
  const NvVbiosInitTable init = pmu_init_table();
  NvMaxwellDevinitInputs inputs;
  inputs.rom = &rom;
  inputs.init = &init;
  inputs.falcons = &falcons;

  for (uint16_t chipset : {0x120, 0x124, 0x126, 0x130}) {   // PMC_ENABLE bit 0x2000 resets the PMU
    Pmu pmu(chipset);
    FakeDriverTime time;
    args(pmu);
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(chipset), pmu, time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::Ok);
    CHECK(report.ran);
    CHECK(report.pmu == NvVbiosDevinitStatus::Done);
    CHECK(report.pre_os_started);
    CHECK_EQ(pmu.starts, 2u);
    CHECK_EQ(pmu.word(0xa00), 0xe3e2e1e0u);   // the opcode tables at slot 0x08
    CHECK_EQ(pmu.word(0xb00), 0x33323130u);   // the boot scripts at slot 0x10
    CHECK(pmu.wrote_in_order({{reg::kPmcEnable, 0xffffdfff}, {reg::kPmcEnable, 0xffffffff}, {0x10a040, 0x5000}, {0x10a104, 0x100},
                              {0x10a10c, 0}, {0x10a100, 2}, {0x10a104, 0x200}, {0x10a100, 2}}));
    CHECK(pmu.writes_to(0x10a3c0).empty());
    CHECK(pmu.writes_to(0x000260).empty());   // section 16: never written
  }
  for (uint16_t chipset : {0x132, 0x134, 0x136, 0x137, 0x138}) {   // the falcon's own engine reset (0x3c0 bit 0)
    Pmu pmu(chipset);
    FakeDriverTime time;
    args(pmu);
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(chipset), pmu, time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::Ok);
    const auto engine = pmu.writes_to(0x10a3c0);
    CHECK(engine.size() >= 2 && (engine[0] & 1) == 1 && (engine[1] & 1) == 0);
    CHECK(pmu.writes_to(reg::kPmcEnable).empty());
    CHECK(pmu.wrote_in_order({{0x10a3c0, 1}, {0x10a3c0, 0}, {0x10a040, 0x5000}, {0x10a100, 2}}));
  }
  {
    Pmu pmu(0x124);
    FakeDriverTime time;
    args(pmu);
    pmu.completes = false;
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::Timeout);
    CHECK(!report.pre_os_started);
    CHECK(time.total_delay_us() >= 2'000'000);
    CHECK_EQ(pmu.starts, 1u);
  }
  {
    Pmu pmu(0x124);
    FakeDriverTime time;
    pmu.poke(0x10a10c, 0x6);   // the memory scrub never finishes: the reset fails
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, inputs, &report) == NvMaxwellStatus::Timeout);
    CHECK(report.pmu == NvVbiosDevinitStatus::ResetFailed);
    CHECK(report.pmu_reset == hardware::nv_falcon::NvFalconStatus::Timeout);
    CHECK_EQ(pmu.starts, 0u);
  }
  {
    const VbiosBuilder without = pmu_image(false);
    NvVbiosRom rom2;
    CHECK(rom2.open(without.view()) == NvVbiosRomStatus::Ok);
    NvVbiosFalconTable falcons2;
    CHECK(parse_falcon_table(rom2, kFalconTable, &falcons2) == NvVbiosTableStatus::Ok);
    NvMaxwellDevinitInputs in2 = inputs;
    in2.rom = &rom2;
    in2.falcons = &falcons2;
    Pmu pmu(0x124);
    FakeDriverTime time;
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, in2, &report) == NvMaxwellStatus::NoFirmware);
    NvVbiosInitTable no_images = init;
    no_images.has_pmu_images = false;
    in2 = inputs;
    in2.init = &no_images;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, in2, &report) == NvMaxwellStatus::NoFirmware);
    NvVbiosInitTable long_scripts = init;
    long_scripts.boot_scripts_size = {true, 0xff00};
    in2.init = &long_scripts;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, in2, &report) == NvMaxwellStatus::BadFirmware);
    // An image without BIT 'p' (the falcon table) or BIT 'I' cannot post the GPU (7.2 step 1): NoFirmware. No image at all is the
    // caller's mistake.
    in2 = inputs;
    in2.falcons = nullptr;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, in2, &report) == NvMaxwellStatus::NoFirmware);
    in2 = inputs;
    in2.init = nullptr;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, in2, &report) == NvMaxwellStatus::NoFirmware);
    in2 = inputs;
    in2.rom = nullptr;
    CHECK(nvmaxwell_devinit(chip(0x124), pmu, time, NvMaxwellPostDecision::NeedsPost, in2, &report) == NvMaxwellStatus::BadArgument);
  }
  {
    // Tegra: nothing to post whatever the decision says.
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    NvMaxwellDevinitReport report;
    CHECK(nvmaxwell_devinit(chip(0x12b), bar0, time, NvMaxwellPostDecision::NeedsPost, {}, &report) == NvMaxwellStatus::Ok);
    CHECK(!report.ran);
    CHECK(bar0.accesses().empty());
  }
}

}  // namespace

int main() {
  test_engines();
  test_post_decision();
  test_host_devinit();
  test_pmu_devinit();
  return nvmaxtest::report("NvMaxwellDevinitTest");
}
