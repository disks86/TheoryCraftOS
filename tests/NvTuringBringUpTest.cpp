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

// NvTuringBringUp against register models built from docs/Hardware/Nvidia/TuringAndLater.md: the GFW and FSP boot waits of 7.1 (every
// timeout, a dead device), the PMC writes of 5.1 and 7.2 step 1 and the engine reset sequence, the device information tables of 4.4 in
// the Turing and Ampere layouts (words built here from the document's bit positions), the PRAMIN window of 4.3 against MemoryAndFifo's
// window, VRAM size by the 5.5 formulas, the VPR bit and the FB set-up writes of 7.2 step 3.
#include "FakeDriverTime.hpp"
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"

using namespace hardware::nv_turing;
namespace mf = hardware::nv_memfifo;
using S = NvTuringBringUpStatus;
using K = NvTuringEngineKind;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

uint32_t boot0_for(uint16_t chipset) {
  const uint32_t arch = chipset >> 4;
  return ((arch & 0x1f) << 24) | (((arch >> 5) & 1) << 8) | ((chipset & 0xf) << 20) | 0xa1;
}

void gfw_boot() {
  // 7.1: the progress register is read only once 0x118128 bit 0 is set; 0xff in bits 7:0 ends the wait.
  for (uint16_t chipset : {0x162, 0x168, 0x172, 0x170, 0x194}) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0x118128).reset_value(0);
    bar0.define(0x118234).reset_value(0x12);
    const uint64_t start = time.now_us();
    time.at(20'000, [&] { bar0.poke(0x118128, 1); });
    time.at(30'000, [&] { bar0.poke(0x118234, 0x55aa00ff); });
    CHECK(nv_turing_wait_firmware_boot(chip(chipset), bar0, time) == S::Ok);
    CHECK(time.now_us() - start >= 30'000 && time.now_us() - start < 32'000);   // seen within one 1 ms poll
    CHECK(bar0.writes().empty());
    // Not read before the mask allowed it: the first reads are of 0x118128 only.
    const auto accesses = bar0.accesses();
    CHECK(!accesses.empty() && accesses[0].offset == 0x118128);
    bool mask_open = false, progress_before_mask = false;
    for (const auto& a : accesses) {
      if (a.offset == 0x118128) mask_open = (a.value & 1) != 0;
      if (a.offset == 0x118234 && !mask_open) progress_before_mask = true;   // read while the mask said it was not readable
    }
    CHECK(!progress_before_mask);
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0x118128).reset_value(1);
    bar0.define(0x118234).reset_value(0xfe);
    const uint64_t start = time.now_us();
    CHECK(nv_turing_wait_firmware_boot(chip(0x164), bar0, time) == S::Timeout);
    CHECK(time.now_us() - start >= 4'000'000 && time.now_us() - start < 4'002'000);   // 4 s, every 1 ms
    CHECK(time.delay_count() >= 3900);
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0x118128).reset_value(0);
    CHECK(nv_turing_wait_firmware_boot(chip(0x164), bar0, time) == S::Timeout);   // the mask never opens
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.set_dead(true);
    CHECK(nv_turing_wait_firmware_boot(chip(0x164), bar0, time) == S::Dead);
  }
  // Hopper and Blackwell: the FSP boot status register (0x0200bc GH100 and GB10x, 0xad00bc GB20x) reads 0xff.
  struct Fsp {
    uint16_t chipset;
    uint32_t reg;
  };
  for (const Fsp f : {Fsp{0x180, 0x0200bc}, Fsp{0x1a0, 0x0200bc}, Fsp{0x1b2, 0xad00bc}, Fsp{0x1b7, 0xad00bc}}) {
    CHECK(nv_turing_platform(chip(f.chipset)).fsp_boot_status == f.reg);
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(f.reg).reset_value(0x3);
    const uint64_t start = time.now_us();
    time.at(50'000, [&] { bar0.poke(f.reg, 0xff); });
    CHECK(nv_turing_wait_firmware_boot(chip(f.chipset), bar0, time) == S::Ok);
    CHECK(time.now_us() - start >= 50'000 && time.now_us() - start < 52'000);
    CHECK(bar0.read_count(0x118234) == 0);
    drivertest::RegisterModel never("bar0", 0x1000000);
    drivertest::FakeDriverTime time2;
    never.define(f.reg).reset_value(0x3);
    CHECK(nv_turing_wait_firmware_boot(chip(f.chipset), never, time2) == S::Timeout);
    drivertest::RegisterModel dead("bar0", 0x1000000);
    dead.set_dead(true);
    drivertest::FakeDriverTime time3;
    CHECK(nv_turing_wait_firmware_boot(chip(f.chipset), dead, time3) == S::Dead);
  }
}

void pmc() {
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x000000).reset_value(boot0_for(0x164)).read_only();
    bar0.define(0x000200).reset_value(0x40001100);
    CHECK(nv_turing_pmc_enable_all(chip(0x164), bar0) == S::Ok);
    CHECK(bar0.wrote_exactly({{0x000200, 0xffffffffu}}));   // Turing: 0x000600 is not written
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x000000).reset_value(boot0_for(0x174)).read_only();
    bar0.define(0x000200).reset_value(0);
    bar0.define(0x000600).reset_value(0);
    CHECK(nv_turing_pmc_enable_all(chip(0x174), bar0) == S::Ok);
    CHECK(bar0.wrote_exactly({{0x000200, 0xffffffffu}, {0x000600, 0xffffffffu}}));
  }
  for (uint16_t gsp_only : {0x170, 0x192, 0x180, 0x1b2}) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    CHECK(nv_turing_pmc_enable_all(chip(gsp_only), bar0) == S::Unsupported);
    CHECK(nv_turing_reset_engine(chip(gsp_only), bar0, 3) == S::Unsupported);
    CHECK(bar0.writes().empty());
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.set_dead(true);
    CHECK(nv_turing_pmc_enable_all(chip(0x164), bar0) == S::Dead);
  }
  // 5.1: clear the bit, read twice, set the bit, read twice; Turing in 0x000200, GA102 in 0x000600.
  struct Reset {
    uint16_t chipset;
    uint32_t reg;
  };
  for (const Reset r : {Reset{0x162, 0x000200}, Reset{0x176, 0x000600}}) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x000000).reset_value(boot0_for(r.chipset)).read_only();
    bar0.define(0x000200).reset_value(0xffffffffu);
    bar0.define(0x000600).reset_value(0xffffffffu);
    CHECK(nv_turing_reset_engine(chip(r.chipset), bar0, 12) == S::Ok);
    CHECK(bar0.wrote_exactly({{r.reg, 0xffffefffu}, {r.reg, 0xffffffffu}}));
    // The order of accesses to the register: read, write, read, read, write, read, read.
    std::vector<bool> pattern;
    for (const auto& a : bar0.accesses()) {
      if (a.offset == r.reg) pattern.push_back(a.write);
    }
    CHECK((pattern == std::vector<bool>{false, true, false, false, true, false, false}));
    CHECK(nv_turing_reset_engine(chip(r.chipset), bar0, 32) == S::BadArgument);
    CHECK(nv_turing_reset_engine(chip(r.chipset), bar0, 31) == S::Ok);
    CHECK(bar0.writes_to(r.reg).size() == 4 && bar0.writes_to(r.reg)[2] == 0x7fffffffu);
    CHECK(bar0.violations().empty());
  }
  {
    // A unit whose bit was off stays as the rest of the register was: only its own bit is pulsed.
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x000000).reset_value(boot0_for(0x164)).read_only();
    bar0.define(0x000200).reset_value(0x00f0000f);
    CHECK(nv_turing_reset_engine(chip(0x164), bar0, 2) == S::Ok);
    CHECK(bar0.wrote_exactly({{0x000200, 0x00f0000bu}, {0x000200, 0x00f0000fu}}));
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.set_dead(true);
    CHECK(nv_turing_reset_engine(chip(0x164), bar0, 2) == S::Dead);
  }
}

// ---- 4.4 device information tables ----

// Turing words (4.4): kind in bits 1:0, bit 31 chains.
uint32_t tu_type(uint32_t type, bool chain = true) { return (type << 2) | 3u | (chain ? 1u << 31 : 0); }
uint32_t tu_data(uint32_t instance, uint32_t base, bool chain = true, int fault_id = -1) {
  uint32_t w = 1u | (instance << 26) | (base & 0x00fff000u) | (chain ? 1u << 31 : 0);
  if (fault_id >= 0) w |= (1u << 2) | (uint32_t(fault_id) << 3);
  return w;
}
uint32_t tu_enum(uint32_t engine_id, uint32_t runlist, uint32_t intr, uint32_t reset) {
  return 2u | (1u << 5) | (engine_id << 26) | (1u << 4) | (runlist << 21) | (1u << 3) | (intr << 15) | (1u << 2) | (reset << 9);
}

void turing_table(drivertest::RegisterModel& bar0, const std::vector<std::vector<uint32_t>>& entries) {
  uint32_t i = 0;
  for (const auto& entry : entries) {
    for (uint32_t w : entry) bar0.define(0x022700 + 4 * i++).reset_value(w);
  }
  while (i < 64) bar0.define(0x022700 + 4 * i++).reset_value(0);
}

void engines_turing() {
  const NvTuringChip& tu = chip(0x164);
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  turing_table(bar0, {
      {tu_type(0x00), tu_data(0, 0x400000), tu_enum(0, 0, 12, 12)},                 // GR
      {tu_type(0x13), tu_data(0, 0x104000), tu_enum(1, 1, 5, 6)},                   // CE0 (Turing numbering)
      {tu_type(0x13), tu_data(2, 0x104000), tu_enum(2, 2, 7, 7)},                   // CE2
      {tu_type(0x02), tu_data(0, 0x000000), tu_enum(3, 3, 8, 8)},                   // CE1 under the older type 2
      {tu_type(0x10), tu_data(1, 0x84c000), tu_enum(4, 4, 16, 17)},                 // NVDEC1
      {tu_type(0x0e), tu_data(0, 0x1c2000), tu_enum(5, 5, 18, 18)},                 // NVENC0
      {tu_type(0x0f), tu_data(0, 0x1c3000), tu_enum(6, 6, 19, 19)},                 // NVENC1
      {tu_type(0x0d), tu_data(0, 0x840000), tu_enum(7, 7, 14, 22)},                 // SEC2
      {tu_type(0x14), tu_data(0, 0x110000), tu_enum(8, 8, 15, 23)},                 // GSP
      {tu_type(0x30), tu_data(0, 0x000000), tu_enum(9, 9, 20, 24)},                 // a type this family does not name
  });
  NvTuringEngines engines;
  CHECK(nv_turing_read_engines(tu, bar0, &engines) == S::Ok);
  CHECK(engines.topology.count == 10);
  CHECK(engines.graphics == 1);
  CHECK(engines.copy_mask == 0x7);
  CHECK(engines.nvdec_mask == 0x2 && engines.nvenc_mask == 0x3 && engines.nvjpg_mask == 0 && engines.ofa_mask == 0);
  CHECK(engines.sec2 && engines.gsp && !engines.ioctrl && !engines.fla);
  CHECK(engines.other == 1);
  const auto* gr = engines.find(tu, K::Graphics, 0);
  CHECK(gr != nullptr && gr->has_reset && gr->reset == 12 && gr->mmio_base == 0x400000);
  const auto* ce1 = engines.find(tu, K::Copy, 1);
  CHECK(ce1 != nullptr && ce1->runlist == 3);
  const auto* nvenc1 = engines.find(tu, K::Nvenc, 1);
  CHECK(nvenc1 != nullptr && nvenc1->reset == 19);
  CHECK(engines.find(tu, K::Nvdec, 0) == nullptr);
  CHECK(bar0.writes().empty());

  // An instance beyond the architectural limit (NVDEC header slots: 3 on Turing, 13.1).
  drivertest::RegisterModel bad("bar0", 0x1000000);
  turing_table(bad, {{tu_type(0x10), tu_data(3, 0x84c000), tu_enum(4, 4, 16, 17)}});
  CHECK(nv_turing_read_engines(tu, bad, &engines) == S::Mismatch);
  CHECK(engines.nvdec_mask == 0);

  drivertest::RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  CHECK(nv_turing_read_engines(tu, dead, &engines) != S::Ok);
}

// Ampere and later (4.4): the word count is 0x0224fc >> 20, the words start at 0x022800.
void engines_ampere() {
  const NvTuringChip& ga = chip(0x174);
  auto w0 = [](uint32_t type, uint32_t instance, uint32_t fault) { return (1u << 31) | (type << 24) | (instance << 16) | fault; };
  auto w1 = [](uint32_t base, uint32_t reset) { return (1u << 31) | (base & 0x00fff000u) | reset; };
  auto w2 = [](uint32_t runlist, uint32_t index) { return (runlist & 0x00fffc00u) | index; };
  const std::vector<uint32_t> words = {
      w0(0x00, 0, 0x40), w1(0x400000, 8), w2(0x002000, 0),     // GR
      w0(0x13, 0, 0x0f), w1(0x104000, 3), w2(0x002400, 1),     // CE0
      w0(0x13, 4, 0x13), w1(0x104000, 4), w2(0x002800, 0),     // CE4
      w0(0x10, 1, 0x1a), w1(0x848000, 10), w2(0x003000, 0),    // NVDEC1
      0,                                                       // an empty slot
      w0(0x16, 0, 0x28), w1(0x844000, 11), w2(0x003400, 0),    // OFA
      w0(0x17, 0, 0x29), w1(0x000000, 12), w2(0x003800, 0),    // FLA
      w0(0x15, 0, 0x2a), w1(0x842000, 13), w2(0x003c00, 0),    // NVJPG
  };
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  bar0.define(0x0224fc).reset_value(uint32_t(words.size()) << 20);
  for (uint32_t i = 0; i < words.size(); ++i) bar0.define(0x022800 + 4 * i).reset_value(words[i]);
  NvTuringEngines engines;
  CHECK(nv_turing_read_engines(ga, bar0, &engines) == S::Ok);
  CHECK(engines.graphics == 1 && engines.copy_mask == 0x11 && engines.nvdec_mask == 0x2 && engines.ofa_mask == 1 && engines.nvjpg_mask == 1);
  CHECK(engines.fla && !engines.sec2);
  const auto* ce4 = engines.find(ga, K::Copy, 4);
  CHECK(ce4 != nullptr && ce4->has_reset && ce4->reset == 4 && ce4->runlist_block == 0x002800);
  // The older CE numbering is Turing's only: type 1 is not a copy engine on Ampere.
  hardware::nv_memfifo::NvMemFifoEngine old;
  old.type = 1;
  old.has_type = true;
  CHECK(nv_turing_engine_id(ga, old).kind == K::Other);
  CHECK(nv_turing_engine_id(chip(0x162), old).kind == K::Copy);
  // OFA and FLA are not Turing types.
  hardware::nv_memfifo::NvMemFifoEngine ofa;
  ofa.type = 0x16;
  ofa.has_type = true;
  CHECK(nv_turing_engine_id(chip(0x162), ofa).kind == K::Other);
  CHECK(nv_turing_engine_id(ga, ofa).kind == K::Ofa);
  // Copy engine 10 is beyond GA10x's ten header slots.
  hardware::nv_memfifo::NvMemFifoTopology t;
  t.count = 1;
  t.engines[0].type = 0x13;
  t.engines[0].has_type = true;
  t.engines[0].instance = 10;
  CHECK(nv_turing_classify_engines(ga, t, &engines) == S::Mismatch);
  t.engines[0].instance = 9;
  CHECK(nv_turing_classify_engines(ga, t, &engines) == S::Ok && engines.copy_mask == 0x200);
  CHECK(nv_turing_classify_engines(ga, t, nullptr) == S::BadArgument);
  for (K k : {K::Graphics, K::Copy, K::Nvdec, K::Nvenc, K::Nvjpg, K::Ofa, K::Sec2, K::Gsp, K::Ioctrl, K::Fla, K::Other}) {
    CHECK(nv_turing_engine_kind_name(k)[0] != '?');
  }
}

void pramin() {
  // 4.3: BASE = address >> 16 in bits 23:0 (Turing to Ada), 21:0 (Hopper), 22:0 (Blackwell); TARGET 0.
  CHECK(nv_turing_pramin_window(chip(0x164), 0x12345678).value() == 0x1234);
  CHECK(nv_turing_pramin_window(chip(0x164), (uint64_t{1} << 40) - 1).value() == 0xffffff);
  CHECK(!nv_turing_pramin_window(chip(0x164), uint64_t{1} << 40).has_value());
  CHECK(nv_turing_pramin_window(chip(0x180), (uint64_t{1} << 38) - 1).value() == 0x3fffff);
  CHECK(!nv_turing_pramin_window(chip(0x180), uint64_t{1} << 38).has_value());
  CHECK(nv_turing_pramin_window(chip(0x1b2), (uint64_t{1} << 39) - 1).value() == 0x7fffff);
  CHECK(!nv_turing_pramin_window(chip(0x1b2), uint64_t{1} << 39).has_value());
  // MemoryAndFifo's window moves the register this unit's platform facts name, to a base that shows the address (4.3).
  for (uint16_t chipset : {0x164, 0x174, 0x194, 0x180, 0x1b2}) {
    const NvTuringChip& c = chip(chipset);
    const NvTuringPlatform p = nv_turing_platform(c);
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(p.pramin_window_register).reset_value(0);
    const uint64_t address = 0x2345678;
    bar0.define(0x700000 + (address & 0xfffff)).reset_value(0xcafe);
    {
      mf::NvMemFifoPramin window(nv_turing_memfifo_chip(c).value(), bar0);
      uint32_t value = 0;
      CHECK(window.read32(mf::NvMemFifoAperture::Vram, address, &value) && value == 0xcafe);
      const auto writes = bar0.writes_to(p.pramin_window_register);
      CHECK(writes.size() == 1);
      const uint64_t field_mask = (uint64_t{1} << p.pramin_base_bits) - 1;
      const uint64_t base = (writes[0] & field_mask) << 16;
      CHECK(base <= address && address - base < 0x100000);
      if (p.pramin_has_target) CHECK(((writes[0] >> 24) & 3) == 0);
      CHECK(nv_turing_pramin_window(c, base).value() == (writes[0] & field_mask));
    }
    CHECK(bar0.writes_to(p.pramin_window_register).back() == 0);   // restored
  }
}

void vram() {
  // 5.5: size = magnitude << (scale + 20); ECC keeps 15/16; GA102 and later: MiB in 0x1183a4.
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x100ce0).reset_value((8u << 4) | 10u);   // 8 << 30 = 8 GiB
    CHECK(nv_turing_vram_bytes(chip(0x164), bar0).value() == (uint64_t{8} << 30));
    mf::NvMemFifoVram v;
    CHECK(nv_turing_detect_vram(chip(0x164), bar0, &v) == S::Ok && v.size == (uint64_t{8} << 30));
    bar0.poke(0x100ce0, (1u << 30) | (12u << 4) | 10u);   // 12 GiB with ECC
    CHECK(nv_turing_vram_bytes(chip(0x164), bar0).value() == (uint64_t{12} << 30) / 16 * 15);
    CHECK(nv_turing_detect_vram(chip(0x164), bar0, &v) == S::Ok && v.size == (uint64_t{12} << 30) / 16 * 15);
    // GA100 is not GA102-class: it still uses 0x100ce0.
    bar0.poke(0x100ce0, (5u << 4) | 13u);
    CHECK(nv_turing_vram_bytes(chip(0x170), bar0).value() == (uint64_t{5} << 33));
    bar0.poke(0x100ce0, 0);
    CHECK(!nv_turing_vram_bytes(chip(0x164), bar0).has_value());
    CHECK(nv_turing_detect_vram(chip(0x164), bar0, &v) == S::BadVram);
  }
  for (uint16_t chipset : {0x172, 0x194, 0x180, 0x1b2}) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x1183a4).reset_value(24 * 1024);
    CHECK(nv_turing_vram_bytes(chip(chipset), bar0).value() == (uint64_t{24} << 30));
    mf::NvMemFifoVram v;
    CHECK(nv_turing_detect_vram(chip(chipset), bar0, &v) == S::Ok && v.size == (uint64_t{24} << 30));
    CHECK(nv_turing_detect_vram(chip(chipset), bar0, nullptr) == S::BadArgument);
  }
  {
    drivertest::RegisterModel dead("bar0", 0x1000000);
    dead.set_dead(true);
    mf::NvMemFifoVram v;
    CHECK(!nv_turing_vram_bytes(chip(0x164), dead).has_value());
    CHECK(!nv_turing_vram_bytes(chip(0x174), dead).has_value());
    CHECK(nv_turing_detect_vram(chip(0x164), dead, &v) == S::Dead);
  }
  // VPR (7.2 step 2): 0x1fa80c bit 4 on the non-GSP chips; GSP-RM's elsewhere.
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x1fa80c).reset_value(0x10);
    CHECK(nv_turing_vpr_state(chip(0x164), bar0) == mf::NvMemFifoVpr::ScrubRequired);
    CHECK(nv_turing_vpr_state(chip(0x174), bar0) == mf::NvMemFifoVpr::ScrubRequired);
    bar0.poke(0x1fa80c, 0xef);
    CHECK(nv_turing_vpr_state(chip(0x164), bar0) == mf::NvMemFifoVpr::Clear);
    CHECK(nv_turing_vpr_state(chip(0x194), bar0) == mf::NvMemFifoVpr::GspOwned);
    CHECK(nv_turing_vpr_state(chip(0x170), bar0) == mf::NvMemFifoVpr::GspOwned);
  }
}

void fb_setup() {
  // 7.2 step 3 on Turing: flush page >> 8 to 0x100c10, the debug buffers (>> 8, VRAM aperture) to 0x100cc8 / 0x100ccc, 0x100cc4 bits
  // 18:17 = min(size >> 16, 2), then the four HSHUB copies.
  for (uint32_t shift : {16u, 17u}) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x100c80).reset_value(0x00200000);
    bar0.define(0x100c14).reset_value(0);
    bar0.define(0x100cc4).reset_value(0x000000ff);
    bar0.define(0x100cc8).reset_value(0);
    bar0.define(0x100ccc).reset_value(0);
    bar0.define(0x100c10).reset_value(0);
    for (uint32_t r : {0x1fac80u, 0x1facc4u, 0x1facc8u, 0x1facccu}) bar0.define(r).reset_value(0);
    NvTuringFbSetup setup;
    setup.flush_page = 0x7654321000;
    setup.debug_write = 0x20000000;
    setup.debug_read = 0x20020000;
    setup.big_page_shift = shift;
    CHECK(setup.debug_bytes() == (uint64_t{1} << shift));
    CHECK(nv_turing_fb_setup(chip(0x166), bar0, setup) == S::Ok);
    CHECK(bar0.peek(0x100c10) == 0x76543210u);
    CHECK(bar0.peek(0x100cc8) == (0x20000000u >> 8));
    CHECK(bar0.peek(0x100ccc) == (0x20020000u >> 8));
    CHECK(((bar0.peek(0x100cc4) >> 17) & 3) == (shift == 16 ? 1u : 2u));
    CHECK((bar0.peek(0x100cc4) & 0xff) == 0xff);
    CHECK(bar0.peek(0x1fac80) == bar0.peek(0x100c80));
    CHECK(bar0.peek(0x1facc4) == bar0.peek(0x100cc4));
    CHECK(bar0.peek(0x1facc8) == bar0.peek(0x100cc8));
    CHECK(bar0.peek(0x1faccc) == bar0.peek(0x100ccc));
    CHECK(bar0.wrote_in_order({{0x100c10, 0x76543210u}, {0x100cc8, 0x200000u}, {0x1faccc, 0x200200u}}));
  }
  {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    NvTuringFbSetup setup;
    setup.flush_page = 0x1000;
    setup.debug_write = 0x2000;
    setup.debug_read = 0x3000;
    CHECK(nv_turing_fb_setup(chip(0x194), bar0, setup) == S::Unsupported);
    setup.big_page_shift = 12;
    CHECK(nv_turing_fb_setup(chip(0x164), bar0, setup) == S::BadArgument);
    setup.big_page_shift = 16;
    setup.flush_page = 0x1800;
    CHECK(nv_turing_fb_setup(chip(0x164), bar0, setup) == S::BadArgument);
    setup.flush_page = uint64_t{1} << 40;
    CHECK(nv_turing_fb_setup(chip(0x164), bar0, setup) == S::BadArgument);
    setup.flush_page = 0x1000;
    setup.debug_read = 0x3100;
    CHECK(nv_turing_fb_setup(chip(0x164), bar0, setup) == S::BadArgument);
    setup.debug_read = uint64_t{1} << 44;
    CHECK(nv_turing_fb_setup(chip(0x164), bar0, setup) == S::BadArgument);
    CHECK(bar0.writes().empty());   // every refusal before the first write
  }
  for (S s : {S::Ok, S::Timeout, S::Dead, S::Unsupported, S::BadArgument, S::Mismatch, S::BadVram, S::Failed}) {
    CHECK(nv_turing_bring_up_status_name(s)[0] != '?');
  }
  CHECK(nv_turing_memfifo_chip(chip(0x1b2)).has_value());
}

}  // namespace

int main() {
  gfw_boot();
  pmc();
  engines_turing();
  engines_ampere();
  pramin();
  vram();
  fb_setup();
  return nvturingtest::report("NvTuringBringUpTest");
}
