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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Reclock.hpp"

namespace hardware::nv_nv30 {

namespace vb = nv_vbios;

namespace {

constexpr uint32_t kHeadStride = 0x2000;
constexpr uint32_t kRefreshEnable = 1u << 31;

bool field_fits(uint32_t v) { return v >= 1 && v <= 255; }

uint32_t heads_of(nv_evo::NvEvoNv04Vga& vga) { return vga.config().two_heads() ? 2u : 1u; }

// Polls the head's vblank bit until it reads `set`; false after 2 s.
bool wait_vblank(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t head, bool set) {
  return bar0.poll32(kNv30HeadScanPosition + head * kHeadStride, kNv30HeadScanVblank, set ? kNv30HeadScanVblank : 0u, time, kNv30WaitUs, 10);
}

// Step 2: a head scans out when its position register changes within about 32 us and SR01 does not have the screen off.
bool head_active(driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_evo::NvEvoNv04Vga& vga, uint32_t head) {
  if ((vga.seq(head, 0x01) & kNv30Sr01ScreenOff) != 0) return false;
  const uint32_t reg = kNv30HeadScanPosition + head * kHeadStride;
  const uint32_t first = bar0.read32(reg);
  return driver::IRegisterSpace::poll(time, kNv30ScanActiveUs, 1, [&] { return bar0.read32(reg) != first; });
}

void release_heads(driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_evo::NvEvoNv04Vga& vga, const Nv30ReclockReport& report) {
  for (uint32_t head = 0; head < 2; ++head) {
    if ((report.active_heads & (1u << head)) == 0) continue;
    // Step 7: at vblank. A vblank that does not come still gets its SR01 back: the screen must not stay off.
    (void)wait_vblank(bar0, time, head, true);
    vga.set_seq(head, 0x01, report.saved_sr01[head]);
  }
}

}  // namespace

Nv30Status nv30_memory_pll(const vb::NvVbiosPllCoefficients& c, const vb::NvVbiosPllLimits& limits, Nv30MemoryPll* out) {
  if (!field_fits(c.n1) || !field_fits(c.m1) || !field_fits(c.n2) || !field_fits(c.m2) || c.p > 7) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t biased = uint32_t{limits.p_bias} + c.p;
  const uint32_t post = biased < limits.p_max ? biased : limits.p_max;
  if (post > 7) [[unlikely]] return Nv30Status::BadArgument;
  Nv30MemoryPll pll;
  pll.control = 0x80000000u | c.p << 16 | post << 20;
  if (c.n2 == c.m2) {
    pll.control |= 0x100;
    pll.coefficients = c.n1 << 8 | c.m1;
  } else {
    pll.control |= 0x40000000u;
    pll.coefficients = c.n2 << 24 | c.m2 << 16 | c.n1 << 8 | c.m1;
  }
  *out = pll;
  return Nv30Status::Ok;
}

Nv30MemoryPlls nv30_memory_plls(const Nv30Chip& chip) {
  Nv30MemoryPlls plls;
  const uint8_t c = chip.chipset;
  plls.pll_402c_4044 = c == 0x40 || c == 0x41 || c == 0x42 || c == 0x45 || c == 0x47;
  plls.pll_4038 = plls.pll_402c_4044 || c == 0x43 || c == 0x49 || c == 0x4b;
  return plls;
}

Nv30Status nv30_reclock_memory(const Nv30Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_evo::NvEvoNv04Vga& vga,
                               const Nv30MemoryPll& pll, uint16_t reset_script, vb::INvVbiosScriptCall* scripts, Nv30ReclockReport* report) {
  *report = Nv30ReclockReport{};
  if (!chip.curie || chip.igp) [[unlikely]] return Nv30Status::Unsupported;
  if (reset_script == 0 || scripts == nullptr || (pll.control & 0x80000000u) == 0) [[unlikely]] return Nv30Status::BadArgument;

  // Step 2: hold every scanning head off memory, each at the start of a vblank.
  const uint32_t heads = heads_of(vga);
  for (uint32_t head = 0; head < heads; ++head) {
    if (!head_active(bar0, time, vga, head)) continue;
    const uint8_t sr01 = vga.seq(head, 0x01);
    if (!wait_vblank(bar0, time, head, false) || !wait_vblank(bar0, time, head, true)) [[unlikely]] {
      release_heads(bar0, time, vga, *report);
      report->active_heads = 0;
      return Nv30Status::Timeout;
    }
    vga.set_seq(head, 0x01, static_cast<uint8_t>(sr01 | kNv30Sr01ScreenOff));
    report->saved_sr01[head] = sr01;
    report->active_heads |= 1u << head;
  }

  // Step 3: precharge, two refreshes, auto refresh off, self refresh.
  bar0.write32(kNv30PfbPrecharge, 1);
  bar0.write32(kNv30PfbRefresh, 1);
  bar0.write32(kNv30PfbRefresh, 1);
  bar0.clear_bits32(kNv30PfbRefreshControl, kRefreshEnable);
  bar0.write32(kNv30PfbSelfRefresh, 1);

  // Step 4: the memory PLLs with the memory clock gated.
  bar0.clear_bits32(kNv30ClockSource, kNv30MemoryClockGate);
  const Nv30MemoryPlls plls = nv30_memory_plls(chip);
  if (plls.pll_402c_4044) {
    (void)bar0.update32(0x004044, kNv30MemoryPllMask, pll.control);
    (void)bar0.update32(0x00402c, kNv30MemoryPllMask, pll.control);
    bar0.write32(0x004048, pll.coefficients);
    bar0.write32(0x004030, pll.coefficients);
  }
  if (plls.pll_4038) {
    (void)bar0.update32(kNv30MemoryControl2, kNv30MemoryPllMask, pll.control);
    bar0.write32(kNv30MemoryCoefficients2, pll.coefficients);
  }
  (void)bar0.update32(kNv30MemoryControl, kNv30MemoryPllMask, pll.control);
  bar0.write32(kNv30MemoryCoefficients, pll.coefficients);
  time.delay_us(kNv30ReclockSettleUs);
  bar0.set_bits32(kNv30ClockSource, kNv30MemoryClockGate);

  // Step 5: out of self refresh, auto refresh on.
  bar0.write32(kNv30PfbSelfRefresh, 0);
  bar0.set_bits32(kNv30PfbRefreshControl, kRefreshEnable);
  time.delay_us(kNv30ReclockSettleUs);

  // Step 6: the VBIOS memory reset script.
  report->script_ran = true;
  report->script_ok = scripts->run_script_at(reset_script);

  // Step 7: the displays back on memory.
  release_heads(bar0, time, vga, *report);
  return report->script_ok ? Nv30Status::Ok : Nv30Status::BadArgument;
}

Nv30Status nv30_set_performance_level(const Nv30Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_evo::NvEvoNv04Vga& vga,
                                      const Nv30PerformanceLevel& level, uint16_t reset_script, vb::INvVbiosScriptCall* scripts,
                                      Nv30ReclockReport* report) {
  *report = Nv30ReclockReport{};
  if (!chip.curie) [[unlikely]] return Nv30Status::Unsupported;
  const Nv30CurieClockPlan& plan = level.core_shader;
  const bool plan_ok = (plan.core_control & 0x80000000u) != 0 && (plan.select == 0x223 || plan.select == 0x333) &&
                       (plan.select != 0x223 || (plan.shader_control & 0x80000000u) != 0);
  if (!plan_ok) [[unlikely]] return Nv30Status::BadArgument;
  // The memory request is checked in full before the core clock changes, so a refused level changes nothing.
  if (level.memory) {
    if (chip.igp) [[unlikely]] return Nv30Status::Unsupported;
    if (reset_script == 0 || scripts == nullptr || (level.memory->control & 0x80000000u) == 0) [[unlikely]] return Nv30Status::BadArgument;
  }
  nv30_curie_program_clocks(bar0, time, plan);
  if (!level.memory) return Nv30Status::Ok;
  return nv30_reclock_memory(chip, bar0, time, vga, *level.memory, reset_script, scripts, report);
}

}  // namespace hardware::nv_nv30
