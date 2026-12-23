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

// Recovery of docs/Hardware/Nvidia/NVE0Kepler.md 15.7: the channel error recovery (PBDMA fatal bits, MMU faults, the end of a
// context-switch timeout) and the context-switch timeout's MMU-fault trigger, as members of NvKeplerFifoManager.
//
// Decisions where 15.7 leaves room (status file, "Never run on hardware"):
//  - An engine "still holding the channel" is one of the runlist whose ENGINE_STATUS owner (table 5.4a's rule) is the channel (or its
//    TSG) and that is BUSY, FAULTED or in a context switch: an idle engine whose PREV_ID merely names the channel holds nothing.
//  - Step 2's "remove the channel from the runlist" builds the list without it; step 4 submits that list, so the runlist is written
//    once. The wait of step 4 comes after the fault clear and the unblock, in 15.7's order.
//  - A channel of a TSG takes the whole TSG with it (the preempt and the runlist entry are the TSG's).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kFifoIntr = 0x002100, kFifoIntrEnable = 0x002140;   // 5.4

// 15.7 step 2: every PBDMA serving `runlist` idle (bits 15:13 of 0x003080 + p * 4 clear), one 2 s budget for all of them.
S wait_pbdmas_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const mf::NvMemFifoPbdmas& pbdmas, uint32_t runlist) {
  uint32_t serving = 0;
  for (uint32_t p = 0; p < mf::kNvmfMaxPbdmas; ++p) {
    serving |= (((pbdmas.mask >> p) & 1u) != 0 && ((pbdmas.runlists[p] >> runlist) & 1u) != 0) ? (1u << p) : 0u;
  }
  bool lost = false;
  const bool idle = driver::IRegisterSpace::poll(time, kNvKeplerWaitUs, kNvKeplerPollIntervalUs, [&] {
    uint32_t busy = 0;
    for (uint32_t left = serving; left != 0; left &= left - 1) {
      const uint32_t p = static_cast<uint32_t>(__builtin_ctz(left));
      const uint32_t status = bar0.read32(kNvKeplerPbdmaStatus + p * 4);
      lost = lost || status == kAllOnes;
      busy |= status & kNvKeplerPbdmaBusy;
    }
    return lost || busy == 0;
  });
  if (lost) [[unlikely]] return S::DeviceLost;
  return idle ? S::Ok : S::Timeout;
}

}  // namespace

Optional<uint32_t> NvKeplerFifoManager::channel_by_instance(uint64_t instance) const {
  if (!ready_ || instance == 0) return {};
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    const ChannelSlot& c = channels_[id];
    if (c.used && c.instance == instance) return id;
  }
  return {};
}

NvKeplerStatus NvKeplerFifoManager::recover_channel(uint32_t id, bool nvidia_firmware, NvKeplerRecovery* out) {
  if (!ready_ || out == nullptr || id >= channels_.count() || !channels_[id].used) [[unlikely]] return S::BadArgument;
  if (channels_[id].faulted) [[unlikely]] return S::BadState;
  driver::IRegisterSpace& bar0 = instmem_.bar0();
  driver::ITimeSource& time = instmem_.time();
  const mf::NvMemFifoChip& m = instmem_.memfifo();
  const ChannelSlot& slot = channels_[id];
  NvKeplerRecovery r;
  r.runlist = slot.runlist;
  r.tsg = slot.tsg != kNvKeplerNoTsg;
  r.owner = r.tsg ? slot.tsg : id;
  if (bar0.read32(0x000000) == kAllOnes) [[unlikely]] return S::DeviceLost;

  // Step 1: block the runlist, disable the channel (each member of its TSG), preempt.
  S status = nvk_runlist_block(bar0, r.runlist, true);
  if (status != S::Ok) [[unlikely]] return status;
  for (uint32_t c = 0; c < channels_.count(); ++c) {
    ChannelSlot& member = channels_[c];
    const bool affected = member.used && (c == id || (r.tsg && member.tsg == slot.tsg));
    if (!affected) continue;
    if (member.instance != 0) {
      mf::NvMemFifoChannelRef ref;
      ref.id = c;
      ref.instance = member.instance;
      ref.runlist = member.runlist;
      const S disabled = nvk_status_from_wait(mf::nvmf_channel_disable(m, bar0, ref));
      if (disabled != S::Ok) [[unlikely]] return disabled;
    }
    // Step 2 (first half): off the runlist, for good.
    r.channels += member.listed ? 1u : 0u;
    member.listed = false;
    member.faulted = true;
  }
  status = nvk_preempt(bar0, time, chip(), r.owner, r.tsg);
  if (status == S::DeviceLost) [[unlikely]] return status;
  r.preempt_timeout = status == S::Timeout;

  // Step 2: the runlist's PBDMAs idle.
  status = wait_pbdmas_idle(bar0, time, state_.pbdmas, r.runlist);
  if (status == S::DeviceLost) [[unlikely]] return status;
  r.pbdma_timeout = status == S::Timeout;

  // Step 3: reset every engine of the runlist that still holds the channel.
  const bool gr_loading = nvk_gr_ctxsw_loading(bar0, nvidia_firmware);
  for (uint32_t k = 0; k < kNvKeplerEngineKinds; ++k) {
    const NvKeplerEngineKind kind = static_cast<NvKeplerEngineKind>(k);
    const NvKeplerEngine& e = state_.engines[kind];
    if (!e.present || !e.has_runlist || e.runlist != r.runlist || !e.has_engine_id) continue;
    const Optional<uint32_t> raw = nvk_engine_status_read(bar0, e.engine_id);
    if (!raw.has_value()) [[unlikely]] return S::DeviceLost;
    const NvKeplerEngineStatus st = nvk_engine_status_decode(raw.value(), kind == NvKeplerEngineKind::Gr && gr_loading);
    const bool holds = st.owner == r.owner && st.owner_is_tsg == r.tsg && (st.busy || st.faulted || st.ctxsw);
    const uint32_t bit = state_.engines.reset_bit(kind);
    if (!holds || bit == 0) continue;
    status = nvk_mc_reset(bar0, bit);
    if (status != S::Ok) [[unlikely]] return status;
    r.reset_engines |= 1u << k;
  }

  // Step 4: the runlist without the channel, the fault state cleared, the runlist allowed, then the wait for the update.
  status = commit(r.runlist, false);
  if (status != S::Ok) [[unlikely]] {
    (void)nvk_runlist_block(bar0, r.runlist, false);
    *out = r;
    return status;
  }
  (void)nvk_runlist_clear_fault(bar0, r.runlist);
  (void)nvk_runlist_block(bar0, r.runlist, false);
  *out = r;
  return nvk_runlist_wait(bar0, time, r.runlist);
}

NvKeplerStatus NvKeplerFifoManager::recover_ctxsw_timeout(NvKeplerCtxswRecovery* out) {
  if (!ready_ || out == nullptr) [[unlikely]] return S::BadArgument;
  driver::IRegisterSpace& bar0 = instmem_.bar0();
  NvKeplerCtxswRecovery r;
  for (uint32_t k = 0; k < kNvKeplerEngineKinds; ++k) {
    const NvKeplerEngine& e = state_.engines.engine[k];
    if (!e.present || !e.has_engine_id || !e.has_fault_id || !e.has_runlist) continue;
    const Optional<uint32_t> raw = nvk_engine_status_read(bar0, e.engine_id);
    if (!raw.has_value()) [[unlikely]] return S::DeviceLost;
    const NvKeplerEngineStatus st = nvk_engine_status_decode(raw.value(), false);
    if (!st.busy || !st.ctxsw) continue;
    // Step 1: block the runlist. Step 2: SCHED_ERROR masked and acknowledged, the fault triggered.
    if ((r.runlists & (1u << e.runlist)) == 0) {
      const S blocked = nvk_runlist_block(bar0, e.runlist, true);
      if (blocked != S::Ok) [[unlikely]] return blocked;
      r.runlists |= 1u << e.runlist;
    }
    bar0.update32(kFifoIntrEnable, kNvKeplerFifoSchedError, 0);
    bar0.write32(kFifoIntr, kNvKeplerFifoSchedError);
    bar0.write32(kNvKeplerEngineFaultTrigger + uint32_t{e.engine_id} * 4, kNvKeplerFaultTriggerBit | e.fault_id);
    r.triggered |= 1u << k;
  }
  // Step 3: allow the runlists again (the hardware keeps them stopped until the faults are handled).
  for (uint32_t left = r.runlists; left != 0; left &= left - 1) {
    (void)nvk_runlist_block(bar0, static_cast<uint32_t>(__builtin_ctz(left)), false);
  }
  *out = r;
  return S::Ok;
}

Optional<uint32_t> NvKeplerFifoManager::owner_of_fault_unit(uint32_t fault_unit, bool nvidia_firmware) const {
  if (!ready_) return {};
  driver::IRegisterSpace& bar0 = instmem_.bar0();
  for (uint32_t k = 0; k < kNvKeplerEngineKinds; ++k) {
    const NvKeplerEngine& e = state_.engines.engine[k];
    if (!e.present || !e.has_engine_id || !e.has_fault_id || e.fault_id != fault_unit) continue;
    const Optional<uint32_t> raw = nvk_engine_status_read(bar0, e.engine_id);
    if (!raw.has_value()) [[unlikely]] return {};
    const bool gr = static_cast<NvKeplerEngineKind>(k) == NvKeplerEngineKind::Gr;
    const NvKeplerEngineStatus st = nvk_engine_status_decode(raw.value(), gr && nvk_gr_ctxsw_loading(bar0, nvidia_firmware));
    for (uint32_t id = 0; id < channels_.count(); ++id) {
      const ChannelSlot& c = channels_[id];
      if (!c.used || c.faulted) continue;
      if (st.owner_is_tsg ? (c.tsg == st.owner) : (id == st.owner && c.tsg == kNvKeplerNoTsg)) return id;
    }
    return {};
  }
  return {};
}

bool NvKeplerFifoManager::fault_triggered(uint32_t fault_unit) {
  if (!ready_) return false;
  driver::IRegisterSpace& bar0 = instmem_.bar0();
  bool triggered = false;
  for (const NvKeplerEngine& e : state_.engines.engine) {
    if (!e.present || !e.has_engine_id || !e.has_fault_id || e.fault_id != fault_unit) continue;
    const uint32_t offset = kNvKeplerEngineFaultTrigger + uint32_t{e.engine_id} * 4;
    const uint32_t value = bar0.read32(offset);
    if (value == kAllOnes || (value & kNvKeplerFaultTriggerBit) == 0) continue;
    bar0.write32(offset, 0);
    triggered = true;
  }
  if (triggered) bar0.update32(kFifoIntrEnable, kNvKeplerFifoSchedError, kNvKeplerFifoSchedError);
  return triggered;
}

}  // namespace hardware::nv_kepler
