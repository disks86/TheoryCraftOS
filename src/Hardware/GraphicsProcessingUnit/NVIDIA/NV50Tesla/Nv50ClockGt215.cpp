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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ClockGt215.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fifo.hpp"

namespace hardware::nv_nv50 {

namespace {

using S = Nv50ClockStatus;

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint64_t kWaitUs = 2000000, kPollUs = 10, kSettleUs = 20;
constexpr uint32_t kWord27 = 0x00000100, kWord100 = 0x00002100, kWord108 = 0x00002140, kWordVco = 0x00003100;
constexpr uint32_t kSourceEnable = 0x101;   // bit 8 enabled, bit 0 the VCO path on
constexpr uint32_t kCtrlEnable = 1u << 0, kCtrlBypass = 1u << 3, kCtrlReset = 1u << 4, kCtrlLock = 1u << 17;
constexpr uint32_t kGateMask = 0x00070000, kGateRun = 0x00040000;
constexpr uint32_t kHostSelect = 0x30000000, kHostFixed = 1u << 29, kHostIdle = 0x3e;

constexpr uint32_t bits(uint32_t value, uint32_t high, uint32_t low) { return (value >> low) & ((2u << (high - low)) - 1); }
constexpr uint32_t source0(uint32_t idx) { return kGt215Source + idx * 4; }
constexpr uint32_t source1(uint32_t idx) { return kGt215Source1 + idx * 4; }

void mask(driver::IRegisterSpace& bar0, uint32_t reg, uint32_t clear, uint32_t set) {
  bar0.write32(reg, (bar0.read32(reg) & ~clear) | set);
}

// The output of a 0xe8xx reference PLL (P is 1 for these, 15.3 "PLL read"); its input is `reference`.
uint32_t reference_pll(driver::IRegisterSpace& bar0, uint32_t reference, uint32_t base) {
  const uint32_t ctrl = bar0.read32(base), coef = bar0.read32(base + 4);
  if (ctrl & kCtrlBypass) return reference;
  if ((ctrl & kCtrlEnable) == 0) return 0;
  const uint32_t m = bits(coef, 7, 0), n = bits(coef, 15, 8);
  if (m == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(uint64_t{reference} * n / m);
}

// The VCO a source control's VCO path runs from (bits 5:4).
uint32_t source_vco(driver::IRegisterSpace& bar0, uint32_t crystal, uint32_t reference, uint32_t idx) {
  switch (bits(bar0.read32(source0(idx)), 5, 4)) {
    case 0: return crystal;
    case 2: return reference_pll(bar0, reference, kGt215RefPll0);
    case 3: return reference_pll(bar0, reference, kGt215RefPll1);
    default: return 0;
  }
}

uint32_t pll_reference(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal) {
  if (chip.chipset != 0xaf) return crystal;
  const uint64_t mhz = bar0.read32(kMcp89Ref);
  return mhz > kAllOnes / 1000 ? 0 : static_cast<uint32_t>(mhz * 1000);
}

uint32_t fb_delay(uint32_t khz) {
  const uint32_t delay = static_cast<uint32_t>((uint64_t{khz} + 7566) / 15133);
  return delay < 18 ? 18 : delay;
}

bool within(uint32_t khz, uint32_t target, uint32_t below, uint32_t above) {
  return uint64_t{khz} + below >= target && khz <= uint64_t{target} + above;
}

struct Planner {
  driver::IRegisterSpace& bar0;
  uint32_t crystal, reference;

  bool divider(uint32_t idx, uint32_t khz, Nv50Gt215Domain* d) {
    return nv50_gt215_divider(bar0, crystal, reference, idx, khz, &d->word, &d->khz);
  }
  // Core (idx 0x10) or shader (0x11): a divider within -2 .. +3 MHz, else the PLL from its input source idx - 0x10.
  S engine(uint32_t idx, uint32_t khz, const Nv50Gt215PllLimits& limits, Nv50Gt215Domain* d) {
    d->set = true;
    Nv50Gt215Domain div;
    if (divider(idx, khz, &div) && within(div.khz, khz, 2000, 3000)) {
      d->pll = false;
      d->word = div.word;
      d->khz = div.khz;
      return S::Ok;
    }
    if (limits.ref_khz == 0 || limits.in_min == 0 || limits.in_max == 0) [[unlikely]] return S::BadArgument;
    Nv50Gt215Domain input;
    if (!divider(idx - 0x10, limits.ref_khz, &input) || input.khz != limits.ref_khz) [[unlikely]] return S::NoSolution;
    uint32_t out = 0;
    const uint32_t coef = nv50_gt215_pll_search(limits, khz, &out);
    if (coef == 0) [[unlikely]] return S::NoSolution;
    d->pll = true;
    d->word = input.word;
    d->coef = coef;
    d->khz = out;
    return S::Ok;
  }
};

struct Programmer {
  driver::IRegisterSpace& bar0;
  driver::ITimeSource& time;

  bool wait(uint32_t reg, uint32_t bits_mask, uint32_t value) {
    return driver::IRegisterSpace::poll(time, kWaitUs, kPollUs, [&] { return (bar0.read32(reg) & bits_mask) == value; });
  }
  void disable(uint32_t reg) {
    mask(bar0, reg, 0x100, 0);
    mask(bar0, reg, 0x001, 0);
  }
  void set_source(uint32_t reg, uint32_t word) { mask(bar0, reg, kGt215SourceMask, kSourceEnable | word); }

  // 15.3 step 4. False when the PLL did not lock (left bypassed, running from src1).
  bool program(uint32_t base, uint32_t idx, const Nv50Gt215Domain& d) {
    const uint32_t ctrl = base, coef = base + 4, src0 = source0(idx), src1 = source1(idx);
    if (d.pll) {
      const uint32_t c = bar0.read32(ctrl);
      if ((c & kCtrlBypass) == 0) {
        mask(bar0, src1, kSourceEnable, kSourceEnable);
        bar0.write32(ctrl, c | kCtrlBypass);
        time.delay_us(kSettleUs);
      }
      set_source(src0, d.word);
      bar0.write32(coef, d.coef);
      mask(bar0, ctrl, 0x15, 0x15);
      mask(bar0, ctrl, kCtrlReset, 0);
      if (!wait(ctrl, kCtrlLock, kCtrlLock)) [[unlikely]] {
        mask(bar0, ctrl, kCtrlReset, kCtrlReset);
        disable(src0);
        return false;
      }
      mask(bar0, ctrl, kCtrlReset, kCtrlReset);
      mask(bar0, ctrl, kCtrlBypass, 0);
      disable(src1);
      return true;
    }
    set_source(src1, d.word);
    mask(bar0, ctrl, kCtrlBypass | kCtrlReset, kCtrlBypass | kCtrlReset);
    time.delay_us(kSettleUs);
    mask(bar0, ctrl, kCtrlEnable, 0);
    disable(src0);
    return true;
  }
  // Step 3: fb_delay raised before a faster core, lowered after a slower one.
  bool core(const Nv50Gt215Domain& d) {
    const uint32_t current = bar0.read32(kGt215FbDelay);
    if (d.fb_delay > current) bar0.write32(kGt215FbDelay, d.fb_delay);
    const bool locked = program(kGt215PllCore, kGt215IdxCore, d);
    if (d.fb_delay < current) bar0.write32(kGt215FbDelay, d.fb_delay);
    return locked;
  }
  void fifo_resume() {
    mask(bar0, kFifoPull0, 0, kFifoPull0Enable);
    bar0.write32(kFifoCaches, 1);
  }
  // Step 7 (without the PFIFO resume, which only follows a pause).
  void release() {
    mask(bar0, kFifoFreeze, 1, 0);
    mask(bar0, kGt215EngineGate, kGateMask, kGateRun);
  }
  // Step 2. On failure everything it did is undone.
  S prepare() {
    mask(bar0, kGt215EngineGate, kGateMask, 0);
    mask(bar0, kFifoFreeze, 0, 1);
    if (!wait(kGt215Pending, kAllOnes, 0)) [[unlikely]] {
      release();
      return S::Timeout;
    }
    // 10.10 PFIFO pause.
    bar0.write32(kFifoCaches, 0);
    mask(bar0, kFifoPull0, kFifoPull0Enable, 0);
    uint32_t pull0 = 0;
    const bool idle = driver::IRegisterSpace::poll(time, kWaitUs, kPollUs, [&] {
      pull0 = bar0.read32(kFifoPull0);
      return (pull0 & kFifoPull0HashBusy) == 0;
    });
    if (!idle) [[unlikely]] {
      fifo_resume();
      release();
      return S::Timeout;
    }
    if (pull0 & kFifoPull0HashFailed) bar0.write32(kFifoIntr, 1);
    bar0.write32(kFifoHash, 0);
    if (!wait(kFifoFreeze, 1u << 4, 1u << 4) || !wait(kGt215EngineIdle, 0x3f, 0x3f)) [[unlikely]] {
      fifo_resume();
      release();
      return S::Timeout;
    }
    return S::Ok;
  }
};

}  // namespace

bool nv50_gt215_divider(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t reference_khz, uint32_t idx, uint32_t khz,
                        uint32_t* word, uint32_t* out_khz) {
  if (word == nullptr || out_khz == nullptr || khz == 0 || idx > 0x3f) [[unlikely]] return false;
  switch (khz) {
    case 27000: *word = kWord27; *out_khz = khz; return true;
    case 100000: *word = kWord100; *out_khz = khz; return true;
    case 108000: *word = kWord108; *out_khz = khz; return true;
    default: break;
  }
  const uint64_t vco2 = uint64_t{source_vco(bar0, crystal_khz, reference_khz, idx)} * 2;
  uint64_t sdiv = vco2 / khz;
  sdiv = sdiv < 65 ? sdiv : 65;
  if (sdiv == 0) return false;
  uint64_t out = vco2 / sdiv;
  if (out > uint64_t{khz} + 3000) {   // prefer the slower clock
    ++sdiv;
    out = vco2 / sdiv;
  }
  if (sdiv <= 4 || sdiv - 2 > 0x3f) return false;
  *word = static_cast<uint32_t>((sdiv - 2) << 16) | kWordVco;
  *out_khz = static_cast<uint32_t>(out);
  return true;
}

uint32_t nv50_gt215_pll_search(const Nv50Gt215PllLimits& limits, uint32_t khz, uint32_t* out_khz) {
  if (out_khz == nullptr || khz == 0 || limits.ref_khz == 0 || limits.in_min == 0 || limits.in_max == 0) [[unlikely]] return 0;
  const uint64_t ref = limits.ref_khz;
  uint64_t p = limits.vco_max / khz;
  p = p < limits.p_min ? limits.p_min : p;
  p = p > limits.p_max ? limits.p_max : p;
  if (p == 0 || p > 0x3f) [[unlikely]] return 0;
  uint64_t low_m = (ref + limits.in_max) / limits.in_max, high_m = (ref + limits.in_min) / limits.in_min;
  low_m = low_m < limits.m_min ? limits.m_min : low_m;
  high_m = high_m > limits.m_max ? limits.m_max : high_m;
  high_m = high_m > 0xff ? 0xff : high_m;
  low_m = low_m == 0 ? 1 : low_m;
  uint64_t best_error = ~uint64_t{0};
  uint32_t best = 0, best_khz = 0;
  for (uint64_t m = low_m; m <= high_m; ++m) {
    const uint64_t n = (uint64_t{khz} * p * m + ref / 2) / ref;
    if (n < limits.n_min) continue;
    if (n > limits.n_max || n > 0xff) break;
    const uint64_t out = ref * n / (m * p);
    const uint64_t error = out > khz ? out - khz : khz - out;
    if (error < best_error) {
      best_error = error;
      best = static_cast<uint32_t>(p << 16 | n << 8 | m);
      best_khz = static_cast<uint32_t>(out);
      if (error == 0) break;
    }
  }
  *out_khz = best_khz;
  return best;
}

Nv50ClockStatus nv50_gt215_clock_plan(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz,
                                      const Nv50Gt215PllLimits& core_pll, const Nv50Gt215PllLimits& shader_pll,
                                      const Nv50Gt215ClockTarget& target, Nv50Gt215ClockPlan* plan) {
  if (plan == nullptr || crystal_khz == 0) [[unlikely]] return S::BadArgument;
  if (chip.clocks != Nv50ClockFamily::Gt215) [[unlikely]] return S::Unsupported;
  if (bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return S::DeviceLost;
  Planner planner{bar0, crystal_khz, pll_reference(chip, bar0, crystal_khz)};
  Nv50Gt215ClockPlan p;
  if (target.core != 0) {
    const S status = planner.engine(0x10, target.core, core_pll, &p.core);
    if (status != S::Ok) [[unlikely]] return status;
    p.core.fb_delay = fb_delay(target.core);
    if (p.core.pll) {
      // The core is moved to an intermediate divider clock first; it must be one.
      if (target.core_intermediate == 0) [[unlikely]] return S::BadArgument;
      p.core_intermediate.set = true;
      if (!planner.divider(0x10, target.core_intermediate, &p.core_intermediate)) [[unlikely]] return S::NoSolution;
      p.core_intermediate.fb_delay = fb_delay(target.core_intermediate);
    }
  }
  if (target.shader != 0) {
    const S status = planner.engine(0x11, target.shader, shader_pll, &p.shader);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (target.display != 0) {
    p.display.set = true;
    if (!planner.divider(kGt215IdxDisplay, target.display, &p.display)) [[unlikely]] return S::NoSolution;
  }
  if (target.vdec != 0) {
    p.vdec.set = true;
    if (!planner.divider(kGt215IdxVdec, target.vdec, &p.vdec)) [[unlikely]] return S::NoSolution;
  }
  if (target.host != 0) {
    p.host.set = true;
    if (target.host == kGt215FixedHostKhz) {
      p.host_fixed = true;
      p.host.khz = kGt215FixedHostKhz;
    } else if (!planner.divider(kGt215IdxHost, target.host, &p.host)) [[unlikely]] {
      return S::NoSolution;
    }
  }
  *plan = p;
  return S::Ok;
}

Nv50ClockStatus nv50_gt215_clock_program(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                         const Nv50Gt215ClockPlan& plan) {
  if (chip.clocks != Nv50ClockFamily::Gt215) [[unlikely]] return S::Unsupported;
  if (bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return S::DeviceLost;
  Programmer programmer{bar0, time};
  const S prepared = programmer.prepare();
  if (prepared != S::Ok) [[unlikely]] {
    return bar0.read32(kBoot0) == kAllOnes ? S::DeviceLost : prepared;
  }
  bool locked = true;
  if (plan.core.set) {
    if (plan.core.pll && plan.core_intermediate.set) locked &= programmer.core(plan.core_intermediate);
    locked &= programmer.core(plan.core);
  }
  if (plan.shader.set) locked &= programmer.program(kGt215PllShader, kGt215IdxShader, plan.shader);
  if (plan.display.set) programmer.set_source(source0(kGt215IdxDisplay), plan.display.word);
  if (plan.vdec.set) programmer.set_source(source0(kGt215IdxVdec), plan.vdec.word);
  if (plan.host.set) {
    const uint32_t master = bar0.read32(kGt215HostMaster);
    if (plan.host_fixed) {
      if ((master & kHostSelect) == 0) {
        bar0.write32(kGt215HostMaster, master | kHostFixed);
        programmer.disable(source0(kGt215IdxHost));
      }
    } else {
      programmer.set_source(source0(kGt215IdxHost), plan.host.word);
      if (bits(master, 29, 28) >= 2) bar0.write32(kGt215HostMaster, master & ~kHostSelect);
    }
    bar0.write32(kGt215HostIdle, kHostIdle);
  }
  programmer.fifo_resume();
  programmer.release();
  if (bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return S::DeviceLost;
  return locked ? S::Ok : S::LockFailed;
}

Nv50ClockStatus nv50_gt215_clock_set(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t crystal_khz,
                                     const Nv50Gt215PllLimits& core_pll, const Nv50Gt215PllLimits& shader_pll,
                                     const Nv50Gt215ClockTarget& target, Nv50Gt215ClockPlan* plan) {
  Nv50Gt215ClockPlan local;
  const S planned = nv50_gt215_clock_plan(chip, bar0, crystal_khz, core_pll, shader_pll, target, &local);
  if (planned != S::Ok) [[unlikely]] return planned;
  if (plan != nullptr) *plan = local;
  return nv50_gt215_clock_program(chip, bar0, time, local);
}

}  // namespace hardware::nv_nv50
