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


// Suspend and resume (docs/Hardware/Nvidia/NVE0Kepler.md 15.8): the FIFO's channel side (nvgpu's steps 2 and 5, which the document
// recommends for a Kepler driver so that work in flight continues) and the device's sequence (nouveau's unit order, steps 1-5, and the
// resume through the init path of section 7 with every software object kept).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;

}  // namespace

NvKeplerStatus NvKeplerFifoManager::set_enabled(uint32_t id, bool enabled) {
  const ChannelSlot& slot = channels_[id];
  mf::NvMemFifoChannelRef ref;
  ref.id = id;
  ref.instance = slot.instance;
  ref.aperture = mf::NvMemFifoAperture::Vram;
  ref.runlist = slot.runlist;
  const mf::NvMemFifoChip& m = instmem_.memfifo();
  return nvk_status_from_wait(enabled ? mf::nvmf_channel_enable(m, instmem_.bar0(), ref) : mf::nvmf_channel_disable(m, instmem_.bar0(), ref));
}

void NvKeplerFifoManager::unpark(uint32_t runlists) {
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    ChannelSlot& slot = channels_[id];
    if (!slot.used || slot.instance == 0 || slot.faulted) continue;
    slot.listed = slot.listed || slot.parked;
    slot.parked = false;
    (void)set_enabled(id, true);
  }
  for (uint32_t r = 0; r < kNvKeplerRunlists; ++r) {
    if ((runlists >> r) & 1u) (void)commit(r);
  }
}

NvKeplerStatus NvKeplerFifoManager::suspend(NvKeplerFifoSuspend* out) {
  NvKeplerFifoSuspend local;
  NvKeplerFifoSuspend& report = out ? *out : local;
  report = NvKeplerFifoSuspend{};
  if (!ready_ || suspended_) [[unlikely]] return S::BadState;
  driver::IRegisterSpace& bar0 = instmem_.bar0();
  driver::ITimeSource& time = instmem_.time();
  if (bar0.read32(0x000000) == kAllOnes) [[unlikely]] return S::DeviceLost;
  const bool tsg = chip().tsg;

  // Step 2: disable every live channel (recovered ones are already off their runlists and disabled).
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    ChannelSlot& slot = channels_[id];
    if (!slot.used || slot.instance == 0) continue;
    if (slot.faulted) {
      ++report.faulted;
      continue;
    }
    const S disabled = set_enabled(id, false);
    if (disabled != S::Ok) [[unlikely]] {
      unpark(0);
      return disabled;
    }
    ++report.channels;
  }
  // Then preempt each channel, or its TSG once, so that the engine saves its context. cursors_ marks the TSGs already preempted
  // (commit() rebuilds it from scratch).
  if (tsg) {
    for (TsgCursor& cursor : cursors_) cursor = TsgCursor{};
  }
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    const ChannelSlot& slot = channels_[id];
    if (!slot.used || slot.instance == 0 || slot.faulted) continue;
    const bool in_tsg = slot.tsg != kNvKeplerNoTsg;
    if (in_tsg && cursors_[slot.tsg].count != 0) continue;
    if (in_tsg) cursors_[slot.tsg].count = 1;
    const S preempted = nvk_preempt(bar0, time, chip(), in_tsg ? slot.tsg : id, in_tsg);
    if (preempted != S::Ok) [[unlikely]] {
      unpark(0);
      return preempted;
    }
    ++report.preempts;
  }
  // Off their runlists: one update per runlist that had any of them listed.
  uint32_t listed = 0;
  for (ChannelSlot& slot : channels_) {
    if (!slot.used || slot.instance == 0 || slot.faulted || !slot.listed) continue;
    slot.parked = true;
    slot.listed = false;
    listed |= 1u << slot.runlist;
  }
  for (uint32_t r = 0; r < kNvKeplerRunlists; ++r) {
    if (((listed >> r) & 1u) == 0) continue;
    const S committed = commit(r);
    if (committed != S::Ok) [[unlikely]] {
      unpark(listed);
      return committed;
    }
  }
  // Unbind every bound channel (CHAN_INST = 0), the recovered ones too: nothing of the FIFO survives the power-off.
  const mf::NvMemFifoChip& m = instmem_.memfifo();
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    const ChannelSlot& slot = channels_[id];
    if (!slot.used || slot.instance == 0) continue;
    mf::NvMemFifoChannelRef ref;
    ref.id = id;
    ref.instance = slot.instance;
    ref.runlist = slot.runlist;
    const S unbound = nvk_status_from_wait(mf::nvmf_channel_unbind(m, bar0, ref));
    if (unbound != S::Ok) [[unlikely]] return unbound;   // only DeviceLost: the device is gone, nothing to undo
  }
  report.runlists = listed;
  suspended_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerFifoManager::resume() {
  if (!ready_ || !suspended_) [[unlikely]] return S::BadState;
  driver::IRegisterSpace& bar0 = instmem_.bar0();
  // 7.8 steps 1-5 with the USERD area where it was (its BAR1 mapping came back with the instance memory).
  const S init = nvk_fifo_init(bar0, chip(), userd_bar1_, &state_);
  if (init != S::Ok) [[unlikely]] return init;
  // Step 5 of 15.8: every channel bound again and enabled (the recovered ones stay unbound: their owners destroy them).
  const mf::NvMemFifoChip& m = instmem_.memfifo();
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    ChannelSlot& slot = channels_[id];
    if (!slot.used || slot.instance == 0 || slot.faulted) continue;
    mf::NvMemFifoChannelRef ref;
    ref.id = id;
    ref.instance = slot.instance;
    ref.aperture = mf::NvMemFifoAperture::Vram;
    ref.runlist = slot.runlist;
    const S bound = nvk_status_from_wait(mf::nvmf_channel_bind(m, bar0, ref));
    if (bound != S::Ok) [[unlikely]] return bound;
    const S enabled = nvk_status_from_wait(mf::nvmf_channel_enable(m, bar0, ref));
    if (enabled != S::Ok) [[unlikely]] return enabled;
  }
  // 7.8 step 6: every runlist submitted again (the runlist registers were lost), with the channels suspend() took off.
  for (ChannelSlot& slot : channels_) {
    slot.listed = slot.listed || slot.parked;
    slot.parked = false;
  }
  for (uint32_t r = 0; r < kNvKeplerRunlists; ++r) {
    if (!runlists_[r].used) continue;
    const S committed = commit(r);
    if (committed != S::Ok) [[unlikely]] return committed;
  }
  suspended_ = false;
  return S::Ok;
}

}  // namespace hardware::nv_kepler
