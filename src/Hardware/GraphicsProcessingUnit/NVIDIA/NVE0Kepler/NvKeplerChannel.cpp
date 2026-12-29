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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;
using A = mf::NvMemFifoAperture;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint32_t kRunlistEntryBytes = 8;
constexpr uint32_t kTsgHeaderType = 0x2000;          // 10.4 word 0 bit 13
constexpr uint32_t kMaxGpfifoEntries = 32768;
// 10.2: the USERD words cleared before a channel starts.
constexpr uint32_t kUserdClear[] = {0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c};

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

// Polls `offset` until `bit` reads clear; DeviceLost as soon as the register reads all ones.
S wait_clear(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t offset, uint32_t bit, uint64_t timeout_us) {
  bool lost = false;
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, kNvKeplerPollIntervalUs, [&] {
    const uint32_t value = bar0.read32(offset);
    lost = value == kAllOnes;
    return lost || (value & bit) == 0;
  });
  if (lost) [[unlikely]] return S::DeviceLost;
  return done ? S::Ok : S::Timeout;
}

mf::NvMemFifoContextEngine memfifo_engine(NvKeplerContextEngine engine) {
  switch (engine) {
    case NvKeplerContextEngine::Gr: return mf::NvMemFifoContextEngine::Gr;
    case NvKeplerContextEngine::Mspdec: return mf::NvMemFifoContextEngine::Mspdec;
    case NvKeplerContextEngine::Msppp: return mf::NvMemFifoContextEngine::Msppp;
    case NvKeplerContextEngine::Msvld: return mf::NvMemFifoContextEngine::Msvld;
    case NvKeplerContextEngine::Msenc: return mf::NvMemFifoContextEngine::Msenc;
  }
  return mf::NvMemFifoContextEngine::Gr;
}

}  // namespace

// ---- Registers of 10.4 and 10.5 ----

NvKeplerStatus nvk_runlist_write(driver::IRegisterSpace& bar0, uint32_t runlist, uint64_t address, A aperture, uint32_t count) {
  if (runlist >= kNvKeplerRunlists || (address & 0xfff) != 0 || address >= k40Bits || count > 0xffff) [[unlikely]] return S::BadArgument;
  uint32_t target = 0;
  if (aperture == A::SystemNonCoherent) target = 3;
  else if (aperture != A::Vram) [[unlikely]] return S::BadArgument;
  bar0.write32(kNvKeplerRunlistBase, (target << 28) | static_cast<uint32_t>(address >> 12));
  bar0.write32(kNvKeplerRunlistSubmit, (runlist << 20) | count);
  return S::Ok;
}

NvKeplerStatus nvk_runlist_wait(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t runlist) {
  if (runlist >= kNvKeplerRunlists) [[unlikely]] return S::BadArgument;
  return wait_clear(bar0, time, kNvKeplerRunlistPending + runlist * 8, kNvKeplerPendingBit, kNvKeplerLongWaitUs);
}

NvKeplerStatus nvk_runlist_submit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t runlist, uint64_t address, A aperture,
                                  uint32_t count) {
  const S written = nvk_runlist_write(bar0, runlist, address, aperture, count);
  if (written != S::Ok) [[unlikely]] return written;
  return nvk_runlist_wait(bar0, time, runlist);
}

NvKeplerStatus nvk_preempt(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, uint32_t id, bool tsg) {
  if (chip.channels == 0 || id >= chip.channels || (tsg && !chip.tsg)) [[unlikely]] return S::BadArgument;
  bar0.write32(kNvKeplerPreempt, tsg ? (kNvKeplerPreemptTsg | id) : id);
  return wait_clear(bar0, time, kNvKeplerPreempt, kNvKeplerPendingBit, kNvKeplerLongWaitUs);
}

NvKeplerStatus nvk_runlist_block(driver::IRegisterSpace& bar0, uint32_t runlist, bool blocked) {
  if (runlist >= kNvKeplerRunlists) [[unlikely]] return S::BadArgument;
  bar0.update32(kNvKeplerRunlistBlock, 1u << runlist, blocked ? (1u << runlist) : 0u);
  return S::Ok;
}

NvKeplerStatus nvk_runlist_clear_fault(driver::IRegisterSpace& bar0, uint32_t runlist) {
  if (runlist >= kNvKeplerRunlists) [[unlikely]] return S::BadArgument;
  bar0.write32(kNvKeplerRunlistFaultClear, 1u << runlist);
  return S::Ok;
}

Optional<uint32_t> nvk_tsg_header(uint32_t tsg, uint32_t channels, mf::NvMemFifoTimeslice t) {
  if (tsg > 0xfff || channels == 0 || channels > kNvKeplerMaxTsgChannels || t.timeout == 0 || t.scale > 0xf) [[unlikely]] return {};
  return (channels << 26) | (uint32_t{t.timeout} << 18) | (uint32_t{t.scale} << 14) | kTsgHeaderType | tsg;
}

// ---- FIFO ----

NvKeplerFifoManager::NvKeplerFifoManager(allocators::IAllocator& allocator, NvKeplerInstmem& instmem)
    : instmem_(instmem), channels_(allocator), tsgs_(allocator), cursors_(allocator) {}

Optional<uint32_t> NvKeplerFifoManager::engine_runlist(NvKeplerEngineKind kind) const {
  const NvKeplerEngine& e = state_.engines[kind];
  if (!ready_ || !e.present || !e.has_runlist || !has_runlist(e.runlist)) return {};
  return uint32_t{e.runlist};
}

uint64_t NvKeplerFifoManager::runlist_address(uint32_t runlist) const {
  if (!has_runlist(runlist)) return 0;
  return runlists_[runlist].buffer[runlists_[runlist].current & 1].address;
}

uint32_t NvKeplerFifoManager::tsg_channels(uint32_t id) const {
  if (id >= tsgs_.count() || !tsgs_[id].used) return 0;
  return tsgs_[id].members;
}

NvKeplerStatus NvKeplerFifoManager::start(const NvKeplerFifoConfig& config) {
  if (ready_ || !instmem_.ready()) [[unlikely]] return S::BadState;
  const NvKeplerChip& c = chip();
  const uint64_t userd_bytes = nvk_userd_bytes(c);
  const Optional<NvKeplerObject> userd = instmem_.allocate(userd_bytes, 0x1000);
  if (!userd.has_value()) [[unlikely]] return S::OutOfMemory;
  userd_ = userd.value();
  const Optional<uint64_t> bar1 = instmem_.bar1_map(userd_.address, userd_bytes, 0);
  if (!bar1.has_value()) [[unlikely]] {
    stop();
    return S::OutOfMemory;
  }
  userd_bar1_ = bar1.value();
  userd_mapped_ = true;
  const S init = nvk_fifo_init(instmem_.bar0(), c, userd_bar1_, &state_);
  if (init != S::Ok) [[unlikely]] {
    stop();
    return init;
  }

  runlist_entries_ = config.runlist_entries != 0 ? config.runlist_entries : c.channels * 2;
  if (runlist_entries_ > 0xffff || !channels_.reserve(c.channels) || (c.tsg && !tsgs_.reserve(c.channels)) ||
      (c.tsg && !cursors_.reserve(c.channels))) [[unlikely]] {
    stop();
    return runlist_entries_ > 0xffff ? S::BadArgument : S::OutOfMemory;
  }
  for (uint32_t i = 0; i < c.channels; ++i) {
    if (!channels_.push_back(ChannelSlot{}) || (c.tsg && (!tsgs_.push_back(TsgSlot{}) || !cursors_.push_back(TsgCursor{})))) [[unlikely]] {
      stop();
      return S::OutOfMemory;
    }
  }

  // 7.8 step 6: every runlist an engine uses, committed empty.
  for (const NvKeplerEngine& e : state_.engines.engine) {
    if (e.present && e.has_runlist && e.runlist < kNvKeplerRunlists) runlists_[e.runlist].used = true;
  }
  ready_ = true;   // commit() and stop() below work on the slots
  const uint64_t list_bytes = uint64_t{runlist_entries_} * kRunlistEntryBytes;
  for (uint32_t r = 0; r < kNvKeplerRunlists; ++r) {
    if (!runlists_[r].used) continue;
    for (NvKeplerObject& buffer : runlists_[r].buffer) {
      const Optional<NvKeplerObject> b = instmem_.allocate(list_bytes, 0x1000);
      if (!b.has_value()) [[unlikely]] {
        stop();
        return S::OutOfMemory;
      }
      buffer = b.value();
    }
    const S committed = commit(r);
    if (committed != S::Ok) [[unlikely]] {
      stop();
      return committed;
    }
  }
  return S::Ok;
}

void NvKeplerFifoManager::free_runlists() {
  for (Runlist& r : runlists_) {
    for (NvKeplerObject& buffer : r.buffer) {
      if (buffer.valid()) (void)instmem_.release(buffer);
      buffer = NvKeplerObject{};
    }
    r = Runlist{};
  }
}

void NvKeplerFifoManager::stop() {
  free_runlists();
  if (userd_mapped_) (void)instmem_.bar1_unmap(userd_bar1_);
  userd_mapped_ = false;
  if (userd_.valid()) (void)instmem_.release(userd_);
  userd_ = NvKeplerObject{};
  userd_bar1_ = 0;
  channels_.clear();
  tsgs_.clear();
  cursors_.clear();
  channels_.shrink_to_fit();
  tsgs_.shrink_to_fit();
  cursors_.shrink_to_fit();
  channels_in_use_ = 0;
  ready_ = false;
  suspended_ = false;
}

Optional<uint32_t> NvKeplerFifoManager::take_channel_id() {
  // The chip's channel mask (5.4: some ids are not usable on a part) is MemoryAndFifo's.
  const mf::NvMemFifoChip& m = instmem_.memfifo();
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    if (!channels_[id].used && m.channel_usable(id)) {
      channels_[id] = ChannelSlot{};
      channels_[id].used = true;
      ++channels_in_use_;
      return id;
    }
  }
  return {};
}

void NvKeplerFifoManager::give_channel_id(uint32_t id) {
  if (id >= channels_.count() || !channels_[id].used) [[unlikely]] return;
  channels_[id] = ChannelSlot{};
  --channels_in_use_;
}

NvKeplerStatus NvKeplerFifoManager::tsg_create(uint32_t runlist, mf::NvMemFifoTimeslice timeslice, uint32_t* id) {
  if (!ready_ || id == nullptr) [[unlikely]] return S::BadState;
  if (!chip().tsg) [[unlikely]] return S::Unsupported;
  if (!has_runlist(runlist) || !nvk_tsg_header(0, 1, timeslice).has_value()) [[unlikely]] return S::BadArgument;
  for (uint32_t t = 0; t < tsgs_.count(); ++t) {
    if (tsgs_[t].used) continue;
    tsgs_[t] = TsgSlot{};
    tsgs_[t].used = true;
    tsgs_[t].runlist = static_cast<uint8_t>(runlist);
    tsgs_[t].timeslice = timeslice;
    *id = t;
    return S::Ok;
  }
  return S::OutOfMemory;
}

NvKeplerStatus NvKeplerFifoManager::tsg_destroy(uint32_t id) {
  if (!ready_ || id >= tsgs_.count() || !tsgs_[id].used) [[unlikely]] return S::BadArgument;
  if (tsgs_[id].members != 0) [[unlikely]] return S::BadState;
  tsgs_[id] = TsgSlot{};
  return S::Ok;
}

NvKeplerStatus NvKeplerFifoManager::commit(uint32_t runlist, bool wait) {
  if (!ready_ || !has_runlist(runlist)) [[unlikely]] return S::BadArgument;
  Runlist& r = runlists_[runlist];
  const NvKeplerObject& buffer = r.buffer[r.current ^ 1];
  const bool tsg = chip().tsg;

  // Pass 1 (GK110+): the listed channels of each TSG, then where each TSG's header goes (TSGs in id order, each followed by its listed
  // channels). cursors_[t].next is the header's index, then the next free index after it.
  uint32_t count = 0;
  if (tsg) {
    for (TsgCursor& cursor : cursors_) cursor = TsgCursor{};
    for (const ChannelSlot& c : channels_) {
      if (c.used && c.listed && c.runlist == runlist && c.tsg != kNvKeplerNoTsg) ++cursors_[c.tsg].count;
    }
    for (TsgCursor& cursor : cursors_) {
      if (cursor.count == 0) continue;
      cursor.next = count;
      count += 1 + cursor.count;
    }
  }
  uint32_t plain = count;
  for (const ChannelSlot& c : channels_) plain += (c.used & c.listed & (c.runlist == runlist) & (c.tsg == kNvKeplerNoTsg)) ? 1u : 0u;
  if (plain > runlist_entries_ || uint64_t{plain} * kRunlistEntryBytes > buffer.view.size()) [[unlikely]] return S::OutOfMemory;

  // Pass 2: the entries (10.4: word 0 the id or the TSG header, word 1 zero).
  ByteView list = buffer.view;
  bool ok = true;
  if (tsg) {
    for (uint32_t t = 0; t < cursors_.count(); ++t) {
      TsgCursor& cursor = cursors_[t];
      if (cursor.count == 0) continue;
      const Optional<uint32_t> header = nvk_tsg_header(t, cursor.count, tsgs_[t].timeslice);
      if (!header.has_value()) [[unlikely]] return S::BadState;
      ok = ok && mf::nvmf_store32(list, uint64_t{cursor.next} * 8, header.value()) && mf::nvmf_store32(list, uint64_t{cursor.next} * 8 + 4, 0);
      cursor.next += 1;                      // now the first channel's index
    }
  }
  uint32_t next_plain = count;
  for (uint32_t id = 0; id < channels_.count(); ++id) {
    const ChannelSlot& c = channels_[id];
    if (!c.used || !c.listed || c.runlist != runlist) continue;
    uint32_t at = 0;
    if (c.tsg != kNvKeplerNoTsg) at = cursors_[c.tsg].next++;
    else at = next_plain++;
    ok = ok && mf::nvmf_store32(list, uint64_t{at} * 8, id) && mf::nvmf_store32(list, uint64_t{at} * 8 + 4, 0);
  }
  if (!ok) [[unlikely]] return S::BadState;

  // The CPU wrote the list through BAR2: flush the write path before the host reads it (section 6), then submit.
  const S flushed = instmem_.flush();
  if (flushed != S::Ok) [[unlikely]] return flushed;
  const S submitted = wait ? nvk_runlist_submit(instmem_.bar0(), instmem_.time(), runlist, buffer.address, A::Vram, plain)
                           : nvk_runlist_write(instmem_.bar0(), runlist, buffer.address, A::Vram, plain);
  if (submitted == S::BadArgument) [[unlikely]] return submitted;
  // Submitted (or timed out with the hardware perhaps reading it): the new buffer is the current one either way.
  r.current ^= 1;
  r.count = plain;
  return submitted;
}

// ---- Channel ----

uint64_t NvKeplerChannel::userd_address() const { return fifo_.userd().address + uint64_t{id_} * 0x200; }

NvKeplerStatus NvKeplerChannel::create(const NvKeplerChannelConfig& config) {
  if (live_ || have_id_ || !fifo_.ready() || fifo_.suspended() || !vm_.ready()) [[unlikely]] return S::BadState;
  const NvKeplerChip& chip = fifo_.chip();
  if (!fifo_.has_runlist(config.runlist) || config.gpfifo_entries < 2 || config.gpfifo_entries > kMaxGpfifoEntries ||
      !power_of_two(config.gpfifo_entries) || config.push_bytes == 0 || (config.push_bytes & 0xfff) != 0 ||
      config.push_bytes > 0x10000 * 64) [[unlikely]] {
    return S::BadArgument;
  }
  if (config.tsg != kNvKeplerNoTsg) {
    if (!chip.tsg || config.tsg >= fifo_.tsgs_.count()) [[unlikely]] return S::BadArgument;
    const NvKeplerFifoManager::TsgSlot& t = fifo_.tsgs_[config.tsg];
    if (!t.used || t.runlist != config.runlist || t.members >= kNvKeplerMaxTsgChannels) [[unlikely]] return S::BadArgument;
  }
  config_ = config;
  const Optional<uint32_t> id = fifo_.take_channel_id();
  if (!id.has_value()) return S::OutOfMemory;
  id_ = id.value();
  have_id_ = true;
  fifo_.channels_[id_].runlist = static_cast<uint8_t>(config.runlist);
  fifo_.channels_[id_].tsg = config.tsg;
  if (config.tsg != kNvKeplerNoTsg) ++fifo_.tsgs_[config.tsg].members;

  const S built = build();
  if (built != S::Ok) [[unlikely]] {
    (void)destroy();
    return built;
  }
  live_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerChannel::build() {
  NvKeplerInstmem& im = fifo_.instmem();
  const mf::NvMemFifoChip& m = im.memfifo();
  // Step 1: the instance block, the ring and the push buffer, the last two mapped in the channel's VM.
  const Optional<NvKeplerObject> instance = im.allocate(0x1000, 0x1000);
  const Optional<NvKeplerObject> ring = im.allocate(uint64_t{config_.gpfifo_entries} * 8 < 0x1000 ? 0x1000 : uint64_t{config_.gpfifo_entries} * 8, 0x1000);
  const Optional<NvKeplerObject> push = im.allocate(config_.push_bytes, 0x1000);
  if (instance.has_value()) instance_ = instance.value();
  if (ring.has_value()) gpfifo_ = ring.value();
  if (push.has_value()) push_ = push.value();
  if (!instance.has_value() || !ring.has_value() || !push.has_value()) [[unlikely]] return S::OutOfMemory;
  NvKeplerMapRequest map;
  map.aperture = A::Vram;
  map.page_shift = 12;
  map.physical = gpfifo_.address;
  map.bytes = gpfifo_.bytes;
  const S ring_mapped = vm_.map(map, &gpfifo_map_);
  if (ring_mapped != S::Ok) [[unlikely]] return ring_mapped;
  map.physical = push_.address;
  map.bytes = push_.bytes;
  const S push_mapped = vm_.map(map, &push_map_);
  if (push_mapped != S::Ok) [[unlikely]] return push_mapped;

  // USERD: this channel's slot of the array, through BAR1, cleared (10.2).
  const Optional<mf::NvMemFifoUserdLocation> where = mf::nvmf_userd_location(m, id_, fifo_.userd_bar1());
  if (!where.has_value()) [[unlikely]] return S::BadArgument;
  const Optional<ByteView> userd = im.bar1_view(where.value().offset, where.value().bytes);
  if (!userd.has_value()) [[unlikely]] return S::Unsupported;
  userd_ = NvKeplerViewRegisters(userd.value());
  for (uint32_t offset : kUserdClear) userd_.write32(offset, 0);

  // RAMFC (10.2), the VM (9.4).
  mf::NvMemFifoRamfc ramfc;
  ramfc.gpfifo.address = gpfifo_map_.va;
  ramfc.gpfifo.entries = config_.gpfifo_entries;
  ramfc.userd = userd_address();
  ramfc.userd_aperture = A::Vram;
  ramfc.channel = id_;
  ramfc.privileged = config_.privileged;
  if (!mf::nvmf_ramfc(m, instance_.view, ramfc)) [[unlikely]] return S::BadArgument;
  const S joined = vm_.join(instance_.view);
  if (joined != S::Ok) [[unlikely]] return joined;
  const S flushed = im.flush();
  if (flushed != S::Ok) [[unlikely]] return flushed;

  ArrayView<uint32_t> words;
  if (!gpfifo_.view.try_cast<uint32_t>(&words)) [[unlikely]] return S::BadState;
  mf::NvMemFifoGpfifoRing& gp = ring_.emplace(m, words, config_.gpfifo_entries);
  if (!gp.init()) [[unlikely]] return S::BadArgument;
  push_put_ = 0;

  // Steps 3-5: runlist field, bind, enable (MemoryAndFifo's GK104 channel control).
  mf::NvMemFifoChannelRef ref;
  ref.id = id_;
  ref.instance = instance_.address;
  ref.aperture = A::Vram;
  ref.runlist = config_.runlist;
  const S bound = nvk_status_from_wait(mf::nvmf_channel_bind(m, im.bar0(), ref));
  if (bound != S::Ok) [[unlikely]] return bound;
  bound_ = true;
  fifo_.channels_[id_].instance = instance_.address;
  const S enabled = nvk_status_from_wait(mf::nvmf_channel_enable(m, im.bar0(), ref));
  if (enabled != S::Ok) [[unlikely]] return enabled;

  // Step 6: on the runlist.
  fifo_.channels_[id_].listed = true;
  listed_ = true;
  return fifo_.commit(config_.runlist);
}

NvKeplerStatus NvKeplerChannel::destroy() {
  if (!have_id_) return S::Ok;
  // Between suspend and resume the device is off and the channel unbound: it is destroyed after resume (or with the FIFO at stop()).
  if (fifo_.suspended()) [[unlikely]] return S::BadState;
  NvKeplerInstmem& im = fifo_.instmem();
  const mf::NvMemFifoChip& m = im.memfifo();
  mf::NvMemFifoChannelRef ref;
  ref.id = id_;
  ref.instance = instance_.address;
  ref.runlist = config_.runlist;
  if (bound_) {
    // Disable, then preempt the channel (or its TSG) off the engine.
    const S disabled = nvk_status_from_wait(mf::nvmf_channel_disable(m, im.bar0(), ref));
    if (disabled != S::Ok) [[unlikely]] return disabled;
    const bool in_tsg = config_.tsg != kNvKeplerNoTsg;
    const S preempted = nvk_preempt(im.bar0(), im.time(), fifo_.chip(), in_tsg ? config_.tsg : id_, in_tsg);
    if (preempted != S::Ok) [[unlikely]] return preempted;
  }
  if (listed_) {
    fifo_.channels_[id_].listed = false;
    const S committed = fifo_.commit(config_.runlist);
    if (committed != S::Ok) [[unlikely]] {
      fifo_.channels_[id_].listed = !fifo_.channels_[id_].faulted;   // the hardware may still schedule it from the old list
      return committed;
    }
    listed_ = false;
  }
  if (bound_) {
    const S unbound = nvk_status_from_wait(mf::nvmf_channel_unbind(m, im.bar0(), ref));
    if (unbound != S::Ok) [[unlikely]] return unbound;
    bound_ = false;
  }
  release_memory();
  if (config_.tsg != kNvKeplerNoTsg && config_.tsg < fifo_.tsgs_.count() && fifo_.tsgs_[config_.tsg].members != 0) {
    --fifo_.tsgs_[config_.tsg].members;
  }
  fifo_.give_channel_id(id_);
  have_id_ = false;
  live_ = false;
  return S::Ok;
}

void NvKeplerChannel::release_memory() {
  NvKeplerInstmem& im = fifo_.instmem();
  if (gpfifo_map_.valid()) (void)vm_.unmap(&gpfifo_map_);
  if (push_map_.valid()) (void)vm_.unmap(&push_map_);
  if (instance_.valid()) (void)im.release(instance_);
  if (gpfifo_.valid()) (void)im.release(gpfifo_);
  if (push_.valid()) (void)im.release(push_);
  instance_ = gpfifo_ = push_ = NvKeplerObject{};
  ring_.reset();
  userd_ = NvKeplerViewRegisters();
  push_put_ = 0;
}

NvKeplerStatus NvKeplerChannel::bind_context(NvKeplerContextEngine engine, uint64_t va) {
  if (!live_ || fifo_.suspended()) [[unlikely]] return S::BadState;
  if ((va & 0xfff) != 0 || va >= k40Bits) [[unlikely]] return S::BadArgument;
  const mf::NvMemFifoChip& m = fifo_.instmem().memfifo();
  const mf::NvMemFifoContextEngine e = memfifo_engine(engine);
  const S written = nvk_status_from_wait(va == 0 ? mf::nvmf_engine_context_unbind(m, instance_.view, e, 0)
                                                 : mf::nvmf_engine_context_bind(m, instance_.view, e, 0, va));
  if (written != S::Ok) [[unlikely]] return written;
  return fifo_.instmem().flush();
}

bool NvKeplerChannel::idle() {
  if (!live_ || !ring_.has_value()) return true;
  (void)ring_.value().update_get(userd_);
  return ring_.value().get() == ring_.value().current();
}

NvKeplerStatus NvKeplerChannel::wait_drained() {
  const bool drained = driver::IRegisterSpace::poll(fifo_.instmem().time(), kNvKeplerWaitUs, kNvKeplerPollIntervalUs, [&] { return idle(); });
  return drained ? S::Ok : S::Timeout;
}

NvKeplerStatus NvKeplerChannel::submit(ArrayView<const uint32_t> words) {
  if (!live_ || !ring_.has_value() || fifo_.faulted(id_) || fifo_.suspended()) [[unlikely]] return S::BadState;
  const uint64_t bytes = words.size() * 4;
  if (words.empty() || bytes > push_.bytes || bytes > mf::kNvmfMaxSegmentBytes) [[unlikely]] return S::BadArgument;
  NvKeplerInstmem& im = fifo_.instmem();
  if (bytes > push_.bytes - push_put_) {
    // The push buffer is used from the start again once the host has fetched everything in it.
    const S drained = wait_drained();
    if (drained != S::Ok) [[unlikely]] return drained;
    push_put_ = 0;
  }
  mf::NvMemFifoGpfifoRing& gp = ring_.value();
  const S room = nvk_status_from_wait(gp.reserve(userd_, im.time(), 1));
  if (room != S::Ok) [[unlikely]] return room;
  ByteView segment;
  if (!push_.view.try_subview(push_put_, bytes, &segment) || !segment.copy_from(words_as_bytes(words))) [[unlikely]] return S::BadState;
  mf::NvMemFifoGpEntry entry;
  entry.address = push_map_.va + push_put_;
  entry.length_words = static_cast<uint32_t>(words.size());
  entry.privileged = config_.privileged;
  if (gp.push(entry) != mf::NvMemFifoGpError::None) [[unlikely]] return S::BadArgument;
  push_put_ += bytes;
  // The segment and the entry went through BAR2: flush the write path before GP_PUT tells the host to fetch them (section 6).
  const S flushed = im.flush();
  if (flushed != S::Ok) [[unlikely]] return flushed;
  return nvk_status_from_wait(gp.kick(userd_, nullptr, Optional<uint32_t>()));
}

}  // namespace hardware::nv_kepler
