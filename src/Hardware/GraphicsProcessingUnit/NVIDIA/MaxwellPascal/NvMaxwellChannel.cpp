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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"

namespace hardware::nv_maxwell {
namespace {

using A = nv_memfifo::NvMemFifoAperture;
constexpr uint64_t kBit40 = uint64_t{1} << 40;
constexpr uint32_t kMaxId = 0xfff;
constexpr uint32_t kRamfcConfig = 0xf4, kRamfcConfigPrivileged = 0x100;   // 10.1: Pascal, privileged channels

// The channel-descriptor target field (0x800000 bits 29:28, the instance-block aperture code of 9.1).
Optional<uint32_t> target_code(A aperture) {
  switch (aperture) {
    case A::Vram: return 0u;
    case A::SystemCoherent: return 2u;
    case A::SystemNonCoherent: return 3u;
    case A::Peer: break;
  }
  return {};
}

bool placed(uint64_t address, uint64_t align) { return (address & (align - 1)) == 0 && address < kBit40; }
bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// The masked write of a channel-control trigger bit (10.1 step 7, the stop sequence).
NvMaxwellStatus control(driver::IRegisterSpace& bar0, uint32_t id, uint32_t bit) {
  if (id > kMaxId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return nvmaxwell_update(bar0, reg::kFifoChannelControl + reg::kFifoChannelStride * id, bit, bit);
}

}  // namespace

NvMaxwellStatus nvmaxwell_channel_prepare(const NvMaxwellChip& chip, const NvMaxwellChannelDesc& c) {
  const NvMaxwellChannelMemory& m = c.memory;
  if (c.id > kMaxId || m.instance.size() < kChannelInstanceBytes || m.userd.size() < kFifoUserdBytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!placed(m.instance_address, kChannelInstanceBytes) || !placed(m.userd_address, kFifoUserdBytes) || !placed(m.gpfifo_address, 8) ||
      !power_of_two(m.gpfifo_entries) || m.gpfifo_entries < 2 || m.gpfifo_entries > kGpfifoMaxEntries) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if (m.instance_aperture == A::Peer || m.userd_aperture == A::Peer) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.tegra && (m.instance_aperture == A::Vram || m.userd_aperture == A::Vram)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;

  // RAMFC (10.1 step 3): MemoryAndFifo's GK104-class writer stores exactly the words of the table (USERD with its target, SIGNATURE, ACQUIRE,
  // GP_BASE/GP_BASE_HI with LIMIT2, PB_HEADER, SUBDEVICE 0x30000fff, FORMATS, TARGET, word 46, HCE_CTRL, CHID, the two timeslices) after
  // clearing 0x000-0x1ff. Pascal's CONFIG word follows.
  nv_memfifo::NvMemFifoRamfc ramfc;
  ramfc.gpfifo.address = m.gpfifo_address;
  ramfc.gpfifo.entries = m.gpfifo_entries;
  ramfc.userd = m.userd_address;
  ramfc.userd_aperture = m.userd_aperture;
  ramfc.channel = c.id;
  ramfc.privileged = c.privileged;
  if (!nv_memfifo::nvmf_ramfc(mf, m.instance, ramfc)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.is_pascal() && c.privileged && !nv_memfifo::nvmf_store32(m.instance, kRamfcConfig, kRamfcConfigPrivileged)) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  // Step 2: the page directory (+0x200..+0x20c), checked against the chip's rules of 9.1.
  const NvMaxwellStatus root = nvmaxwell_bind_instance(chip, m.instance, c.root, c.replayable);
  if (root != NvMaxwellStatus::Ok) [[unlikely]] return root;
  // Step 4: the USERD words.
  static constexpr uint32_t kCleared[] = {0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, kUserdGpGet, kUserdGpPut};
  for (const uint32_t at : kCleared) {
    if (!nv_memfifo::nvmf_store32(m.userd, at, 0)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_channel_bind(driver::IRegisterSpace& bar0, uint32_t id, uint8_t runlist, uint64_t instance, A aperture) {
  const Optional<uint32_t> target = target_code(aperture);
  if (id > kMaxId || runlist >= kMaxRunlists || !placed(instance, kChannelInstanceBytes) || !target.has_value()) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  const uint32_t at = reg::kFifoChannelInstance + reg::kFifoChannelStride * id;
  const NvMaxwellStatus selected = nvmaxwell_update(bar0, at + 4, reg::kFifoChannelRunlistMask, uint32_t{runlist} << 16);
  if (selected != NvMaxwellStatus::Ok) [[unlikely]] return selected;
  bar0.write32(at, reg::kFifoChannelBound | (target.value() << 28) | static_cast<uint32_t>(instance >> 12));
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_channel_enable(driver::IRegisterSpace& bar0, uint32_t id) { return control(bar0, id, reg::kFifoChannelEnableSet); }
NvMaxwellStatus nvmaxwell_channel_disable(driver::IRegisterSpace& bar0, uint32_t id) { return control(bar0, id, reg::kFifoChannelEnableClear); }

NvMaxwellStatus nvmaxwell_channel_unbind(driver::IRegisterSpace& bar0, uint32_t id) {
  if (id > kMaxId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  bar0.write32(reg::kFifoChannelInstance + reg::kFifoChannelStride * id, 0);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_preempt(driver::IRegisterSpace& bar0, driver::ITimeSource& time, bool tsg, uint32_t id) {
  if (id > kMaxId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  bar0.write32(reg::kFifoPreempt, tsg ? (reg::kFifoPreemptTsg | id) : id);
  return nvmaxwell_poll(bar0, time, reg::kFifoPreempt, reg::kFifoPreemptPending, 0);
}

NvMaxwellStatus nvmaxwell_runlist_submit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint8_t runlist, A aperture, uint64_t address,
                                         uint32_t count) {
  uint32_t target = 0;
  switch (aperture) {
    case A::Vram: target = 0; break;
    case A::SystemNonCoherent: target = 3; break;
    default: return NvMaxwellStatus::BadArgument;   // 10.2: VRAM or non-coherent system memory
  }
  if (runlist >= kMaxRunlists || count > kMaxRunlistEntries || !placed(address, 0x1000)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  bar0.write32(reg::kFifoRunlistBase, (target << 28) | static_cast<uint32_t>(address >> 12));
  bar0.write32(reg::kFifoRunlistSubmit, (uint32_t{runlist} << 20) | count);
  return nvmaxwell_poll(bar0, time, reg::kFifoRunlistStatus + 8u * runlist, reg::kFifoRunlistPending, 0);
}

Optional<NvMaxwellGpfifoEntry> nvmaxwell_gpfifo_entry(uint64_t address, uint32_t words, bool subroutine, bool no_prefetch) {
  if ((address & 3) != 0 || address >= kBit40 || words == 0 || words > 0x1fffff) [[unlikely]] return {};
  NvMaxwellGpfifoEntry e;
  e.word0 = static_cast<uint32_t>(address) & ~3u;
  e.word1 = (static_cast<uint32_t>(address >> 32) & 0xff) | (subroutine ? 1u << 9 : 0u) | (words << 10) | (no_prefetch ? 1u << 31 : 0u);
  return e;
}

NvMaxwellStatus nvmaxwell_kick(ByteView userd, uint32_t put, uint32_t entries) {
  if (userd.size() < kFifoUserdBytes || put >= entries) [[unlikely]] return NvMaxwellStatus::BadArgument;
  // The ring entries must be visible before GP_PUT (10.4: the host polls USERD).
  __atomic_thread_fence(__ATOMIC_RELEASE);
  if (!nv_memfifo::nvmf_store32(userd, kUserdGpPut, put)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

Optional<uint32_t> nvmaxwell_gp_get(ConstByteView userd) {
  uint32_t value = 0;
  if (!nv_memfifo::nvmf_load32(userd, kUserdGpGet, &value)) [[unlikely]] return {};
  return value;
}

// ---- NvMaxwellScheduler ----

NvMaxwellScheduler::NvMaxwellScheduler(allocators::IAllocator& allocator, const NvMaxwellChip& chip, const NvMaxwellFifoInfo& fifo)
    : chip_(chip), channels_(fifo.channels), channel_list_(allocator), tsgs_(allocator), scratch_(allocator) {
  mf_ok_ = nvmaxwell_memfifo_chip(chip, &mf_) == NvMaxwellStatus::Ok;
  for (uint32_t e = 0; e < fifo.engine_count && e < kFifoMaxEngines; ++e) {
    if (fifo.engines[e].runlist < kMaxRunlists) runlist_engines_ |= 1u << fifo.engines[e].runlist;
  }
  for (uint32_t p = 0; p < kFifoMaxPbdmas; ++p) {
    if (((fifo.pbdma_mask >> p) & 1) == 0) continue;
    for (uint32_t r = 0; r < kMaxRunlists; ++r) runlists_[r].pbdmas += (fifo.pbdma_runlists[p] >> r) & 1;
  }
}

int64_t NvMaxwellScheduler::channel_index(uint32_t id) const {
  for (uint64_t i = 0; i < channel_list_.count(); ++i) {
    if (channel_list_[i].id == id) return static_cast<int64_t>(i);
  }
  return -1;
}

int64_t NvMaxwellScheduler::tsg_index(uint32_t id) const {
  for (uint64_t i = 0; i < tsgs_.count(); ++i) {
    if (tsgs_[i].id == id) return static_cast<int64_t>(i);
  }
  return -1;
}

uint32_t NvMaxwellScheduler::tsg_live_channels(uint32_t id) const {
  uint32_t n = 0;
  for (const NvMaxwellChannelRecord& c : channel_list_) n += c.in_tsg & (c.tsg == id) & !c.dead;
  return n;
}

NvMaxwellStatus NvMaxwellScheduler::add_runlist(uint8_t runlist, const NvMaxwellRunlistBuffer& first, const NvMaxwellRunlistBuffer& second) {
  kernel::ScopedMutex lock(mutex_);
  if (runlist >= kMaxRunlists || ((runlist_engines_ >> runlist) & 1) == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const NvMaxwellRunlistBuffer* const both[] = {&first, &second};
  for (const NvMaxwellRunlistBuffer* b : both) {
    const bool aperture_ok = b->aperture == A::SystemNonCoherent || (b->aperture == A::Vram && !chip_.tegra);
    if (!aperture_ok || !placed(b->address, 0x1000) || b->view.size() < kRunlistEntryBytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  Runlist& r = runlists_[runlist];
  if (r.present) [[unlikely]] return NvMaxwellStatus::InUse;
  r.present = true;
  r.buffers[0] = first;
  r.buffers[1] = second;
  r.current = 1;
  r.count = 0;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellScheduler::create_tsg(uint8_t runlist, uint32_t id, nv_memfifo::NvMemFifoTimeslice timeslice) {
  kernel::ScopedMutex lock(mutex_);
  // 10.2: the TSG header holds the timeslice scale in bits 15:14, so it is at most 3 (a larger value would spill into bits 17:16).
  if (runlist >= kMaxRunlists || !runlists_[runlist].present || id > kMaxId || id >= channels_ || timeslice.timeout == 0 ||
      timeslice.scale > kTsgTimesliceScaleMax) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if (tsg_index(id) >= 0) [[unlikely]] return NvMaxwellStatus::InUse;
  Tsg t;
  t.id = id;
  t.runlist = runlist;
  t.timeslice = timeslice;
  if (!tsgs_.push_back(t)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellScheduler::destroy_tsg(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  const int64_t at = tsg_index(id);
  if (at < 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  for (const NvMaxwellChannelRecord& c : channel_list_) {
    if (c.in_tsg && c.tsg == id) [[unlikely]] return NvMaxwellStatus::InUse;   // dead channels too: their owner still has to close them
  }
  if (!tsgs_.remove_at(static_cast<uint64_t>(at))) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellScheduler::commit_locked(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint8_t runlist) {
  if (!mf_ok_) [[unlikely]] return NvMaxwellStatus::Unsupported;
  Runlist& r = runlists_[runlist];
  if (!r.present) [[unlikely]] return NvMaxwellStatus::BadArgument;
  // The items: each TSG with live channels as a header followed by exactly its channels, then the channels without a TSG (Maxwell).
  scratch_.clear();
  for (const Tsg& t : tsgs_) {
    if (t.runlist != runlist) continue;
    const uint32_t members = tsg_live_channels(t.id);
    if (members == 0) continue;
    if (members > kMaxTsgChannels) [[unlikely]] return NvMaxwellStatus::BadArgument;   // (open_channel keeps groups within 63)
    nv_memfifo::NvMemFifoRunlistItem header;
    header.tsg = true;
    header.id = t.id;
    header.tsg_channels = members;
    header.timeslice = t.timeslice;
    if (!scratch_.push_back(header)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
    for (const NvMaxwellChannelRecord& c : channel_list_) {
      if (!c.in_tsg || c.tsg != t.id || c.dead) continue;
      nv_memfifo::NvMemFifoRunlistItem item;
      item.id = c.id;
      item.runqueue = c.runq;
      item.instance = c.instance;
      if (!scratch_.push_back(item)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
    }
  }
  for (const NvMaxwellChannelRecord& c : channel_list_) {
    if (c.in_tsg || c.dead || c.runlist != runlist) continue;
    nv_memfifo::NvMemFifoRunlistItem item;
    item.id = c.id;
    item.runqueue = c.runq;
    item.instance = c.instance;
    if (!scratch_.push_back(item)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  }
  if (scratch_.count() > kMaxRunlistEntries) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint32_t next = r.current ^ 1;
  const NvMaxwellRunlistBuffer& buffer = r.buffers[next];
  const Optional<uint32_t> count = nv_memfifo::nvmf_runlist_write(mf_, scratch_.view(), buffer.view);
  if (!count.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;   // the buffer is too small, or an item cannot be encoded
  const NvMaxwellStatus submitted = nvmaxwell_runlist_submit(bar0, time, runlist, buffer.aperture, buffer.address, count.value());
  if (submitted == NvMaxwellStatus::Ok || submitted == NvMaxwellStatus::Timeout) {
    // A timed-out update may still be reading the new list: it becomes the current one, and the old buffer is the next to be rewritten.
    r.current = next;
    r.count = count.value();
  }
  return submitted;
}

NvMaxwellStatus NvMaxwellScheduler::commit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint8_t runlist) {
  kernel::ScopedMutex lock(mutex_);
  if (runlist >= kMaxRunlists) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return commit_locked(bar0, time, runlist);
}

NvMaxwellStatus NvMaxwellScheduler::open_channel(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellChannelDesc& channel,
                                                 Optional<uint32_t> tsg, uint8_t runq) {
  kernel::ScopedMutex lock(mutex_);
  const uint8_t runlist = channel.runlist;
  if (channel.id >= channels_ || runlist >= kMaxRunlists || !runlists_[runlist].present) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip_.tsg_required && !tsg.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;   // 10.2, 10.3: Pascal channels in TSGs
  // Pascal: runq selects one of the runlist's PBDMAs (10.2); Maxwell entries have no such bit.
  if (chip_.is_pascal() ? runq >= runlists_[runlist].pbdmas || runq > 1 : runq != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (tsg.has_value()) {
    const int64_t t = tsg_index(tsg.value());
    if (t < 0 || tsgs_[static_cast<uint64_t>(t)].runlist != runlist) [[unlikely]] return NvMaxwellStatus::BadArgument;
    uint32_t members = 0;
    for (const NvMaxwellChannelRecord& c : channel_list_) members += c.in_tsg & (c.tsg == tsg.value());
    if (members >= kMaxTsgChannels) [[unlikely]] return NvMaxwellStatus::InUse;
  }
  if (channel_index(channel.id) >= 0) [[unlikely]] return NvMaxwellStatus::InUse;

  // Steps 2-4 in memory, then the flush of section 6 before the GPU is told about the block.
  NvMaxwellStatus s = nvmaxwell_channel_prepare(chip_, channel);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  NvMaxwellChannelRecord record;
  record.id = channel.id;
  record.runlist = runlist;
  record.in_tsg = tsg.has_value();
  record.tsg = tsg.has_value() ? tsg.value() : 0;
  record.runq = runq;
  record.instance = channel.memory.instance_address;
  record.aperture = channel.memory.instance_aperture;
  if (!channel_list_.push_back(record)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  const uint64_t at = channel_list_.count() - 1;
  s = nvmaxwell_host_flush(bar0, time);
  if (s == NvMaxwellStatus::Ok) s = nvmaxwell_channel_bind(bar0, channel.id, runlist, record.instance, record.aperture);   // step 5
  bool bound = s == NvMaxwellStatus::Ok;
  if (s == NvMaxwellStatus::Ok) s = commit_locked(bar0, time, runlist);                                                // step 6
  if (s == NvMaxwellStatus::Ok) s = nvmaxwell_channel_enable(bar0, channel.id);                                        // step 7
  if (s == NvMaxwellStatus::Ok) return NvMaxwellStatus::Ok;
  // Undo: off the runlist again (when the submit may have reached the hardware), then unbound.
  (void)channel_list_.remove_at(at);
  if (bound) {
    (void)nvmaxwell_channel_disable(bar0, channel.id);
    (void)commit_locked(bar0, time, runlist);
    (void)nvmaxwell_channel_unbind(bar0, channel.id);
  }
  return s;
}

NvMaxwellStatus NvMaxwellScheduler::close_channel(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  const int64_t at = channel_index(id);
  if (at < 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const NvMaxwellChannelRecord record = channel_list_[static_cast<uint64_t>(at)];
  NvMaxwellStatus first = NvMaxwellStatus::Ok;
  auto note = [&first](NvMaxwellStatus s) {
    if (first == NvMaxwellStatus::Ok) first = s;
  };
  if (!record.dead) {
    note(nvmaxwell_channel_disable(bar0, id));
    note(record.in_tsg ? nvmaxwell_preempt(bar0, time, true, record.tsg) : nvmaxwell_preempt(bar0, time, false, id));
  }
  (void)channel_list_.remove_at(static_cast<uint64_t>(at));
  if (!record.dead) note(commit_locked(bar0, time, record.runlist));
  note(nvmaxwell_channel_unbind(bar0, id));
  return first;
}

Optional<NvMaxwellChannelRecord> NvMaxwellScheduler::find_instance(uint64_t instance) const {
  kernel::ScopedMutex lock(mutex_);
  for (const NvMaxwellChannelRecord& c : channel_list_) {
    if (c.instance == instance) return c;
  }
  return {};
}

Optional<NvMaxwellChannelRecord> NvMaxwellScheduler::find_channel(uint32_t id) const {
  kernel::ScopedMutex lock(mutex_);
  const int64_t at = channel_index(id);
  if (at < 0) return {};
  return channel_list_[static_cast<uint64_t>(at)];
}

uint32_t NvMaxwellScheduler::group_of(uint32_t channel, ArrayView<uint32_t> out) const {
  kernel::ScopedMutex lock(mutex_);
  const int64_t at = channel_index(channel);
  if (at < 0) return 0;
  const NvMaxwellChannelRecord& self = channel_list_[static_cast<uint64_t>(at)];
  uint32_t n = 0;
  for (const NvMaxwellChannelRecord& c : channel_list_) {
    const bool member = self.in_tsg ? (c.in_tsg && c.tsg == self.tsg) : c.id == self.id;
    if (!member || c.dead) continue;
    if (n < out.size()) out[n] = c.id;
    ++n;
  }
  return n;
}

uint32_t NvMaxwellScheduler::kill(ArrayView<const uint32_t> channels) {
  kernel::ScopedMutex lock(mutex_);
  uint32_t killed = 0;
  for (const uint32_t id : channels) {
    const int64_t at = channel_index(id);
    if (at < 0) continue;
    NvMaxwellChannelRecord& c = channel_list_[static_cast<uint64_t>(at)];
    killed += !c.dead;
    c.dead = true;
  }
  return killed;
}

uint32_t NvMaxwellScheduler::runlist_entries(uint8_t runlist) const {
  kernel::ScopedMutex lock(mutex_);
  return runlist < kMaxRunlists ? runlists_[runlist].count : 0;
}

uint32_t NvMaxwellScheduler::channel_count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(channel_list_.count());
}

}  // namespace hardware::nv_maxwell
