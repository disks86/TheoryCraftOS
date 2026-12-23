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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconSequences.hpp"

namespace hardware::nv_falcon {

// --- 15.1

NvFalconStatus nv_falcon_recover(NvFalcon& falcon, const NvFalconChip& chip, NvFalconLoadKind kind, const NvFalconAcrState& acr, NvFalconRecovery* out) {
  const NvFalconEngine engine = falcon.config().engine;
  if (engine == NvFalconEngine::Fecs || engine == NvFalconEngine::Gpccs) [[unlikely]] return NvFalconStatus::BadArgument;
  if (kind == NvFalconLoadKind::Ls && chip.generation == NvFalconGeneration::Unsecured) [[unlikely]] return NvFalconStatus::BadArgument;
  out->halted = falcon.halted();
  falcon.read_trace(&out->trace);
  out->exception = falcon.read_exception();
  out->external = falcon.read_external_error(true);
  falcon.disable_interrupts();
  if (kind == NvFalconLoadKind::Host) out->reload = NvFalconReload::Host;
  else out->reload = acr.ls_bootstrap_allowed() ? NvFalconReload::AcrBootstrap : NvFalconReload::AcrLoadThenBootstrap;
  return falcon.reset();
}

// --- 15.2

uint32_t nv_falcon_dvfs_decide(uint32_t average, uint32_t level, uint32_t count) {
  if (count == 0) return level;
  const uint32_t top = count - 1;
  if (level > top) level = top;
  if (average > kDvfsMaxLoadPercent) {
    const uint32_t raised = level + count / 3;
    return raised < top ? raised : top;
  }
  // Toward 70 %: ((avg - 70) * 10 / 70) / 2 in signed integer arithmetic (truncating toward zero), then clamped to the states.
  const int64_t step = ((static_cast<int64_t>(average) - kDvfsTargetPercent) * 10 / 70) / 2;
  int64_t next = static_cast<int64_t>(level) + step;
  next = next < 0 ? 0 : next;
  next = next > top ? top : next;
  return static_cast<uint32_t>(next);
}

NvFalconStatus NvFalconGk20aDvfs::init(const NvFalconChip& chip) {
  if (chip.chipset != 0x0ea || pmu_.config().engine != NvFalconEngine::Pmu) [[unlikely]] return NvFalconStatus::Unsupported;
  pmu_.write(reg::kPmuCounterMask, kDvfsBusyMask);
  pmu_.write(reg::kPmuCounterMode, 2);                   // slot 0: cycles in which a masked engine is busy
  pmu_.write(reg::kPmuCounterMode + 7 * 0x10, 3);        // slot 7: every cycle
  ready_ = true;
  sampled_ = false;
  average_ = 0;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGk20aDvfs::sample(INvFalconDvfsClock* clock, NvFalconDvfsSample* out) {
  if (!ready_) [[unlikely]] return NvFalconStatus::NotProbed;
  constexpr uint32_t kCount = 0x7fffffff, kReset = 0x80000000u;
  const uint32_t busy_raw = pmu_.read(reg::kPmuCounterCount);
  const uint32_t total_raw = pmu_.read(reg::kPmuCounterCount + 7 * 0x10);
  pmu_.write(reg::kPmuCounterCount, kReset);
  pmu_.write(reg::kPmuCounterCount + 7 * 0x10, kReset);
  sampled_ = true;
  if (busy_raw == 0xffffffffu || total_raw == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  NvFalconDvfsSample s;
  s.busy = busy_raw & kCount;
  s.total = total_raw & kCount;
  s.average = average_;
  if (!clock || s.total == 0) {   // step 3, and a period in which no cycle was counted: no decision
    if (out) *out = s;
    return NvFalconStatus::Ok;
  }
  const uint64_t percent = uint64_t{s.busy} * 100 / s.total;
  s.utilization = static_cast<uint32_t>(percent < 100 ? percent : 100);
  average_ = (average_ + s.utilization) / 2;
  s.average = average_;
  const uint32_t current = clock->current_state();
  s.level = nv_falcon_dvfs_decide(average_, current, clock->state_count());
  s.decided = true;
  NvFalconStatus status = NvFalconStatus::Ok;
  if (s.level != current) {
    status = clock->set_state(s.level);
    s.changed = status == NvFalconStatus::Ok;
  }
  if (out) *out = s;
  return status;
}

// --- 15.3

namespace {

constexpr uint32_t kPmcPgraph = 1u << 12, kPmcBlg = 1u << 27;
constexpr uint32_t kPgPswMask = reg::kBasePmuGt215 + reg::kPmuPgPswMask;
constexpr uint32_t kClampMask0 = 1u << 0, kClampValue0 = 1u << 1;
constexpr uint32_t kPgobOverride = 1u << 30, kPgobOverrideValue = 1u << 31;
// The fuse window (15.3 step 1): 0x021000 bit 0 opens it, fuse offset 0x31c is read at 0x021100 + 0x31c.
constexpr uint32_t kFuseControl = 0x021000, kFusePgob = 0x021100 + 0x31c;
// The "War00C800_0" registers (15.3, unnamed in every source).
constexpr uint32_t kWarControl = 0x00c800, kWarData = 0x00c804, kWarClear = 0x00c808;
constexpr uint32_t kWarReady = 1u << 30;
constexpr uint32_t kGk110Busy = 1u << 31;

// The control values of War00C800_0 per chip (15.3 step 7).
struct WarList {
  uint32_t chipset;
  uint32_t count;
  uint32_t ctrl[4];
};
constexpr WarList kWar[] = {
    {0x0e4, 4, {0x04000000, 0x06000000, 0x0c000000, 0x0e000000}},
    {0x0e6, 3, {0x02000000, 0x04000000, 0x0a000000, 0}},
    {0x0e7, 1, {0x02000000, 0, 0, 0}},
};

struct Pgob {
  driver::IRegisterSpace& bar0;
  driver::ITimeSource& time;
  NvFalconPgobResult& result;

  void set(uint32_t reg, uint32_t bits) { (void)bar0.update32(reg, bits, bits); }
  void clear(uint32_t reg, uint32_t bits) { (void)bar0.update32(reg, bits, 0); }

  // Step 2.
  [[nodiscard]] NvFalconStatus gate_graphics() {
    clear(reg::kPmcEnable, kPmcPgraph);
    if (bar0.read32(reg::kPmcEnable) == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
    set(reg::kPmcEnable, kPmcBlg);
    time.delay_us(kPgobSettleUs);
    return NvFalconStatus::Ok;
  }
  // Steps 3 and 5: CLAMPVAL_0 = value, then a CLAMPMSK_0 pulse.
  void clamp(bool value) {
    if (value) set(kPgPswMask, kClampValue0);
    else clear(kPgPswMask, kClampValue0);
    set(kPgPswMask, kClampMask0);
    clear(kPgPswMask, kClampMask0);
  }
  // Step 6.
  [[nodiscard]] NvFalconStatus ungate_graphics() {
    clear(reg::kPmcEnable, kPmcBlg);
    set(reg::kPmcEnable, kPmcPgraph);
    return bar0.read32(reg::kPmcEnable) == 0xffffffffu ? NvFalconStatus::DeviceLost : NvFalconStatus::Ok;
  }
  // magic_(c, n).
  void magic(uint32_t control, uint32_t words) {
    bar0.write32(kWarControl, 0);
    bar0.write32(kWarClear, 0);
    bar0.write32(kWarControl, control);
    if (bar0.poll32(kWarControl, kWarReady, kWarReady, time, kPgobPollTimeoutUs, kLongPollUs)) {
      for (uint32_t i = 0; i < words; ++i) bar0.write32(kWarData, 0);
    } else {
      ++result.timeouts;
    }
    bar0.write32(kWarControl, 0);
  }
};

}  // namespace

NvFalconPgobKind nv_falcon_pgob_kind(const NvFalconChip& chip) {
  switch (chip.chipset) {
    case 0x0e4:
    case 0x0e6:
    case 0x0e7: return NvFalconPgobKind::Gk104;
    case 0x0f0:
    case 0x0f1:
    case 0x106:
    case 0x108: return NvFalconPgobKind::Gk110;
    default: return NvFalconPgobKind::None;
  }
}

NvFalconStatus nv_falcon_pgob(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFalconChip& chip, bool enable, bool war00c800,
                              NvFalconPgobResult* out) {
  const NvFalconPgobKind kind = nv_falcon_pgob_kind(chip);
  if (kind == NvFalconPgobKind::None) [[unlikely]] return NvFalconStatus::Unsupported;
  NvFalconPgobResult result;
  Pgob pgob{bar0, time, result};

  if (kind == NvFalconPgobKind::Gk104) {
    const uint32_t control = bar0.read32(kFuseControl);
    bar0.write32(kFuseControl, control | 1);
    const uint32_t fuse = bar0.read32(kFusePgob);
    bar0.write32(kFuseControl, control);
    if (control == 0xffffffffu || fuse == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
    if ((fuse & 1) == 0) {   // this board does not power-gate graphics: nothing to switch
      if (out) *out = result;
      return NvFalconStatus::Ok;
    }
  }

  NvFalconStatus status = pgob.gate_graphics();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  pgob.clamp(true);
  if (kind == NvFalconPgobKind::Gk104) {
    (void)bar0.update32(reg::kThermCtrl1, kPgobOverride | kPgobOverrideValue, kPgobOverride | (enable ? kPgobOverrideValue : 0));
    time.delay_us(kPgobSettleUs);
  } else {
    (void)bar0.update32(0x0206b4, 0, 0);   // the dummy read-modify-write before the table
    for (const seq::PgobWrite& write : seq::kPgobGk110) {
      bar0.write32(write.reg, write.value);
      if (!bar0.poll32(write.reg, kGk110Busy, 0, time, kPgobPollTimeoutUs, kLongPollUs)) result.timeouts += 1;
    }
  }
  pgob.clamp(false);
  status = pgob.ungate_graphics();
  result.applied = true;
  if (status == NvFalconStatus::Ok && kind == NvFalconPgobKind::Gk104 && war00c800) {
    for (const WarList& list : kWar) {
      if (list.chipset != chip.chipset) continue;
      for (uint32_t i = 0; i < list.count; ++i) {
        pgob.magic(0x8000a41f | list.ctrl[i], 6);
        pgob.magic(0x80000421 | list.ctrl[i], 1);
      }
    }
  }
  if (out) *out = result;
  return status;
}

}  // namespace hardware::nv_falcon
