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

// The PLLs of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md section 15) against the register model: the Curie read-back formulas and
// source select worked by hand, the Rankine read-back through the NV04 decode, the Curie core/shader plan and its programming order with
// the 5 ms wait, and the three write procedures of "Writing a PLL" as exact register sequences (low registers with and without MPLL,
// the NV34 single register raising and lowering, the high registers), each with its skip rule and its refusals.
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pll.hpp"

using namespace hardware::nv_nv30;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;

namespace {

ev::NvEvoNv04Config display(uint8_t chipset) {
  ev::NvEvoNv04Config config;
  const auto chip = ev::nv_evo_identify_chipset(chipset);
  CHECK(chip.has_value());
  if (chip.has_value()) CHECK(ev::nv_evo_nv04_config(chip.value(), 0x0300, config) == ev::NvEvoStatus::Ok);
  return config;
}

vb::NvVbiosPllCoefficients coeffs(uint32_t n1, uint32_t m1, uint32_t n2, uint32_t m2, uint32_t p) {
  vb::NvVbiosPllCoefficients c;
  c.n1 = n1;
  c.m1 = m1;
  c.n2 = n2;
  c.m2 = m2;
  c.p = p;
  return c;
}

void read_back() {
  // Worked from section 15 with a 27 MHz reference.
  CHECK(nv30_curie_single_khz(0x80031b05, 27000) == 27000u * 27 / 5 / 8);
  CHECK(nv30_curie_single_khz(0x00031b05, 27000) == 0);   // off
  CHECK(nv30_curie_single_khz(0x80031b00, 27000) == 0);   // M 0
  CHECK(nv30_curie_double_khz(0xc0010000, 0x04021403, 27000) == 180000);   // 27000 * 20 / 3 * 4 / 2 >> 1
  CHECK(nv30_curie_double_khz(0xc0010100, 0x04021403, 27000) == 90000);    // second stage bypassed
  CHECK(nv30_curie_double_khz(0x80010000, 0x04021403, 27000) == 90000);    // not two-stage mode
  CHECK(nv30_curie_double_khz(0x40010000, 0x04021403, 27000) == 0);
  CHECK(nv30_curie_double_khz(0xc0000000, 0x04001403, 27000) == 0);        // M2 0
  // Curie: 0x00c040 picks the sources.
  {
    nv30test::Bar0Model bar0;
    bar0.registers.poke(0x004000, 0xc0010000);
    bar0.registers.poke(0x004004, 0x04021403);
    bar0.registers.poke(0x004008, 0x80031b05);
    bar0.registers.poke(0x004020, 0x80000000);
    bar0.registers.poke(0x004024, 0x00000a01);
    bar0.registers.poke(0x00c040, 0x23);
    const Nv30Clocks c = nv30_read_clocks(nv30test::chip(0x43), bar0, display(0x43), 27000);
    CHECK(c.core_khz == 180000 && c.shader_khz == 18225 && c.memory_khz == 270000);
    CHECK(c.core_source_known && c.shader_source_known);
    bar0.registers.poke(0x00c040, 0x31);
    const Nv30Clocks d = nv30_read_clocks(nv30test::chip(0x43), bar0, display(0x43), 27000);
    CHECK(!d.core_source_known && d.core_khz == 0 && d.shader_khz == 180000);
    // Reference from the straps: bit 22 = 27 MHz.
    bar0.registers.poke(0x101000, 1u << 22);
    bar0.registers.poke(0x00c040, 0x33);
    CHECK(nv30_read_clocks(nv30test::chip(0x43), bar0, display(0x43), 0).core_khz == 180000);
  }
  // Rankine: the NV04 registers, written with the high-register procedure and read back.
  for (uint8_t chipset : {0x30, 0x31, 0x34, 0x35, 0x36}) {
    nv30test::Bar0Model bar0;
    const ev::NvEvoNv04Config cfg = display(chipset);
    Nv30PllWriter writer(bar0, cfg, chipset);
    const bool single = chipset == 0x34;
    const vb::NvVbiosPllCoefficients core = single ? coeffs(40, 3, 1, 1, 1) : coeffs(40, 3, 5, 2, 1);
    const vb::NvVbiosPllCoefficients mem = coeffs(50, 4, 1, 1, 0);
    CHECK(writer.write(0x680500, core, nullptr) == Nv30Status::Ok);
    CHECK(writer.write(0x680504, mem, nullptr) == Nv30Status::Ok);
    const Nv30Clocks c = nv30_read_clocks(nv30test::chip(chipset), bar0, cfg, 13500);
    const uint32_t core_khz = single ? 13500u * 40 / 3 / 2 : 13500u * 40 * 5 / (3 * 2) / 2;
    CHECK(c.core_khz == core_khz);
    CHECK(c.shader_khz == c.core_khz);
    CHECK(c.memory_khz == 13500u * 50 / 4);
  }
}

void curie_plan_and_program() {
  Nv30CurieClockPlan plan;
  CHECK(nv30_curie_clock_plan(coeffs(30, 2, 1, 1, 1), nullptr, &plan) == Nv30Status::Ok);
  CHECK(plan.core_control == 0x80010100 && plan.core_coefficients == 0x1e02 && plan.shader_control == 0 && plan.select == 0x333);
  const vb::NvVbiosPllCoefficients shader = coeffs(25, 2, 1, 1, 2);
  CHECK(nv30_curie_clock_plan(coeffs(20, 3, 4, 2, 1), &shader, &plan) == Nv30Status::Ok);
  CHECK(plan.core_control == 0xc0010000 && plan.core_coefficients == 0x04021403);
  CHECK(plan.shader_control == 0xc0021902 && plan.select == 0x223);
  const vb::NvVbiosPllCoefficients two_stage_shader = coeffs(25, 2, 3, 2, 2);
  CHECK(nv30_curie_clock_plan(coeffs(20, 3, 4, 2, 1), &two_stage_shader, &plan) == Nv30Status::BadArgument);
  CHECK(nv30_curie_clock_plan(coeffs(256, 3, 1, 1, 1), nullptr, &plan) == Nv30Status::BadArgument);
  CHECK(nv30_curie_clock_plan(coeffs(20, 0, 1, 1, 1), nullptr, &plan) == Nv30Status::BadArgument);
  CHECK(nv30_curie_clock_plan(coeffs(20, 3, 1, 1, 8), nullptr, &plan) == Nv30Status::BadArgument);
  // Step 3 in order, the 5 ms wait before the source switch.
  CHECK(nv30_curie_clock_plan(coeffs(20, 3, 4, 2, 1), &shader, &plan) == Nv30Status::Ok);
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  bar0.registers.poke(0x00c040, 0x00010333);
  bar0.registers.poke(0x004000, 0x0008ff00);
  bar0.registers.poke(0x004008, 0x00380000);
  time.at(kNv30CurieClockWaitUs - 1, [&] { CHECK(bar0.registers.peek(0x00c040) == 0x00010000); });
  nv30_curie_program_clocks(bar0, time, plan);
  CHECK(bar0.registers.wrote_exactly({{0x00c040, 0x00010000}, {0x004004, 0x04021403}, {0x004000, 0xc009fe00}, {0x004008, 0xc03a1902},
                                      {0x00c040, 0x00010223}}));
  CHECK(bar0.registers.peek(0x004000) == ((0x0008ff00u & ~0xc0070100u) | 0xc0010000u));
  CHECK(bar0.registers.peek(0x004008) == ((0x00380000u & ~0xc007ffffu) | 0xc0021902u));
  CHECK(time.total_delay_us() >= kNv30CurieClockWaitUs);
  // Core coefficients: below the first VCO's maximum one stage, whatever the limits allow.
  vb::NvVbiosPllLimits limits;
  limits.vco1_min = 100000;
  limits.vco1_max = 400000;
  limits.vco2_min = 400000;
  limits.vco2_max = 1000000;
  limits.vco1_in_min = 1000;
  limits.vco1_in_max = 27000;
  limits.vco2_in_min = 1000;
  limits.vco2_in_max = 400000;
  limits.n1_min = 1;
  limits.n1_max = 255;
  limits.m1_min = 1;
  limits.m1_max = 13;
  limits.n2_min = 1;
  limits.n2_max = 31;
  limits.m2_min = 1;
  limits.m2_max = 31;
  limits.p_max = 6;
  limits.p_max_usable = 6;
  limits.ref_khz = 27000;
  vb::NvVbiosPllContext context;
  context.chip = 0x43;
  context.bios_major = 0x60;
  vb::NvVbiosPllCoefficients out;
  const uint32_t reached = nv30_curie_core_coefficients(limits, context, 300000, &out);
  CHECK(reached != 0 && out.n2 == out.m2);
  CHECK(reached + reached / 100 >= 300000 && reached <= 300000 + 3000);
  vb::NvVbiosPllLimits no_fit = limits;
  no_fit.n1_max = 0;
  CHECK(nv30_curie_core_coefficients(no_fit, context, 300000, &out) == 0);
}

void low_registers() {
  // Core (0x4004), one stage.
  {
    nv30test::Bar0Model bar0;
    Nv30PllWriter writer(bar0, display(0x43), 0x43);
    CHECK(writer.path(0x4004).value() == Nv30PllPath::Low);
    CHECK(writer.path(0x680508).value() == Nv30PllPath::High);
    CHECK(!writer.path(0x4010).has_value());
    bar0.registers.poke(0x004000, 0x80000100);
    bar0.registers.poke(0x00c040, 0x00000333);
    CHECK(writer.write(0x4004, coeffs(30, 2, 1, 1, 1), nullptr) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_exactly({{0x004000, 0x90000100}, {0x004000, 0x80010100}, {0x00c040, 0x00000000}, {0x004004, 0x01011e02},
                                        {0x004000, 0xc0010100}, {0x00c040, 0x00000333}}));
    // Already set: the coefficient register holds NMNM and (old & 0xc0070000) equals the new control value.
    bar0.registers.poke(0x004000, 0xc0010000);
    bar0.registers.clear_log();
    CHECK(writer.write(0x4004, coeffs(30, 2, 1, 1, 1), nullptr) == Nv30Status::Ok);
    CHECK(bar0.registers.write_count() == 0);
  }
  // The shader PLL (0x400c), two stages: bits 15:14 of 0x00c040, no single-stage bit.
  {
    nv30test::Bar0Model bar0;
    Nv30PllWriter writer(bar0, display(0x47), 0x47);
    bar0.registers.poke(0x004008, 0x00000000);
    bar0.registers.poke(0x00c040, 0x0000c333);
    CHECK(writer.write(0x400c, coeffs(20, 3, 4, 2, 2), nullptr) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_exactly({{0x004008, 0x10000000}, {0x004008, 0x80020000}, {0x00c040, 0x00000333}, {0x00400c, 0x04021403},
                                        {0x004008, 0xc0020000}, {0x00c040, 0x0000c333}}));
  }
  // 0x405c: bits 27:26 of 0x00c040.
  {
    nv30test::Bar0Model bar0;
    Nv30PllWriter writer(bar0, display(0x4b), 0x4b);
    bar0.registers.poke(0x00c040, 0x0c00c333);
    CHECK(writer.write(0x405c, coeffs(20, 3, 1, 1, 0), nullptr) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_in_order({{0x00c040, 0x0000c333}, {0x00405c, 0x01011403}, {0x00c040, 0x0c00c333}}));
  }
  // MPLL (0x4024): the bias, 0x4600 bit 31, 0x4038 and 0x403c beside 0x4020 and 0x4024.
  {
    nv30test::Bar0Model bar0;
    Nv30PllWriter writer(bar0, display(0x49), 0x49);
    vb::NvVbiosPllLimits limits;
    limits.p_bias = 1;
    limits.p_max = 2;
    bar0.registers.poke(0x004020, 0x80000000);
    bar0.registers.poke(0x004600, 0x5);
    bar0.registers.poke(0x00c040, 0x0000c333);
    CHECK(writer.write(0x4024, coeffs(20, 3, 4, 2, 2), nullptr) == Nv30Status::BadArgument);   // needs the VBIOS bias
    CHECK(bar0.registers.write_count() == 0);
    CHECK(writer.write(0x4024, coeffs(20, 3, 4, 2, 2), &limits) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_exactly({{0x004600, 0x80000005}, {0x004020, 0x90000000}, {0x004020, 0x90220000}, {0x004020, 0x10a20000},
                                        {0x004038, 0x10a20000}, {0x00c040, 0x00000333}, {0x004024, 0x04021403}, {0x00403c, 0x04021403},
                                        {0x004020, 0xd0a20000}, {0x004020, 0x10220000}, {0x004038, 0x10220000}, {0x004600, 0x5},
                                        {0x00c040, 0x0000c333}, {0x004020, 0xc0220000}, {0x004038, 0xc0220000}}));
    // One stage: bit 12 for MPLL; the bias capped by the maximum.
    bar0.registers.clear_log();
    limits.p_bias = 0;
    limits.p_max = 7;
    CHECK(writer.write(0x4024, coeffs(30, 2, 1, 1, 3), &limits) == Nv30Status::Ok);
    const auto w = bar0.registers.writes_to(0x004020);
    CHECK(w.size() == 6 && (w[1] & 0x1000) != 0 && ((w[1] >> 20) & 7) == 3);
  }
  // Rankine has no low registers; coefficients outside their fields.
  {
    nv30test::Bar0Model bar0;
    Nv30PllWriter rankine(bar0, display(0x31), 0x31);
    CHECK(rankine.write(0x4004, coeffs(30, 2, 1, 1, 1), nullptr) == Nv30Status::BadArgument);
    Nv30PllWriter curie(bar0, display(0x40), 0x40);
    CHECK(curie.write(0x4004, coeffs(30, 2, 1, 1, 8), nullptr) == Nv30Status::BadArgument);
    CHECK(curie.write(0x4004, coeffs(0, 2, 1, 1, 1), nullptr) == Nv30Status::BadArgument);
    CHECK(curie.write(0x4004, coeffs(30, 2, 300, 1, 1), nullptr) == Nv30Status::BadArgument);
    CHECK(bar0.registers.write_count() == 0);
  }
}

void single_register() {
  nv30test::Bar0Model bar0;
  Nv30PllWriter writer(bar0, display(0x34), 0x34);
  CHECK(writer.single_register());
  CHECK(writer.path(0x680500).value() == Nv30PllPath::Single);
  CHECK(!writer.path(0x4004).has_value());
  // Raising (8 -> 16): new post divider with the old N/M first.
  bar0.registers.poke(0x680500, 0xfff31002);
  bar0.registers.poke(0x001584, 0x0000ffff);
  CHECK(writer.write(0x680500, coeffs(0x20, 2, 1, 1, 1), nullptr) == Nv30Status::Ok);
  CHECK(bar0.registers.wrote_exactly({{0x001584, 0x0000fff1}, {0x680500, 0x00011002}, {0x680500, 0xfff12002}, {0x001584, 0x0000ffff}}));
  CHECK(bar0.registers.read_count(0x680500) >= 2);   // the old value and the read-back between the writes
  // Lowering: the new N/M with the old post divider first.
  bar0.registers.clear_log();
  CHECK(writer.write(0x680500, coeffs(0x10, 2, 1, 1, 3), nullptr) == Nv30Status::Ok);
  CHECK(bar0.registers.wrote_exactly({{0x001584, 0x0000fff1}, {0x680500, 0xfff11002}, {0x680500, 0xfff31002}, {0x001584, 0x0000ffff}}));
  // Unchanged: nothing.
  bar0.registers.clear_log();
  CHECK(writer.write(0x680500, coeffs(0x10, 2, 1, 1, 3), nullptr) == Nv30Status::Ok);
  CHECK(bar0.registers.write_count() == 0);
  // The pixel PLLs have their fields on NV34 (VBIOS chip 0x34): VPLL2 at bits 15:12.
  bar0.registers.poke(0x680520, 0x00001001);
  CHECK(writer.write(0x680520, coeffs(0x10, 2, 1, 1, 0), nullptr) == Nv30Status::Ok);
  CHECK(bar0.registers.wrote_in_order({{0x001584, 0x00001fff}, {0x001584, 0x0000ffff}}));
  // A two-stage setting on a one-stage chip; M zero in the old value (no division).
  CHECK(writer.write(0x680500, coeffs(0x10, 2, 3, 1, 1), nullptr) == Nv30Status::BadArgument);
  bar0.registers.poke(0x680504, 0x00001000);
  bar0.registers.clear_log();
  CHECK(writer.write(0x680504, coeffs(0x10, 2, 1, 1, 1), nullptr) == Nv30Status::Ok);
  CHECK(bar0.registers.wrote_in_order({{0x680504, 0x00001002}, {0x680504, 0x00011002}}));   // not "raising": new N/M first
}

void high_registers() {
  // NV31: the second register is written before the first, the power field of a pixel PLL is not touched (VBIOS chip not 0x32-0x34).
  nv30test::Bar0Model bar0;
  const ev::NvEvoNv04Config cfg = display(0x31);
  Nv30PllWriter writer(bar0, cfg, 0x31);
  bar0.registers.poke(0x680508, 0xfff80000);
  bar0.registers.poke(0x680578, 0x7fff0000);
  CHECK(writer.write(0x680508, coeffs(40, 3, 5, 2, 2), nullptr) == Nv30Status::Ok);
  const auto writes = bar0.registers.writes();
  CHECK(writes.size() == 2 && writes[0].offset == 0x680578 && writes[1].offset == 0x680508);
  CHECK(bar0.registers.peek(0x680508) == (0xfff80000u | 2u << 16 | 40u << 8 | 3u));
  CHECK(bar0.registers.peek(0x680578) == (0x7fff0000u | 0x80000000u | 5u << 8 | 2u));
  const ev::NvEvoNv04PllCoeffs back =
      ev::nv_evo_nv04_pll_decode(cfg, ev::NvEvoNv04PllId::Vpll1, ev::nv_evo_nv04_pll_read(bar0, cfg, ev::NvEvoNv04PllId::Vpll1));
  CHECK(back.n1 == 40 && back.m1 == 3 && back.n2 == 5 && back.m2 == 2 && back.log2p == 2);
  bar0.registers.clear_log();
  CHECK(writer.write(0x680508, coeffs(40, 3, 5, 2, 2), nullptr) == Nv30Status::Ok);
  CHECK(bar0.registers.write_count() == 0);   // unchanged
  // Curie: the 0x00c040 bits of the PLL cleared during the change and restored.
  nv30test::Bar0Model curie;
  Nv30PllWriter cw(curie, display(0x46), 0x46);
  curie.registers.poke(0x00c040, 0x00ff0333);
  CHECK(cw.write(0x680520, coeffs(40, 3, 1, 1, 2), nullptr) == Nv30Status::Ok);
  CHECK(curie.registers.wrote_in_order({{0x00c040, 0x00f30333}, {0x00c040, 0x00ff0333}}));
  CHECK((curie.registers.peek(0x680580) & 0x10000000u) != 0);   // one stage on a chip above 0x40
  // NV30 folds the second stage into the first register; a field that does not fit is refused.
  nv30test::Bar0Model nv30;
  Nv30PllWriter fw(nv30, display(0x30), 0x30);
  CHECK(fw.write(0x680500, coeffs(40, 3, 5, 2, 2), nullptr) == Nv30Status::Ok);
  CHECK(nv30.registers.writes_to(0x680570).empty());
  CHECK(fw.write(0x680500, coeffs(40, 3, 40, 9, 2), nullptr) == Nv30Status::BadArgument);
}

}  // namespace

int main() {
  read_back();
  curie_plan_and_program();
  low_registers();
  single_register();
  high_registers();
  return nv30test::report("Nv30PllTest");
}
