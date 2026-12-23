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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRecovery.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

constexpr uint64_t kTimeoutUs = 2'000'000;
constexpr uint64_t kIntervalUs = 10;
constexpr uint32_t kIntrEnable = 0x002140;
constexpr uint32_t kSchedErrorBit = 1u << 8;
constexpr uint32_t kFaultClear = 0x00262c;
constexpr uint32_t kRunlistBlock = 0x002630;
constexpr uint32_t kRunlistPreempt = 0x002638;
constexpr uint32_t kEngineStatus = 0x002640;
constexpr uint32_t kFaultTrigger = 0x002a30;   // GF100-GP10x: + 4e; TU102: the timed-out engine mask
constexpr uint32_t kForcedBit = 0x100;
constexpr uint32_t kPbdmaStatus = 0x003080;
constexpr uint32_t kCtxswInfo = 0x003200;
constexpr uint32_t kPbdmaBusy = 0xe000;
constexpr uint32_t kGa100PbdmaIdle = 0x04015c;
constexpr uint32_t kRbSchedDisable = 0x094;
constexpr uint32_t kRbIntr0 = 0x100;
constexpr uint32_t kRbEngineStatus = 0x200;
constexpr uint32_t kRbCtxswInfo = 0x224;
constexpr uint32_t kRbEngineStride = 0x40;
constexpr uint32_t kRbEngines = 3;

bool fermi(const NvMemFifoChip& chip) { return chip.generation == G::Fermi && !chip.gsp_only; }
bool gk104_style(const NvMemFifoChip& chip) { return chip.at_least(G::Kepler) && !chip.at_least(G::Ampere) && !chip.gsp_only; }
bool ga100_style(const NvMemFifoChip& chip) { return chip.per_runlist_blocks && !chip.gsp_only; }
bool block_ok(uint32_t block) { return block != 0 && (block & 0x3ff) == 0; }

}  // namespace

// ---- Engine status ----

NvMemFifoEngineStatus nvmf_decode_engine_status(const NvMemFifoChip& chip, uint32_t v) {
  NvMemFifoEngineStatus s;
  s.raw = v;
  if (chip.per_runlist_blocks) {
    s.busy = (v >> 31) & 1;
    s.faulted = (v >> 30) & 1;
    s.current = v & 0x7ff;
    s.next = (v >> 16) & 0x7ff;
    s.current_tsg = s.next_tsg = true;
    switch ((v >> 13) & 7) {
      case 0: s.state = NvMemFifoContextState::Invalid; break;
      case 1: s.state = NvMemFifoContextState::Valid; break;
      case 5: s.state = NvMemFifoContextState::Saving; break;
      case 6: s.state = NvMemFifoContextState::Loading; break;
      case 7: s.state = NvMemFifoContextState::Switching; break;
      default: s.state = NvMemFifoContextState::Unknown; break;
    }
    return s;
  }
  if (chip.at_least(G::Kepler)) {
    s.busy = (v >> 31) & 1;
    s.faulted = (v >> 30) & 1;
    s.next_tsg = (v >> 28) & 1;
    s.next = (v >> 16) & 0xfff;
    s.current_tsg = (v >> 12) & 1;
    s.current = v & 0xfff;
    const bool sw = (v >> 15) & 1, save = (v >> 14) & 1, load = (v >> 13) & 1;
    s.state = sw ? NvMemFifoContextState::Switching
                 : save ? NvMemFifoContextState::Saving : load ? NvMemFifoContextState::Loading : NvMemFifoContextState::Valid;
    return s;
  }
  // GF100: bits 14 and 12 are unnamed (status file), so the state is only "saving" or not.
  s.busy = (v >> 28) & 1;
  s.current = v & 0x7f;
  s.state = ((v >> 20) & 1) ? NvMemFifoContextState::Saving : NvMemFifoContextState::Valid;
  return s;
}

Optional<uint32_t> nvmf_engine_status_register(const NvMemFifoChip& chip, uint32_t block, uint32_t engine) {
  if (ga100_style(chip)) {
    if (!block_ok(block) || engine >= kRbEngines) [[unlikely]] return {};
    return block + kRbEngineStatus + kRbEngineStride * engine;
  }
  if (engine >= 32) [[unlikely]] return {};
  if (fermi(chip)) return kEngineStatus + 4 * engine;
  if (gk104_style(chip)) return kEngineStatus + 8 * engine;
  return {};
}

bool nvmf_engine_holds(const NvMemFifoEngineStatus& s, uint32_t id, bool tsg) {
  if (s.state == NvMemFifoContextState::Invalid) return false;
  const bool current = s.current == id && s.current_tsg == tsg;
  const bool incoming = (s.state == NvMemFifoContextState::Loading) | (s.state == NvMemFifoContextState::Switching);
  const bool next = incoming && s.next == id && s.next_tsg == tsg;
  // While loading, the previous id is stale (no context is on the engine yet); otherwise the current one is loaded.
  return (current && s.state != NvMemFifoContextState::Loading) || next;
}

// ---- Runlist control ----

NvMemFifoWait nvmf_runlist_block(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRecoveryTarget& t) {
  if (ga100_style(chip)) {
    if (!block_ok(t.block)) [[unlikely]] return W::BadArgument;
    bar0.write32(t.block + kRbSchedDisable, bar0.read32(t.block + kRbSchedDisable) | 1u);
    return W::Ok;
  }
  if (fermi(chip)) {
    if (t.gf100_block_mask == 0) [[unlikely]] return W::BadArgument;
    bar0.write32(kRunlistBlock, bar0.read32(kRunlistBlock) | t.gf100_block_mask);
    return W::Ok;
  }
  if (!gk104_style(chip)) [[unlikely]] return W::Unsupported;
  if (t.runlist > 10) [[unlikely]] return W::BadArgument;
  bar0.write32(kRunlistBlock, bar0.read32(kRunlistBlock) | (1u << t.runlist));
  return W::Ok;
}

NvMemFifoWait nvmf_runlist_unblock(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRecoveryTarget& t) {
  if (ga100_style(chip)) {
    if (!block_ok(t.block)) [[unlikely]] return W::BadArgument;
    bar0.write32(t.block + kRbSchedDisable, bar0.read32(t.block + kRbSchedDisable) & ~1u);
    return W::Ok;
  }
  if (fermi(chip)) {
    if (t.gf100_block_mask == 0) [[unlikely]] return W::BadArgument;
    bar0.write32(kRunlistBlock, bar0.read32(kRunlistBlock) & ~t.gf100_block_mask);
    return W::Ok;
  }
  if (!gk104_style(chip)) [[unlikely]] return W::Unsupported;
  if (t.runlist > 10) [[unlikely]] return W::BadArgument;
  bar0.write32(kRunlistBlock, bar0.read32(kRunlistBlock) & ~(1u << t.runlist));
  return W::Ok;
}

NvMemFifoWait nvmf_recovery_runlist_preempt(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                            const NvMemFifoRecoveryTarget& t) {
  if (ga100_style(chip)) return nvmf_runlist_preempt(chip, bar0, time, t.block);
  if (!gk104_style(chip) || !chip.at_least(G::Volta)) [[unlikely]] return W::Unsupported;
  if (t.runlist > 10) [[unlikely]] return W::BadArgument;
  const uint32_t bit = 1u << t.runlist;
  bar0.write32(kRunlistPreempt, bit);
  return bar0.poll32(kRunlistPreempt, bit, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
}

NvMemFifoWait nvmf_pbdmas_wait_idle(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t mask) {
  const bool ga100 = ga100_style(chip);
  if (!ga100 && !gk104_style(chip)) [[unlikely]] return W::Unsupported;
  // One 2000 ms budget for all of them.
  const uint64_t start = time.now_us();
  for (uint32_t left = mask; left != 0; left &= left - 1) {
    const uint32_t p = static_cast<uint32_t>(__builtin_ctz(left));
    const uint32_t reg = ga100 ? kGa100PbdmaIdle + 0x800 * p : kPbdmaStatus + 4 * p;
    const uint64_t spent = time.now_us() - start;
    const uint64_t budget = spent >= kTimeoutUs ? 0 : kTimeoutUs - spent;
    if (!bar0.poll32(reg, kPbdmaBusy, 0, time, budget, kIntervalUs)) [[unlikely]] return W::Timeout;
  }
  return W::Ok;
}

NvMemFifoWait nvmf_runlist_fault_clear(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRecoveryTarget& t) {
  if (!gk104_style(chip)) [[unlikely]] return W::Unsupported;
  if (t.runlist > 10) [[unlikely]] return W::BadArgument;
  bar0.write32(kFaultClear, 1u << t.runlist);
  return W::Ok;
}

// ---- The recovery sequence ----

NvMemFifoWait nvmf_recover_runlist(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                   const NvMemFifoRecoveryTarget& t, ArrayView<const NvMemFifoChannelRef> killed_channels,
                                   ArrayView<const uint32_t> killed_tsgs, INvMemFifoRecoveryHooks& hooks, NvMemFifoRecoveryReport* report) {
  NvMemFifoRecoveryReport r;
  auto finish = [&](W result) {
    r.result = result;
    *report = r;
    return result;
  };
  if (t.engines.size() > 32) [[unlikely]] return finish(W::BadArgument);
  for (const uint32_t e : t.engines) {
    if (!nvmf_engine_status_register(chip, t.block, e).has_value()) [[unlikely]] return finish(W::BadArgument);
  }
  // 1. Block, and preempt where the hardware can.
  const W blocked = nvmf_runlist_block(chip, bar0, t);
  if (blocked != W::Ok) [[unlikely]] return finish(blocked);
  if (chip.at_least(G::Volta)) r.preempt_timed_out = nvmf_recovery_runlist_preempt(chip, bar0, time, t) == W::Timeout;
  // 2. Disable the killed channels (their removal from the runlist is the commit of step 5).
  for (const NvMemFifoChannelRef& c : killed_channels) {
    const W disabled = nvmf_channel_disable(chip, bar0, c);
    if (disabled != W::Ok) [[unlikely]] {
      (void)nvmf_runlist_unblock(chip, bar0, t);
      return finish(disabled);
    }
    ++r.channels_disabled;
  }
  // 3. PBDMAs idle (GK104+).
  if (!fermi(chip) && t.pbdma_mask != 0) r.pbdmas_timed_out = nvmf_pbdmas_wait_idle(chip, bar0, time, t.pbdma_mask) == W::Timeout;
  // 4. Reset every engine that holds a killed channel or group.
  for (uint32_t i = 0; i < t.engines.size(); ++i) {
    const NvMemFifoEngineStatus s = nvmf_decode_engine_status(chip, bar0.read32(nvmf_engine_status_register(chip, t.block, t.engines[i]).value()));
    bool hit = false;
    for (const NvMemFifoChannelRef& c : killed_channels) hit |= !chip.per_runlist_blocks && nvmf_engine_holds(s, c.id, false);
    for (const uint32_t tsg : killed_tsgs) hit |= nvmf_engine_holds(s, tsg, true);
    if (!hit) continue;
    if (hooks.reset_engine(t.engines[i])) r.engines_reset |= 1u << i;
    else r.engine_reset_failed |= 1u << i;
  }
  // 5. Commit and clear the fault state.
  const W committed = hooks.commit_runlist();
  if (gk104_style(chip)) (void)nvmf_runlist_fault_clear(chip, bar0, t);
  // 6. Unblock.
  (void)nvmf_runlist_unblock(chip, bar0, t);
  if (committed != W::Ok) [[unlikely]] return finish(committed);
  if (r.engine_reset_failed != 0) [[unlikely]] return finish(W::Timeout);
  return finish(W::Ok);
}

// ---- Context-switch timeouts ----

NvMemFifoWait nvmf_gf100_forced_faults_begin(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ArrayView<const NvMemFifoForcedFault> faults) {
  if (!chip.at_least(G::Fermi) || chip.at_least(G::Volta) || chip.gsp_only) [[unlikely]] return W::Unsupported;
  for (const NvMemFifoForcedFault& f : faults) {
    if (f.fault_id > 0xff || f.engine >= 32) [[unlikely]] return W::BadArgument;
  }
  bar0.write32(kIntrEnable, bar0.read32(kIntrEnable) & ~kSchedErrorBit);
  for (const NvMemFifoForcedFault& f : faults) bar0.write32(kFaultTrigger + 4 * f.engine, kForcedBit | f.fault_id);
  return W::Ok;
}

bool nvmf_gf100_fault_forced(driver::IRegisterSpace& bar0, uint32_t engine) {
  if (engine >= 32) [[unlikely]] return false;
  const uint32_t v = bar0.read32(kFaultTrigger + 4 * engine);
  return v != 0xffffffffu && (v & kForcedBit) != 0;
}

NvMemFifoWait nvmf_gf100_forced_faults_end(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ArrayView<const NvMemFifoForcedFault> faults) {
  if (!chip.at_least(G::Fermi) || chip.at_least(G::Volta) || chip.gsp_only) [[unlikely]] return W::Unsupported;
  for (const NvMemFifoForcedFault& f : faults) {
    if (f.engine >= 32) [[unlikely]] return W::BadArgument;
  }
  for (const NvMemFifoForcedFault& f : faults) bar0.write32(kFaultTrigger + 4 * f.engine, 0);
  bar0.write32(kIntrEnable, bar0.read32(kIntrEnable) | kSchedErrorBit);
  return W::Ok;
}

NvMemFifoCtxswTimeout nvmf_decode_ctxsw_timeout(uint32_t engine, uint32_t info) {
  NvMemFifoCtxswTimeout t;
  t.engine = engine;
  t.previous_tsg = info & 0x3fff;
  t.next_tsg = (info >> 16) & 0x3fff;   // shifted down (nouveau's LOAD case does not shift; document 14.6)
  t.state = static_cast<NvMemFifoCtxswState>((info >> 14) & 3);
  t.status = static_cast<NvMemFifoCtxswStatus>(info >> 30);
  t.tsg = t.state == NvMemFifoCtxswState::Load ? t.next_tsg : t.previous_tsg;
  t.recover = t.status == NvMemFifoCtxswStatus::AwaitingAck;
  return t;
}

Optional<uint32_t> nvmf_tu102_ctxsw_timeouts(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ArrayView<NvMemFifoCtxswTimeout> out) {
  if (!gk104_style(chip) || !chip.at_least(G::Turing)) [[unlikely]] return {};
  const uint32_t mask = bar0.read32(kFaultTrigger);
  if (mask == 0xffffffffu) [[unlikely]] return {};
  uint32_t n = 0;
  uint32_t taken = 0;   // only the records handed over are acknowledged; the rest stay pending for the next call
  for (uint32_t left = mask; left != 0 && n < out.size(); left &= left - 1) {
    const uint32_t e = static_cast<uint32_t>(__builtin_ctz(left));
    out[n++] = nvmf_decode_ctxsw_timeout(e, bar0.read32(kCtxswInfo + 4 * e));
    taken |= 1u << e;
  }
  if (taken != 0) bar0.write32(kFaultTrigger, taken);
  return n;
}

Optional<uint32_t> nvmf_ga100_ctxsw_timeouts(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t block,
                                            ArrayView<NvMemFifoCtxswTimeout> out) {
  if (!ga100_style(chip) || !block_ok(block)) [[unlikely]] return {};
  const uint32_t intr = bar0.read32(block + kRbIntr0);
  if (intr == 0xffffffffu) [[unlikely]] return {};
  uint32_t n = 0;
  for (uint32_t e = 0; e < kRbEngines; ++e) {
    if (!((intr >> e) & 1) || n >= out.size()) continue;
    out[n++] = nvmf_decode_ctxsw_timeout(e, bar0.read32(block + kRbCtxswInfo + kRbEngineStride * e));
    bar0.write32(block + kRbIntr0, 1u << e);
  }
  return n;
}

}  // namespace hardware::nv_memfifo
