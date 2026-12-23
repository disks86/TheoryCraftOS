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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pll.hpp"

namespace hardware::nv_nv30 {

namespace ev = nv_evo;
namespace vb = nv_vbios;

namespace {

constexpr uint32_t kEnable = 1u << 31;
constexpr uint32_t kSourceMask = 0x333;

uint32_t field(uint32_t value, uint32_t shift, uint32_t bits) { return (value >> shift) & ((1u << bits) - 1u); }

// ref * n / m >> p in 64 bits; 0 for m == 0.
uint32_t scaled(uint64_t ref, uint64_t n, uint64_t m, uint32_t p) {
  if (m == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>((ref * n / m) >> p);
}

// N and M of a stage that is used: 1..255; log2 P up to 7; the second stage's N2/M2 up to 255 (1..255 when it is used).
bool coefficients_fit(const vb::NvVbiosPllCoefficients& c) {
  const bool first = c.n1 >= 1 && c.n1 <= 255 && c.m1 >= 1 && c.m1 <= 255;
  const bool second = c.n2 >= 1 && c.n2 <= 255 && c.m2 >= 1 && c.m2 <= 255;
  return first & second & (c.p <= 7);
}

bool single_stage(const vb::NvVbiosPllCoefficients& c) { return c.n2 == c.m2; }

}  // namespace

// ---- Read-back ----

uint32_t nv30_curie_single_khz(uint32_t control, uint32_t ref_khz) {
  if ((control & kEnable) == 0) return 0;
  return scaled(ref_khz, field(control, 8, 8), field(control, 0, 8), field(control, 16, 3));
}

uint32_t nv30_curie_double_khz(uint32_t control, uint32_t coefficients, uint32_t ref_khz) {
  if ((control & kEnable) == 0) return 0;
  const uint32_t n1 = field(coefficients, 8, 8), m1 = field(coefficients, 0, 8);
  const uint32_t n2 = field(coefficients, 24, 8), m2 = field(coefficients, 16, 8);
  if (m1 == 0) [[unlikely]] return 0;
  uint64_t f = uint64_t{ref_khz} * n1 / m1;
  if ((control & 0x40000100u) == 0x40000000u) {
    if (m2 == 0) [[unlikely]] return 0;
    f = f * n2 / m2;
  }
  return static_cast<uint32_t>(f >> field(control, 16, 3));
}

Nv30Clocks nv30_read_clocks(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const ev::NvEvoNv04Config& display, uint32_t ref_khz) {
  const uint32_t ref = ref_khz != 0 ? ref_khz : ev::nv_evo_nv04_crystal_khz(bar0);
  Nv30Clocks clocks;
  if (chip.curie) {
    const uint32_t source = bar0.read32(kNv30ClockSource);
    const uint32_t pll_4000 = nv30_curie_double_khz(bar0.read32(kNv30CoreControl), bar0.read32(kNv30CoreCoefficients), ref);
    const uint32_t pll_4008 = nv30_curie_single_khz(bar0.read32(kNv30ShaderControl), ref);
    auto pick = [&](uint32_t select, bool* known) -> uint32_t {
      *known = select == 3 || select == 2;
      return select == 3 ? pll_4000 : (select == 2 ? pll_4008 : 0u);
    };
    clocks.core_khz = pick(source & 3u, &clocks.core_source_known);
    clocks.shader_khz = pick((source >> 4) & 3u, &clocks.shader_source_known);
    clocks.memory_khz = nv30_curie_double_khz(bar0.read32(kNv30MemoryControl), bar0.read32(kNv30MemoryCoefficients), ref);
    return clocks;
  }
  const ev::NvEvoNv04PllCoeffs core =
      ev::nv_evo_nv04_pll_decode(display, ev::NvEvoNv04PllId::Core, ev::nv_evo_nv04_pll_read(bar0, display, ev::NvEvoNv04PllId::Core));
  const ev::NvEvoNv04PllCoeffs memory =
      ev::nv_evo_nv04_pll_decode(display, ev::NvEvoNv04PllId::Memory, ev::nv_evo_nv04_pll_read(bar0, display, ev::NvEvoNv04PllId::Memory));
  clocks.core_khz = ev::nv_evo_nv04_pll_khz(core, ref);
  clocks.shader_khz = clocks.core_khz;
  clocks.memory_khz = ev::nv_evo_nv04_pll_khz(memory, ref);
  return clocks;
}

// ---- Curie core and shader ----

Nv30Status nv30_curie_clock_plan(const vb::NvVbiosPllCoefficients& core, const vb::NvVbiosPllCoefficients* shader, Nv30CurieClockPlan* out) {
  if (!coefficients_fit(core) || (shader && (!coefficients_fit(*shader) || !single_stage(*shader)))) [[unlikely]] return Nv30Status::BadArgument;
  Nv30CurieClockPlan plan;
  if (single_stage(core)) {
    plan.core_control = 0x80000100u | core.p << 16;
    plan.core_coefficients = core.n1 << 8 | core.m1;
  } else {
    plan.core_control = 0xc0000000u | core.p << 16;
    plan.core_coefficients = core.n2 << 24 | core.m2 << 16 | core.n1 << 8 | core.m1;
  }
  if (shader) {
    plan.shader_control = 0xc0000000u | shader->p << 16 | shader->n1 << 8 | shader->m1;
    plan.select = 0x223;
  } else {
    plan.shader_control = 0;
    plan.select = 0x333;
  }
  *out = plan;
  return Nv30Status::Ok;
}

uint32_t nv30_curie_core_coefficients(const vb::NvVbiosPllLimits& limits, const vb::NvVbiosPllContext& context, uint32_t khz,
                                      vb::NvVbiosPllCoefficients* out) {
  vb::NvVbiosPllLimits l = limits;
  if (khz < l.vco1_max) l.vco2_max = 0;   // below the first VCO's maximum the second stage is not used
  return vb::pll_calc_nv04(l, context, false, khz, out);
}

void nv30_curie_program_clocks(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30CurieClockPlan& plan) {
  bar0.clear_bits32(kNv30ClockSource, kSourceMask);
  bar0.write32(kNv30CoreCoefficients, plan.core_coefficients);
  (void)bar0.update32(kNv30CoreControl, 0xc0070100u, plan.core_control);
  (void)bar0.update32(kNv30ShaderControl, 0xc007ffffu, plan.shader_control);
  time.delay_us(kNv30CurieClockWaitUs);
  (void)bar0.update32(kNv30ClockSource, kSourceMask, plan.select);
}

// ---- Register-level writes ----

bool Nv30PllWriter::two_register_chip() const {
  const uint8_t c = bios_chip_;
  return c == 0x30 || c == 0x31 || c == 0x35 || c == 0x36 || c >= 0x40;
}

Optional<Nv30PllPath> Nv30PllWriter::path(uint32_t reg) const {
  const bool high = reg == 0x680500 || reg == 0x680504 || reg == 0x680508 || reg == 0x680520;
  if (high) return two_register_chip() ? Nv30PllPath::High : Nv30PllPath::Single;
  const bool low = reg == kNv30CoreCoefficients || reg == kNv30ShaderCoefficients || reg == kNv30MemoryCoefficients || reg == kNv30Pll405c;
  if (low && bios_chip_ >= 0x40) return Nv30PllPath::Low;
  return {};
}

Nv30Status Nv30PllWriter::write(uint32_t reg, const vb::NvVbiosPllCoefficients& c, const vb::NvVbiosPllLimits* limits) {
  const Optional<Nv30PllPath> p = path(reg);
  if (!p.has_value() || !coefficients_fit(c)) [[unlikely]] return Nv30Status::BadArgument;
  const ev::NvEvoNv04PllId id = reg == 0x680500   ? ev::NvEvoNv04PllId::Core
                                : reg == 0x680504 ? ev::NvEvoNv04PllId::Memory
                                : reg == 0x680508 ? ev::NvEvoNv04PllId::Vpll1
                                                  : ev::NvEvoNv04PllId::Vpll2;
  switch (p.value()) {
    case Nv30PllPath::High: return write_high(id, c);
    case Nv30PllPath::Low: return write_low(reg, c, limits);
    case Nv30PllPath::Single: return write_single(reg, id, c);
  }
  return Nv30Status::BadArgument;
}

Nv30Status Nv30PllWriter::write_high(ev::NvEvoNv04PllId id, const vb::NvVbiosPllCoefficients& c) {
  ev::NvEvoNv04PllCoeffs coeffs;
  coeffs.m1 = static_cast<uint8_t>(c.m1);
  coeffs.n1 = static_cast<uint8_t>(c.n1);
  coeffs.log2p = static_cast<uint8_t>(c.p);
  coeffs.two_stage = !single_stage(c);
  coeffs.m2 = coeffs.two_stage ? static_cast<uint8_t>(c.m2) : 1;
  coeffs.n2 = coeffs.two_stage ? static_cast<uint8_t>(c.n2) : 1;
  const ev::NvEvoNv04PllRegisters old = ev::nv_evo_nv04_pll_read(bar0_, display_, id);
  ev::NvEvoNv04PllRegisters next;
  if (ev::nv_evo_nv04_pll_encode(display_, id, coeffs, old, next) != ev::NvEvoStatus::Ok) [[unlikely]] return Nv30Status::BadArgument;
  ev::nv_evo_nv04_pll_write(bar0_, display_, id, next);
  return Nv30Status::Ok;
}

Nv30Status Nv30PllWriter::write_low(uint32_t reg, const vb::NvVbiosPllCoefficients& c, const vb::NvVbiosPllLimits* limits) {
  const uint32_t preg = reg - 4;
  const bool mpll = preg == kNv30MemoryControl;
  if (mpll && !limits) [[unlikely]] return Nv30Status::BadArgument;
  driver::IRegisterSpace& r = bar0_;
  const uint32_t nmnm = c.n2 << 24 | c.m2 << 16 | c.n1 << 8 | c.m1;
  const uint32_t old = r.read32(preg);
  uint32_t pval = (old & ~(mpll ? 0x77u << 16 : 7u << 16)) | 0xcu << 28 | c.p << 16;
  if (r.read32(reg) == nmnm && (old & 0xc0070000u) == pval) return Nv30Status::Ok;
  const uint32_t mask = preg == kNv30CoreControl ? kSourceMask : preg == kNv30Pll4058 ? 0x3u << 26 : 0x3u << 14;
  uint32_t saved_4600 = 0;
  if (mpll) {
    const uint32_t biased = c.p + limits->p_bias;
    const uint32_t post = biased < limits->p_max ? biased : limits->p_max;
    pval |= 1u << 28 | (post & 7u) << 20;
    saved_4600 = r.read32(kNv30Mpll4600);
    r.write32(kNv30Mpll4600, saved_4600 | 0x80000000u);
  }
  if (single_stage(c)) pval |= mpll ? 1u << 12 : 1u << 8;
  r.write32(preg, old | 1u << 28);
  r.write32(preg, pval & ~(4u << 28));
  if (mpll) {
    pval |= 8u << 20;
    r.write32(kNv30MemoryControl, pval & ~(0xcu << 28));
    r.write32(kNv30MemoryControl2, pval & ~(0xcu << 28));
  }
  const uint32_t saved_source = r.read32(kNv30ClockSource);
  r.write32(kNv30ClockSource, saved_source & ~mask);
  r.write32(reg, nmnm);
  if (reg == kNv30MemoryCoefficients) r.write32(kNv30MemoryCoefficients2, nmnm);
  r.write32(preg, pval);
  if (mpll) {
    pval &= ~(8u << 20);
    r.write32(kNv30MemoryControl, pval & ~(0xcu << 28));
    r.write32(kNv30MemoryControl2, pval & ~(0xcu << 28));
    r.write32(kNv30Mpll4600, saved_4600);
  }
  r.write32(kNv30ClockSource, saved_source);
  if (mpll) {
    r.write32(kNv30MemoryControl, pval & ~(1u << 28));
    r.write32(kNv30MemoryControl2, pval & ~(1u << 28));
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30PllWriter::write_single(uint32_t reg, ev::NvEvoNv04PllId id, const vb::NvVbiosPllCoefficients& c) {
  if (!single_stage(c)) [[unlikely]] return Nv30Status::BadArgument;
  driver::IRegisterSpace& r = bar0_;
  const uint32_t old = r.read32(reg);
  const uint32_t next = (old & 0xfff80000u) | c.p << 16 | c.n1 << 8 | c.m1;
  if (next == old) return Nv30Status::Ok;
  // POWERCTRL_1: the PLL's 4-bit field = 1 while it changes. The pixel-PLL fields exist only on VBIOS chip versions 0x32-0x34.
  const bool pixel = id == ev::NvEvoNv04PllId::Vpll1 || id == ev::NvEvoNv04PllId::Vpll2;
  const uint8_t v = bios_chip_;
  const bool has_field = !(v < 0x17 || v == 0x1a || v == 0x20) && (!pixel || (v >= 0x32 && v <= 0x34));
  constexpr uint32_t kShift[4] = {0, 4, 8, 12};
  const uint32_t shift = kShift[static_cast<uint32_t>(id) & 3u];
  uint32_t saved = 0;
  if (has_field) {
    saved = r.read32(kNv30PowerCtrl1);
    r.write32(kNv30PowerCtrl1, (saved & ~(0xfu << shift)) | 1u << shift);
  }
  const uint32_t old_n = field(old, 8, 8), old_m = field(old, 0, 8);
  const bool raising = old_m != 0 && c.m1 != 0 && old_n / old_m < c.n1 / c.m1;
  const uint32_t first = raising ? (c.p << 16 | (old & 0xffffu)) : ((old & 0xffff0000u) | c.n1 << 8 | c.m1);
  r.write32(reg, first);
  (void)r.read32(reg);
  r.write32(reg, next);
  if (has_field) r.write32(kNv30PowerCtrl1, saved);
  return Nv30Status::Ok;
}

}  // namespace hardware::nv_nv30
