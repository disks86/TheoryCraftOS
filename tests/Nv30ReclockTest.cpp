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

// Curie reclocking of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md section 9 "Memory reclocking (Curie)"): the PLL words of step 1,
// the PLL set of each chip, the active-head test and the vblank holds of step 2, the order of the DRAM and PLL writes of steps 3-5, the reset
// script of step 6 and the release of step 7, a performance level with the core/shader half, and every refusal.
//
// The display side is a model: the sequencer index/data ports of both heads (PRMVIO, +0x2000 for head 1) and the head position register
// 0x600808, which advances on every read of a scanning head and shows vblank (bit 16) for 4 of every 8 reads.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Reclock.hpp"

using namespace hardware::nv_nv30;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;

namespace {

class DisplayModel final : public nv30test::Bar0Hook {
 public:
  bool scanning[2] = {false, false};
  uint8_t sr[2][8] = {};
  uint32_t reads[2] = {0, 0};

  bool hook_read(uint64_t offset, uint8_t bytes, uint64_t* value) override {
    for (uint32_t h = 0; h < 2; ++h) {
      if (bytes == 1 && offset == 0x0c03c5u + 0x2000u * h) {
        *value = sr[h][index_[h] & 7];
        return true;
      }
      if (bytes == 4 && offset == 0x600808u + 0x2000u * h) {
        if (!scanning[h]) {
          *value = 0;
        } else {
          const uint32_t n = reads[h]++;
          *value = (n & 0xfff) | (((n / 4) & 1) << 16);
        }
        return true;
      }
    }
    return false;
  }
  bool hook_write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    for (uint32_t h = 0; h < 2; ++h) {
      if (bytes == 1 && offset == 0x0c03c4u + 0x2000u * h) index_[h] = static_cast<uint8_t>(value);
      if (bytes == 1 && offset == 0x0c03c5u + 0x2000u * h) sr[h][index_[h] & 7] = static_cast<uint8_t>(value);
    }
    return false;   // the register model logs the port writes too, in order with the rest
  }

 private:
  uint8_t index_[2] = {0, 0};
};

struct Scripts final : vb::INvVbiosScriptCall {
  bool result = true;
  std::vector<uint32_t> calls;
  nv30test::Bar0Model* bar0 = nullptr;
  uint64_t writes_at_call = 0;
  bool run_script_at(uint32_t address) override {
    calls.push_back(address);
    writes_at_call = bar0->registers.write_count();
    return result;
  }
};

ev::NvEvoNv04Config display(uint8_t chipset) {
  ev::NvEvoNv04Config config;
  const auto chip = ev::nv_evo_identify_chipset(chipset);
  CHECK(chip.has_value());
  if (chip.has_value()) CHECK(ev::nv_evo_nv04_config(chip.value(), 0x0040, config) == ev::NvEvoStatus::Ok);
  return config;
}

struct Board {
  explicit Board(uint8_t chipset) : chip(nv30test::chip(chipset)), config(display(chipset)), vga(bar0, time, config) {
    bar0.hook = &model;
    scripts.bar0 = &bar0;
    bar0.registers.poke(kNv30PfbRefreshControl, 0x80000123u);
    bar0.registers.poke(kNv30ClockSource, 0x0000c333u);
    bar0.registers.poke(kNv30MemoryControl, 0x0f88eeffu);
  }
  Nv30Chip chip;
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  DisplayModel model;
  ev::NvEvoNv04Config config;
  ev::NvEvoNv04Vga vga;
  Scripts scripts;
};

vb::NvVbiosPllCoefficients coeffs(uint32_t n1, uint32_t m1, uint32_t n2, uint32_t m2, uint32_t p) {
  vb::NvVbiosPllCoefficients c;
  c.n1 = n1, c.m1 = m1, c.n2 = n2, c.m2 = m2, c.p = p;
  return c;
}

void pll_words() {
  vb::NvVbiosPllLimits limits;
  limits.p_bias = 1;
  limits.p_max = 6;
  Nv30MemoryPll pll;
  // Single stage (N2 == M2): bit 8, coef N1 << 8 | M1; post = min(bias + log2P, max).
  CHECK(nv30_memory_pll(coeffs(0x40, 0x0c, 1, 1, 2), limits, &pll) == Nv30Status::Ok);
  CHECK(pll.control == (0x80000000u | 2u << 16 | 3u << 20 | 0x100u) && pll.coefficients == 0x400c);
  // Two stages: bit 30, coef N2 << 24 | M2 << 16 | N1 << 8 | M1; the post divider clamps at the maximum.
  CHECK(nv30_memory_pll(coeffs(0x21, 0x03, 0x17, 0x05, 6), limits, &pll) == Nv30Status::Ok);
  CHECK(pll.control == (0xc0000000u | 6u << 16 | 6u << 20) && pll.coefficients == 0x17052103u);
  CHECK(nv30_memory_pll(coeffs(0, 1, 1, 1, 0), limits, &pll) == Nv30Status::BadArgument);
  CHECK(nv30_memory_pll(coeffs(1, 256, 1, 1, 0), limits, &pll) == Nv30Status::BadArgument);
  CHECK(nv30_memory_pll(coeffs(1, 1, 1, 0, 0), limits, &pll) == Nv30Status::BadArgument);
  CHECK(nv30_memory_pll(coeffs(1, 1, 1, 1, 8), limits, &pll) == Nv30Status::BadArgument);
  limits.p_max = 9;
  limits.p_bias = 4;
  CHECK(nv30_memory_pll(coeffs(1, 1, 1, 1, 5), limits, &pll) == Nv30Status::BadArgument);   // post 9 does not fit its 3 bits
}

void pll_sets() {
  const uint8_t both[] = {0x40, 0x41, 0x42, 0x45, 0x47};
  for (uint8_t c : both) {
    const Nv30MemoryPlls p = nv30_memory_plls(nv30test::chip(c));
    CHECK(p.pll_402c_4044 && p.pll_4038);
  }
  const uint8_t only_4038[] = {0x43, 0x49, 0x4b};
  for (uint8_t c : only_4038) {
    const Nv30MemoryPlls p = nv30_memory_plls(nv30test::chip(c));
    CHECK(!p.pll_402c_4044 && p.pll_4038);
  }
  const uint8_t only_4020[] = {0x44, 0x46, 0x4a};
  for (uint8_t c : only_4020) {
    const Nv30MemoryPlls p = nv30_memory_plls(nv30test::chip(c));
    CHECK(!p.pll_402c_4044 && !p.pll_4038);
  }
}

void reclock_nv40_one_head() {
  Board b(0x40);
  b.model.scanning[0] = true;
  b.model.sr[0][1] = 0x01;
  b.model.sr[1][1] = 0x01;   // head 1 is not scanning: left alone
  const Nv30MemoryPll pll{0xc0362000u, 0x17052103u};
  Nv30ReclockReport report;
  CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0x1234, &b.scripts, &report) == Nv30Status::Ok);
  CHECK(report.active_heads == 1 && report.saved_sr01[0] == 0x01);
  CHECK(report.script_ran && report.script_ok);
  CHECK(b.scripts.calls.size() == 1 && b.scripts.calls[0] == 0x1234);
  // Step 2 then 3-5 in order: SR01 screen off; precharge, refresh twice, auto refresh off, self refresh; gate off, the PLLs, gate on; self
  // refresh off, auto refresh on.
  CHECK(b.bar0.registers.wrote_in_order({{0x0c03c4, 1},
                                         {0x0c03c5, 0x21},
                                         {kNv30PfbPrecharge, 1},
                                         {kNv30PfbRefresh, 1},
                                         {kNv30PfbRefresh, 1},
                                         {kNv30PfbRefreshControl, 0x00000123u},
                                         {kNv30PfbSelfRefresh, 1},
                                         {kNv30ClockSource, 0x00000333u},
                                         {0x004048, 0x17052103u},
                                         {0x004030, 0x17052103u},
                                         {0x00403c, 0x17052103u},
                                         {0x004024, 0x17052103u},
                                         {kNv30ClockSource, 0x0000c333u},
                                         {kNv30PfbSelfRefresh, 0},
                                         {kNv30PfbRefreshControl, 0x80000123u}}));
  // The memory PLL control keeps the bits outside 0xc0771100.
  CHECK(b.bar0.registers.peek(kNv30MemoryControl) == ((0x0f88eeffu & ~kNv30MemoryPllMask) | (0xc0362000u & kNv30MemoryPllMask)));
  CHECK(b.bar0.registers.peek(0x004044) == (0xc0362000u & kNv30MemoryPllMask));
  // The script runs after step 5; SR01 comes back after it (step 7).
  const auto writes = b.bar0.registers.writes();
  CHECK(b.scripts.writes_at_call <= writes.size());
  bool restored_after = false;
  for (uint64_t i = b.scripts.writes_at_call; i < writes.size(); ++i) restored_after |= writes[i].offset == 0x0c03c5 && writes[i].value == 0x01;
  CHECK(restored_after);
  CHECK(b.model.sr[0][1] == 0x01 && b.model.sr[1][1] == 0x01);
  CHECK(b.bar0.registers.writes_to(0x0c23c5).empty());   // head 1 untouched
  // Two 100 us settles at least.
  CHECK(b.time.total_delay_us() >= 200);
}

void reclock_both_heads_and_plls() {
  Board b(0x43);
  b.model.scanning[0] = b.model.scanning[1] = true;
  b.model.sr[1][1] = 0x08;
  const Nv30MemoryPll pll{0x80230100u, 0x400c};
  Nv30ReclockReport report;
  CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0x80, &b.scripts, &report) == Nv30Status::Ok);
  CHECK(report.active_heads == 3 && report.saved_sr01[1] == 0x08);
  CHECK(b.bar0.registers.wrote_in_order({{0x0c23c5, 0x28}, {kNv30PfbPrecharge, 1}, {0x00403c, 0x400c}, {0x004024, 0x400c}, {0x0c23c5, 0x08}}));
  CHECK(b.bar0.registers.writes_to(0x004048).empty() && b.bar0.registers.writes_to(0x004030).empty());   // NV43 has no 0x402c/0x4044 pair
  // NV44: 0x4020 only.
  Board c(0x44);
  CHECK(nv30_reclock_memory(c.chip, c.bar0, c.time, c.vga, pll, 0x80, &c.scripts, &report) == Nv30Status::Ok);
  CHECK(report.active_heads == 0);
  CHECK(c.bar0.registers.writes_to(0x00403c).empty() && c.bar0.registers.writes_to(0x004024).size() == 1);
}

void reclock_screen_off_head_is_inactive() {
  Board b(0x41);
  b.model.scanning[0] = true;
  b.model.sr[0][1] = 0x21;   // the position moves but the screen is off: not held, not restored
  Nv30ReclockReport report;
  CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, Nv30MemoryPll{0x80000100u, 0x0101}, 0x10, &b.scripts, &report) == Nv30Status::Ok);
  CHECK(report.active_heads == 0);
  CHECK(b.bar0.registers.writes_to(0x0c03c5).empty());
}

void reclock_failures() {
  const Nv30MemoryPll pll{0x80000100u, 0x0101};
  Nv30ReclockReport report;
  {
    // Rankine and the IGPs: nothing is written.
    const uint8_t refused[] = {0x30, 0x34, 0x36, 0x4e, 0x63};
    for (uint8_t c : refused) {
      Board b(c);
      CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0x10, &b.scripts, &report) == Nv30Status::Unsupported);
      CHECK(b.bar0.registers.write_count() == 0);
    }
  }
  {
    Board b(0x40);
    CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0, &b.scripts, &report) == Nv30Status::BadArgument);
    CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0x10, nullptr, &report) == Nv30Status::BadArgument);
    CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, Nv30MemoryPll{0x100, 0x101}, 0x10, &b.scripts, &report) == Nv30Status::BadArgument);
    CHECK(b.bar0.registers.write_count() == 0);
  }
  {
    Board b(0x40);
    b.model.scanning[0] = true;
    b.model.sr[0][1] = 0x01;
    // The position moves (an active head) but its vblank never ends: nothing past step 2 happens.
    struct Stuck final : nv30test::Bar0Hook {
      DisplayModel* inner = nullptr;
      uint32_t n = 0;
      bool hook_read(uint64_t offset, uint8_t bytes, uint64_t* value) override {
        if (bytes == 4 && offset == 0x600808) {
          *value = 0x10000 | (n++ & 0xfff);
          return true;
        }
        return inner->hook_read(offset, bytes, value);
      }
      bool hook_write(uint64_t offset, uint8_t bytes, uint64_t value) override { return inner->hook_write(offset, bytes, value); }
    } stuck;
    stuck.inner = &b.model;
    b.bar0.hook = &stuck;
    CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0x10, &b.scripts, &report) == Nv30Status::Timeout);
    CHECK(report.active_heads == 0);
    CHECK(b.bar0.registers.writes_to(kNv30PfbSelfRefresh).empty() && b.bar0.registers.writes_to(0x004024).empty());
    CHECK(b.scripts.calls.empty());
    CHECK(b.model.sr[0][1] == 0x01);
    b.bar0.hook = &b.model;
  }
  {
    // The reset script fails: the clock has changed, the displays are released, the caller learns of it.
    Board b(0x47);
    b.model.scanning[0] = true;
    b.model.sr[0][1] = 0x00;
    b.scripts.result = false;
    CHECK(nv30_reclock_memory(b.chip, b.bar0, b.time, b.vga, pll, 0x10, &b.scripts, &report) == Nv30Status::BadArgument);
    CHECK(report.script_ran && !report.script_ok);
    CHECK(b.model.sr[0][1] == 0x00);
    CHECK(b.bar0.registers.writes_to(kNv30PfbSelfRefresh).size() == 2);
  }
}

void performance_level() {
  Board b(0x49);
  Nv30PerformanceLevel level;
  CHECK(nv30_curie_clock_plan(coeffs(0x30, 0x04, 1, 1, 1), nullptr, &level.core_shader) == Nv30Status::Ok);
  const Nv30MemoryPll memory{0x80110100u, 0x2002};
  level.memory = &memory;
  Nv30ReclockReport report;
  CHECK(nv30_set_performance_level(b.chip, b.bar0, b.time, b.vga, level, 0x20, &b.scripts, &report) == Nv30Status::Ok);
  // Core first (source select last of its own sequence), then the memory steps.
  CHECK(b.bar0.registers.wrote_in_order({{kNv30CoreCoefficients, 0x3004}, {kNv30PfbPrecharge, 1}, {0x004024, 0x2002}}));
  CHECK(b.scripts.calls.size() == 1);
  // Without memory only the core and shader change.
  Board c(0x49);
  level.memory = nullptr;
  CHECK(nv30_set_performance_level(c.chip, c.bar0, c.time, c.vga, level, 0, nullptr, &report) == Nv30Status::Ok);
  CHECK(c.bar0.registers.writes_to(kNv30PfbPrecharge).empty());
  // Refusals change nothing.
  Board d(0x4e);
  level.memory = &memory;
  CHECK(nv30_set_performance_level(d.chip, d.bar0, d.time, d.vga, level, 0x20, &d.scripts, &report) == Nv30Status::Unsupported);
  CHECK(d.bar0.registers.write_count() == 0);
  Board e(0x49);
  CHECK(nv30_set_performance_level(e.chip, e.bar0, e.time, e.vga, level, 0, &e.scripts, &report) == Nv30Status::BadArgument);
  Nv30PerformanceLevel bad;
  CHECK(nv30_set_performance_level(e.chip, e.bar0, e.time, e.vga, bad, 0, nullptr, &report) == Nv30Status::BadArgument);
  bad.core_shader = level.core_shader;
  bad.core_shader.select = 0x223;   // a shader source with no shader PLL
  CHECK(nv30_set_performance_level(e.chip, e.bar0, e.time, e.vga, bad, 0, nullptr, &report) == Nv30Status::BadArgument);
  CHECK(e.bar0.registers.write_count() == 0);
  Board f(0x35);
  CHECK(nv30_set_performance_level(f.chip, f.bar0, f.time, f.vga, level, 0x20, &f.scripts, &report) == Nv30Status::Unsupported);
}

}  // namespace

int main() {
  pll_words();
  pll_sets();
  reclock_nv40_one_head();
  reclock_both_heads_and_plls();
  reclock_screen_off_head_is_inactive();
  reclock_failures();
  performance_level();
  return nv30test::report("Nv30ReclockTest");
}
