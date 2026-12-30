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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFence.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
using S = NvTuringFifoStatus;
using W = mf::NvMemFifoWait;
using A = mf::NvMemFifoAperture;

namespace {

constexpr uint64_t kBit40 = uint64_t{1} << 40;
constexpr uint32_t kMaxTsgChannels = 128;      // 10.6 TSG_LENGTH 1 to 128
constexpr uint32_t kMaxRecoverChannels = 64;
constexpr uint32_t kRamfcSubdevice = 0x094;    // 10.2 word 37
constexpr uint32_t kSubdeviceBase = 0x30000000u;   // STATUS active | CHANNEL_DMA enable
// 10.3: the words nouveau zeroes before a channel is first used.
constexpr uint32_t kUserdClear[] = {0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c};
constexpr uint32_t kUserdBytes = 0x200;

S from_wait(W wait) {
  switch (wait) {
    case W::Ok: return S::Ok;
    case W::Timeout: return S::Timeout;
    case W::BadArgument: return S::BadArgument;
    case W::Unsupported: return S::Unsupported;
    case W::NoDevice: return S::Dead;
  }
  return S::Failed;
}

constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// 10.6: "a runlist in VRAM must be flushed to memory (write then read back through the BAR) before it is submitted". The view is the
// CPU's mapping of the buffer through a BAR; a volatile load of the last byte written cannot be merged away or moved before the stores
// (the write barrier orders them), so the read-back reaches the BAR after every entry. The view is non-empty and in bounds (checked).
void read_back(ByteView view, uint64_t bytes) {
  if (bytes == 0 || bytes > view.size()) return;
  mf::nvmf_write_barrier();
  const volatile uint8_t* last = static_cast<const volatile uint8_t*>(view.data() + (bytes - 1));
  (void)*last;
}

}  // namespace

const char* nv_turing_fifo_status_name(NvTuringFifoStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Unsupported: return "not on this chip";
    case S::BadArgument: return "bad argument";
    case S::Timeout: return "timeout";
    case S::Dead: return "device does not answer";
    case S::NoRoom: return "no room";
    case S::Killed: return "channel killed";
    case S::Failed: return "failed";
  }
  return "?";
}

// ---- 10.7 ----

Optional<uint32_t> nv_turing_doorbell_token(const NvTuringChip& chip, uint32_t id, uint32_t channel) {
  // Channel IDs are 12 bits (CHID [11:0], 10.2); the doorbell ID is DOORBELL_CONFIG's 16-bit field; on GB20x it must stay below bit 30.
  if (channel > 0xfff || id > 0xffff) [[unlikely]] return {};
  const uint32_t token = (id << 16) | channel;
  switch (chip.family) {
    case NvTuringFamily::Tu10x:
    case NvTuringFamily::Tu11x:
    case NvTuringFamily::Ga100:
    case NvTuringFamily::Ga10x:
    case NvTuringFamily::Ad10x:
    case NvTuringFamily::Gh100: return token;
    case NvTuringFamily::Gb20x:
      if (id > 0x3fff) [[unlikely]] return {};
      return 0x40000000u | token;
    case NvTuringFamily::Gb10x: return {};   // 10.7 gives no form; GSP-RM returns the token (19)
  }
  return {};
}

// ---- 10.5 ----

Optional<NvTuringRoute> nv_turing_subchannel_route(bool graphics_runlist, uint32_t subchannel, uint32_t method) {
  if (subchannel >= 8 || method >= 0x4000 || (method & 3) != 0) [[unlikely]] return {};
  if (subchannel >= 5) return NvTuringRoute::Software;   // every method, SET_OBJECT included
  if (method < 0x100) return NvTuringRoute::Host;
  if (!graphics_runlist) return NvTuringRoute::Engine;
  return subchannel == 4 ? NvTuringRoute::GrCopy : NvTuringRoute::FrontEnd;
}

bool nv_turing_bind_subchannels(const NvTuringChip& chip, mf::NvMemFifoPushWriter& push, NvTuringChannelKind kind) {
  NvTuringPushGroup group(push);
  bool ok = true;
  switch (kind) {
    case NvTuringChannelKind::Graphics:
      if (chip.classes.compute == 0 || (chip.graphics && chip.classes.threed == 0)) [[unlikely]] return false;
      if (chip.graphics) ok = push.set_object(kNvTuringSubchannel3d, chip.classes.threed);
      ok = ok && push.set_object(kNvTuringSubchannelCompute, chip.classes.compute);
      break;
    case NvTuringChannelKind::Copy:
      return true;   // the runlist fixes the engine; NVK sends no SET_OBJECT for copy (10.5)
    case NvTuringChannelKind::Video:
      if (chip.classes.nvdec == 0) [[unlikely]] return false;
      // 13.2: SET_OBJECT {class, ENGINE SW}; on a video runlist the subchannel is not decoded.
      ok = push.set_object(kNvTuringSubchannelVideo, mthd::host::set_object::kNvclass.place(chip.classes.nvdec) |
                                                       mthd::host::set_object::kEngine.place(mthd::host::set_object::engine::kSw));
      break;
  }
  return group.finish(ok);
}

// ---- NvTuringFifo ----

NvTuringRunlistInfo* NvTuringFifo::find_or_add(uint32_t id, uint32_t block) {
  for (uint32_t i = 0; i < count_; ++i) {
    NvTuringRunlistInfo& r = runlists_[i];
    if (block != 0 ? r.block == block : r.id == id) return &r;
  }
  if (count_ >= kNvTuringMaxRunlists) [[unlikely]] return nullptr;
  NvTuringRunlistInfo& r = runlists_[count_];
  r = NvTuringRunlistInfo{};
  r.id = block != 0 ? count_ : id;
  r.block = block;
  ++count_;
  return &r;
}

NvTuringFifoStatus NvTuringFifo::add_engine(const mf::NvMemFifoEngine& engine, NvTuringRunlistInfo* runlist) {
  if (!engine.has_engine_id) [[unlikely]] return S::BadArgument;
  if (runlist->engine_count >= kNvTuringMaxRunlistEngines) [[unlikely]] return S::BadArgument;
  const uint8_t i = runlist->engine_count++;
  runlist->engines[i] = engine.engine_id;
  runlist->engine_resets[i] = engine.has_reset ? engine.reset : 0xffffffffu;
  runlist->engine_ids[i] = nv_turing_engine_id(chip_, engine);
  runlist->graphics |= runlist->engine_ids[i].kind == NvTuringEngineKind::Graphics;
  return S::Ok;
}

NvTuringFifoStatus NvTuringFifo::init(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  ready_ = false;
  count_ = 0;
  pbdma_mask_ = 0;
  chip_ = chip;
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  const Optional<mf::NvMemFifoChip> mchip = nv_turing_memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  mchip_ = mchip.value();

  if (chip.turing()) {
    mf::NvMemFifoPbdmas pbdmas;
    mf::NvMemFifoTopology topology;
    // PBDMAs, the doorbell enable of 16 (0xb65000 bit 31), PBDMA interrupts, the device information table, the PBDMA-to-runlist map.
    if (const S s = from_wait(mf::nvmf_gk104_fifo_init(mchip_, bar0, 0, &pbdmas, &topology)); s != S::Ok) [[unlikely]] return s;
    const uint32_t channels = bar0.read32(kNvTuringPfifoCfg1);
    if (channels == 0xffffffffu || channels == 0 || channels > 0x1000) [[unlikely]] return S::Dead;
    pbdma_mask_ = pbdmas.mask;
    for (uint32_t i = 0; i < topology.count; ++i) {
      const mf::NvMemFifoEngine& engine = topology.engines[i];
      if (!engine.has_runlist) continue;
      NvTuringRunlistInfo* runlist = find_or_add(engine.runlist, 0);
      if (runlist == nullptr) [[unlikely]] return S::BadArgument;
      if (const S s = add_engine(engine, runlist); s != S::Ok) [[unlikely]] return s;
    }
    for (uint32_t r = 0; r < count_; ++r) {
      NvTuringRunlistInfo& runlist = runlists_[r];
      runlist.doorbell_id = static_cast<uint16_t>(runlist.id);
      runlist.channels = channels;
      for (uint32_t p = 0; p < mf::kNvmfMaxPbdmas; ++p) {
        const bool serves = (pbdmas.mask >> p & 1u) != 0 && (pbdmas.runlists[p] >> runlist.id & 1u) != 0;
        runlist.pbdma_mask |= uint32_t{serves} << p;
      }
    }
  } else {
    mf::NvMemFifoTopology topology;
    if (!mf::nvmf_ptop_read(mchip_, bar0, &topology)) [[unlikely]] return S::Dead;
    for (uint32_t i = 0; i < topology.count; ++i) {
      const mf::NvMemFifoEngine& engine = topology.engines[i];
      if (engine.runlist_block == 0) continue;
      NvTuringRunlistInfo* runlist = find_or_add(0, engine.runlist_block);
      if (runlist == nullptr) [[unlikely]] return S::BadArgument;
      if (const S s = add_engine(engine, runlist); s != S::Ok) [[unlikely]] return s;
    }
    for (uint32_t r = 0; r < count_; ++r) {
      NvTuringRunlistInfo& runlist = runlists_[r];
      mf::NvMemFifoRunlistBlock block;
      // Empty runlist and preempt, VIRTUAL_CHANNEL_CFG(0) PENDING_ENABLE (the doorbell enable of 16), the interrupt trees (10.6).
      if (const S s = from_wait(mf::nvmf_ga100_runlist_init(mchip_, bar0, runlist.block, &block)); s != S::Ok) [[unlikely]] return s;
      runlist.doorbell_id = block.doorbell_id;
      runlist.channels = block.channels;
      runlist.channel_ram = block.channel_ram;
      runlist.vector[0] = block.vector[0];
      runlist.vector[1] = block.vector[1];
      runlist.pbdma[0] = block.pbdma[0];
      runlist.pbdma[1] = block.pbdma[1];
      for (const mf::NvMemFifoRunlistBlock::Pbdma& p : block.pbdma) {
        if (p.valid && p.id < 32) runlist.pbdma_mask |= 1u << p.id;
      }
      pbdma_mask_ |= runlist.pbdma_mask;
    }
  }
  ready_ = true;
  return S::Ok;
}

const NvTuringRunlistInfo* NvTuringFifo::runlist_of(NvTuringEngineKind kind, uint8_t instance) const {
  for (const NvTuringRunlistInfo& r : runlists()) {
    for (uint32_t i = 0; i < r.engine_count; ++i) {
      if (r.engine_ids[i].kind == kind && r.engine_ids[i].instance == instance) return &r;
    }
  }
  return nullptr;
}

// ---- NvTuringRunlist ----

NvTuringFifoStatus NvTuringRunlist::init(const NvTuringFifo& fifo, const NvTuringRunlistInfo& runlist, mf::NvMemFifoRunlist::Buffer first,
                                         mf::NvMemFifoRunlist::Buffer second, ArrayView<NvTuringRunlistMember> members,
                                         ArrayView<mf::NvMemFifoRunlistItem> scratch, INvTuringVramSync* sync) {
  ready_ = false;
  if (!fifo.ready()) [[unlikely]] return S::BadArgument;
  bool known = false;
  for (const NvTuringRunlistInfo& r : fifo.runlists()) known |= r.id == runlist.id && r.block == runlist.block;
  if (!known) [[unlikely]] return S::BadArgument;
  // 10.6: 4 KiB aligned, both the same size (the two halves of nouveau's double buffer).
  const bool aligned = ((first.address | second.address) & 0xfff) == 0;
  if (!aligned || first.view.size() != second.view.size() || first.view.size() < 16 || members.size() == 0 ||
      scratch.size() / 2 < members.size()) [[unlikely]] {
    return S::BadArgument;
  }
  chip_ = fifo.chip();
  mchip_ = fifo.memfifo_chip();
  info_ = runlist;
  buffers_[0] = first;
  buffers_[1] = second;
  members_ = members;
  scratch_ = scratch;
  sync_ = sync;
  for (NvTuringRunlistMember& m : members_) m = NvTuringRunlistMember{};
  current_ = 1;
  count_ = 0;
  ready_ = true;
  return S::Ok;
}

bool NvTuringRunlist::contains(uint32_t channel) const {
  for (const NvTuringRunlistMember& m : members_) {
    if (m.used && m.channel == channel) return true;
  }
  return false;
}

uint32_t NvTuringRunlist::size() const {
  uint32_t n = 0;
  for (const NvTuringRunlistMember& m : members_) n += m.used;
  return n;
}

NvTuringFifoStatus NvTuringRunlist::add(const NvTuringRunlistMember& member) {
  if (!ready()) [[unlikely]] return S::BadArgument;
  if (member.tsg > 0xfff || member.channel >= info_.channels || member.runqueue > 1) [[unlikely]] return S::BadArgument;
  uint32_t in_tsg = 0;
  NvTuringRunlistMember* free_slot = nullptr;
  for (NvTuringRunlistMember& m : members_) {
    if (!m.used) {
      if (free_slot == nullptr) free_slot = &m;
      continue;
    }
    if (m.channel == member.channel) [[unlikely]] return S::BadArgument;
    in_tsg += m.tsg == member.tsg;
  }
  if (in_tsg >= kMaxTsgChannels) [[unlikely]] return S::BadArgument;
  if (free_slot == nullptr) [[unlikely]] return S::NoRoom;
  *free_slot = member;
  free_slot->used = true;
  return S::Ok;
}

bool NvTuringRunlist::remove(uint32_t channel) {
  for (NvTuringRunlistMember& m : members_) {
    if (m.used && m.channel == channel) {
      m = NvTuringRunlistMember{};
      return true;
    }
  }
  return false;
}

NvTuringFifoStatus NvTuringRunlist::commit(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return S::BadArgument;
  // Each TSG once, where its first member stands, followed by every channel of it (10.6).
  uint32_t n = 0;
  const uint64_t members = members_.size();
  for (uint64_t i = 0; i < members; ++i) {
    const NvTuringRunlistMember& lead = members_[i];
    if (!lead.used) continue;
    bool seen = false;
    for (uint64_t j = 0; j < i && !seen; ++j) seen = members_[j].used && members_[j].tsg == lead.tsg;
    if (seen) continue;
    uint32_t channels = 0;
    for (uint64_t j = i; j < members; ++j) channels += members_[j].used && members_[j].tsg == lead.tsg;
    mf::NvMemFifoRunlistItem& tsg = scratch_[n++];
    tsg = mf::NvMemFifoRunlistItem{};
    tsg.tsg = true;
    tsg.id = lead.tsg;
    tsg.tsg_channels = channels;   // the timeslice stays nouveau's 128 << 3 (10.6)
    for (uint64_t j = i; j < members; ++j) {
      const NvTuringRunlistMember& m = members_[j];
      if (!m.used || m.tsg != lead.tsg) continue;
      mf::NvMemFifoRunlistItem& c = scratch_[n++];
      c = mf::NvMemFifoRunlistItem{};
      c.id = m.channel;
      c.runqueue = m.runqueue;
      c.instance = m.instance;
      c.userd = m.userd;
    }
  }
  // Written into the idle buffer, read back through the BAR, then submitted (10.6). The submitted buffer flips also when the update
  // timed out, since the hardware may be reading the new one.
  const uint32_t next = current_ ^ 1;
  const mf::NvMemFifoRunlist::Buffer& buffer = buffers_[next];
  const Optional<uint32_t> written = mf::nvmf_runlist_write(mchip_, ArrayView<const mf::NvMemFifoRunlistItem>(scratch_.data(), n), buffer.view);
  if (!written.has_value()) [[unlikely]] return n * uint64_t{mchip_.runlist_entry_bytes} > buffer.view.size() ? S::NoRoom : S::BadArgument;
  const uint64_t bytes = uint64_t{written.value()} * mchip_.runlist_entry_bytes;
  if (sync_ != nullptr) {
    // A VRAM shadow: the list reaches VRAM through PRAMIN (whose own read-back is the flush of 10.6). An empty list writes nothing.
    if (bytes != 0 && !sync_->vram_written(buffer.address, ConstByteView(buffer.view.data(), bytes))) [[unlikely]] return S::Dead;
  } else {
    read_back(buffer.view, bytes);
  }
  mf::NvMemFifoRunlistTarget target;
  target.aperture = buffer.aperture;
  target.address = buffer.address;
  target.runlist = info_.id;
  target.block = info_.block;
  const W wait = mf::nvmf_runlist_submit(mchip_, bar0, time, target, written.value());
  if (wait == W::Ok || wait == W::Timeout) {
    current_ = next;
    count_ = written.value();
  }
  return from_wait(wait);
}

// ---- NvTuringChannel ----

mf::NvMemFifoChannelRef NvTuringChannel::ref() const {
  mf::NvMemFifoChannelRef c;
  c.id = config_.id;
  c.instance = config_.instance_address;
  c.aperture = A::Vram;
  if (runlist_ != nullptr) {
    const NvTuringRunlistInfo& info = runlist_->info();
    c.runlist = info.id;
    c.block = info.block;
    c.channel_ram = info.channel_ram;
    c.block_channels = info.block != 0 ? info.channels : 0;
  }
  return c;
}

NvTuringFifoStatus NvTuringChannel::check(const NvTuringFifo& fifo, const NvTuringRunlist& runlist, const NvTuringChannelConfig& c) const {
  if (live_ || !fifo.ready() || !runlist.ready()) [[unlikely]] return S::BadArgument;
  bool known = false;
  for (const NvTuringRunlistInfo& r : fifo.runlists()) known |= r.id == runlist.info().id && r.block == runlist.info().block;
  if (!known || runlist.contains(c.id)) [[unlikely]] return S::BadArgument;
  if (c.id >= runlist.info().channels || c.tsg > 0xfff || c.runqueue > 1 || c.subdevice_mask > 0xfff || c.nonstall_vector > 0xfff)
      [[unlikely]] {
    return S::BadArgument;
  }
  if (c.instance.size() < 0x1000 || (c.instance_address & 0xfff) != 0 || c.instance_address >= kBit40) [[unlikely]] return S::BadArgument;
  if (c.userd == nullptr || c.userd->length() < kUserdBytes || (c.userd_address & 0x1ff) != 0 || c.userd_address >= kBit40) [[unlikely]] {
    return S::BadArgument;
  }
  if (!power_of_two(c.gpfifo_entries) || c.gpfifo_entries < 2 || c.gpfifo.size() / 2 < c.gpfifo_entries || (c.gpfifo_va & 7) != 0 ||
      c.gpfifo_va >= kBit40) [[unlikely]] {
    return S::BadArgument;
  }
  if (c.space == nullptr || !c.space->pdb().has_value()) [[unlikely]] return S::BadArgument;
  if ((c.ce_method_buffer & 0xfff) != 0 || c.ce_method_buffer >= kBit40 || (c.ce_method_buffer != 0 && c.kind == NvTuringChannelKind::Video))
      [[unlikely]] {
    return S::BadArgument;
  }
  if (c.fence == nullptr || (c.fence_va & 3) != 0 || (c.fence_offset & 3) != 0 || c.fence->length() < 4 ||
      c.fence_offset > c.fence->length() - 4) [[unlikely]] {
    return S::BadArgument;
  }
  return S::Ok;
}

void NvTuringChannel::ring_doorbell(driver::IRegisterSpace& bar0) {
  driver::RegisterWindow usermode(bar0, kNvTuringUsermodeBase, kNvTuringUsermodeBytes);
  usermode.write32(kNvTuringUsermodeDoorbell, token_.value());
}

NvTuringFifoStatus NvTuringChannel::create(NvTuringFifo& fifo, NvTuringRunlist& runlist, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                           const NvTuringChannelConfig& config) {
  if (const S s = check(fifo, runlist, config); s != S::Ok) [[unlikely]] return s;
  const Optional<uint32_t> token = nv_turing_doorbell_token(fifo.chip(), runlist.info().doorbell_id, config.id);
  if (!token.has_value() || bar0.length() < kNvTuringUsermodeBase + kNvTuringUsermodeBytes) [[unlikely]] return S::Unsupported;
  chip_ = fifo.chip();
  mchip_ = fifo.memfifo_chip();
  config_ = config;
  runlist_ = &runlist;
  token_ = token;
  bar0_ = &bar0;
  killed_ = false;

  // 1. USERD cleared (10.3); the fence slot starts at 0.
  for (const uint32_t offset : kUserdClear) config.userd->write32(offset, 0);
  config.fence->write32(config.fence_offset, 0);
  sequence_ = 0;

  // 2. RAMFC (10.2) and the page directory pointer (9.2), subcontext 0 only, the others INVALID (16).
  mf::NvMemFifoRamfc ramfc;
  ramfc.gpfifo.address = config.gpfifo_va;
  ramfc.gpfifo.entries = config.gpfifo_entries;
  ramfc.userd = config.userd_address;
  ramfc.userd_aperture = A::Vram;
  ramfc.channel = config.id;
  ramfc.privileged = config.privileged;
  ramfc.nonstall_vector = config.nonstall_vector;
  mf::NvMemFifoPdb pdb = config.space->pdb().value();
  pdb.big_page_64k = true;
  pdb.subcontext_mask = 1;
  bool filled = mf::nvmf_ramfc(mchip_, config.instance, ramfc) &&
                mf::nvmf_store32(config.instance, kRamfcSubdevice, kSubdeviceBase | config.subdevice_mask) &&
                mf::nvmf_bind_instance_pdb(mchip_, config.instance, pdb);
  // 9.2 0x220 and 10.2 0x0ac bit 17: the copy engine's method buffer.
  if (filled && config.ce_method_buffer != 0) {
    filled = mf::nvmf_engine_context_bind(mchip_, config.instance, mf::NvMemFifoContextEngine::Ce, 0, config.ce_method_buffer) == W::Ok;
  }
  ring_.emplace(mchip_, config.gpfifo, config.gpfifo_entries);
  filled = filled && ring_.value().init();
  if (!filled) [[unlikely]] {
    ring_.reset();
    return S::BadArgument;
  }
  mf::nvmf_write_barrier();
  // A shadowed instance block reaches VRAM before the GPU is told where it is.
  if (config.sync != nullptr && !config.sync->vram_written(config.instance_address, ConstByteView(config.instance.data(), 0x1000))) [[unlikely]] {
    ring_.reset();
    return S::Dead;
  }

  // 3. Bind.
  const mf::NvMemFifoChannelRef c = ref();
  if (const S s = from_wait(mf::nvmf_channel_bind(mchip_, bar0, c)); s != S::Ok) [[unlikely]] {
    ring_.reset();
    return s;
  }
  // 4. Onto the runlist with its TSG.
  NvTuringRunlistMember member;
  member.channel = config.id;
  member.tsg = config.tsg;
  member.instance = config.instance_address;
  member.userd = config.userd_address;
  member.runqueue = config.runqueue;
  S s = runlist.add(member);
  if (s == S::Ok) {
    s = runlist.commit(bar0, time);
    if (s != S::Ok) [[unlikely]] {
      (void)runlist.remove(config.id);
      (void)runlist.commit(bar0, time);
    }
  }
  if (s != S::Ok) [[unlikely]] {
    (void)mf::nvmf_channel_unbind(mchip_, bar0, c);
    ring_.reset();
    return s;
  }
  // 5. Enable, then the doorbell so the host notices a GP_PUT already written.
  if (s = from_wait(mf::nvmf_channel_enable(mchip_, bar0, c)); s != S::Ok) [[unlikely]] {
    (void)runlist.remove(config.id);
    (void)runlist.commit(bar0, time);
    (void)mf::nvmf_channel_unbind(mchip_, bar0, c);
    ring_.reset();
    return s;
  }
  ring_doorbell(bar0);
  live_ = true;
  return S::Ok;
}

NvTuringFifoStatus NvTuringChannel::destroy(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!live_ || runlist_ == nullptr) [[unlikely]] return S::BadArgument;
  const mf::NvMemFifoChannelRef c = ref();
  S first = S::Ok;
  auto note = [&first](S s) {
    if (first == S::Ok) first = s;
  };
  if (!killed_) {
    note(from_wait(mf::nvmf_channel_disable(mchip_, bar0, c)));
    note(from_wait(mf::nvmf_channel_preempt(mchip_, bar0, time, c, true, config_.tsg)));
    if (runlist_->remove(config_.id)) note(runlist_->commit(bar0, time));
  }
  note(from_wait(mf::nvmf_channel_unbind(mchip_, bar0, c)));
  live_ = false;
  ring_.reset();
  return first;
}

NvTuringFifoStatus NvTuringChannel::submit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint64_t va, uint32_t words, bool subroutine,
                                           bool no_prefetch) {
  if (killed_) [[unlikely]] return S::Killed;
  if (!live_ || words == 0) [[unlikely]] return S::BadArgument;
  mf::NvMemFifoGpfifoRing& ring = ring_.value();
  const W reserved = ring.reserve(*config_.userd, time, 1);
  if (reserved == W::Timeout) [[unlikely]] return S::NoRoom;
  if (reserved != W::Ok) [[unlikely]] return from_wait(reserved);
  mf::NvMemFifoGpEntry entry;
  entry.address = va;
  entry.length_words = words;
  entry.subroutine = subroutine;
  entry.sync = no_prefetch;
  if (ring.push(entry) != mf::NvMemFifoGpError::None) [[unlikely]] return S::BadArgument;
  // 16: GPPut, write barrier, USERD read back, then the doorbell (MemoryAndFifo's kick does it in this order).
  driver::RegisterWindow usermode(bar0, kNvTuringUsermodeBase, kNvTuringUsermodeBytes);
  return from_wait(ring.kick(*config_.userd, &usermode, token_));
}

NvTuringFifoStatus NvTuringChannel::submit_entries(driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                   ArrayView<const mf::NvMemFifoGpEntry> entries) {
  if (killed_) [[unlikely]] return S::Killed;
  if (!live_ || entries.empty() || entries.size() > config_.gpfifo_entries - 1) [[unlikely]] return S::BadArgument;
  for (const mf::NvMemFifoGpEntry& entry : entries) {
    uint32_t w0 = 0;
    uint32_t w1 = 0;
    if (mf::nvmf_encode_gp_entry(mchip_, entry, &w0, &w1) != mf::NvMemFifoGpError::None) [[unlikely]] return S::BadArgument;
  }
  mf::NvMemFifoGpfifoRing& ring = ring_.value();
  const W reserved = ring.reserve(*config_.userd, time, static_cast<uint32_t>(entries.size()));
  if (reserved == W::Timeout) [[unlikely]] return S::NoRoom;
  if (reserved != W::Ok) [[unlikely]] return from_wait(reserved);
  // Encoded above and reserved: none of the pushes can fail.
  for (const mf::NvMemFifoGpEntry& entry : entries) (void)ring.push(entry);
  driver::RegisterWindow usermode(bar0, kNvTuringUsermodeBase, kNvTuringUsermodeBytes);
  return from_wait(ring.kick(*config_.userd, &usermode, token_));
}

uint32_t NvTuringChannel::reclaim() {
  if (!ring_.has_value()) return 0;
  (void)ring_.value().update_get(*config_.userd);
  return ring_.value().free();
}

NvTuringFifoStatus NvTuringChannel::emit_fence(mf::NvMemFifoPushWriter& push, uint32_t* sequence) {
  if (killed_) [[unlikely]] return S::Killed;
  if (!live_) [[unlikely]] return S::BadArgument;
  const uint32_t next = sequence_ + 1;
  if (!nv_turing_fence_release(push, chip_.classes.channel, 0, config_.fence_va, next)) [[unlikely]] return S::NoRoom;
  sequence_ = next;
  *sequence = next;
  return S::Ok;
}

Optional<uint32_t> NvTuringChannel::fence_value() const {
  if (config_.fence == nullptr) [[unlikely]] return {};
  mf::NvMemFifoFenceReader reader = mf::NvMemFifoFenceReader::slot(*config_.fence, config_.fence_offset);
  reader.set_presence_check(bar0_);
  return reader.current();
}

NvTuringFifoStatus NvTuringChannel::wait_fence(driver::ITimeSource& time, uint32_t sequence, uint64_t timeout_us) const {
  if (killed_) [[unlikely]] return S::Killed;
  if (!live_) [[unlikely]] return S::BadArgument;
  mf::NvMemFifoFenceReader reader = mf::NvMemFifoFenceReader::slot(*config_.fence, config_.fence_offset);
  reader.set_presence_check(bar0_);
  return from_wait(reader.wait(time, sequence, timeout_us));
}

// ---- 10.9 ----

namespace {

class RecoveryHooks final : public mf::INvMemFifoRecoveryHooks {
 public:
  RecoveryHooks(NvTuringRunlist& runlist, driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<NvTuringChannel* const> channels)
      : runlist_(runlist), bar0_(bar0), time_(time), channels_(channels) {}

  // Step 6 of NVIDIA's sequence: the engine's reset through its PMC bit (reset ID of the device information table).
  bool reset_engine(uint32_t engine) override {
    const NvTuringRunlistInfo& info = runlist_.info();
    for (uint32_t i = 0; i < info.engine_count; ++i) {
      if (info.engines[i] != engine) continue;
      if (info.engine_resets[i] == 0xffffffffu) [[unlikely]] return false;
      return nv_turing_reset_engine(runlist_.chip(), bar0_, info.engine_resets[i]) == NvTuringBringUpStatus::Ok;
    }
    return false;
  }
  // Step 5 of nouveau's sequence: the runlist without the killed channels.
  W commit_runlist() override {
    for (NvTuringChannel* channel : channels_) (void)runlist_.remove(channel->id());
    switch (runlist_.commit(bar0_, time_)) {
      case S::Ok: return W::Ok;
      case S::Timeout: return W::Timeout;
      case S::Dead: return W::NoDevice;
      default: return W::BadArgument;
    }
  }

 private:
  NvTuringRunlist& runlist_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  ArrayView<NvTuringChannel* const> channels_;
};

}  // namespace

NvTuringFifoStatus nv_turing_recover(NvTuringRunlist& runlist, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                     ArrayView<NvTuringChannel* const> channels, NvTuringRecoveryReport* report) {
  *report = NvTuringRecoveryReport{};
  if (!runlist.ready() || channels.size() == 0 || channels.size() > kMaxRecoverChannels) [[unlikely]] return S::BadArgument;
  mf::NvMemFifoChannelRef refs[kMaxRecoverChannels];
  uint32_t tsgs[kMaxRecoverChannels];
  uint32_t tsg_count = 0;
  uint32_t n = 0;
  for (NvTuringChannel* channel : channels) {
    if (channel == nullptr || !channel->live() || channel->killed() || channel->runlist() != &runlist) [[unlikely]] return S::BadArgument;
    refs[n++] = channel->ref();
    bool seen = false;
    for (uint32_t i = 0; i < tsg_count; ++i) seen |= tsgs[i] == channel->tsg();
    if (!seen) tsgs[tsg_count++] = channel->tsg();
  }
  const NvTuringRunlistInfo& info = runlist.info();
  mf::NvMemFifoRecoveryTarget target;
  target.runlist = info.id;
  target.block = info.block;
  target.pbdma_mask = info.pbdma_mask;
  target.engines = ArrayView<const uint32_t>(info.engines, info.engine_count);
  RecoveryHooks hooks(runlist, bar0, time, channels);
  const W result = mf::nvmf_recover_runlist(runlist.memfifo_chip(), bar0, time, target, ArrayView<const mf::NvMemFifoChannelRef>(refs, n),
                                            ArrayView<const uint32_t>(tsgs, tsg_count), hooks, &report->steps);
  // Off the runlist and disabled (or the GPU is gone): the channels are dead for their owners either way (10.9 last step).
  if (result != W::BadArgument && result != W::Unsupported) {
    for (NvTuringChannel* channel : channels) channel->mark_killed();
    report->channels_killed = n;
  }
  return from_wait(result);
}

}  // namespace hardware::nv_turing
