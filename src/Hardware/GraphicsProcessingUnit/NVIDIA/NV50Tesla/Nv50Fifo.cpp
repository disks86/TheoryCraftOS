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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Gr.hpp"
#include "Utility/Move.hpp"

namespace hardware::nv_nv50 {

namespace mf = nv_memfifo;
using S = Nv50FifoStatus;
using FE = Nv50FifoEngine;

namespace {

constexpr uint64_t kPauseTimeoutUs = 2'000'000;
constexpr uint64_t kPollUs = 10;
constexpr uint32_t kChannelEnable = 0x80000000u;
constexpr uint32_t kSemaDmaValid = 0x80000000u;
constexpr uint32_t kDmaObjectBytes = 24;
constexpr uint32_t kObjectBytes = 16;
// USERD words a new channel starts with cleared (10.3 step 5, 10.4): PUT, GET, REF, PUT_HIGH, the subroutine and MGET words, GET_HIGH,
// IB_GET and IB_PUT.
constexpr uint32_t kUserdClear[] = {0x40, 0x44, 0x48, 0x4c, 0x50, 0x54, 0x58, 0x5c, 0x60, 0x88, 0x8c};
constexpr uint32_t kUserdIbPut = 0x8c;
constexpr uint8_t kEngineCount = static_cast<uint8_t>(FE::Count);

S from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return S::Ok;
    case mf::NvMemFifoWait::Timeout: return S::Timeout;
    case mf::NvMemFifoWait::NoDevice: return S::NoDevice;
    default: return S::BadArgument;
  }
}

// The engines of 1.1 that are FIFO engines, for the class and presence look-ups.
constexpr Nv50Engine kFifoUnits[] = {Nv50Engine::Pgraph, Nv50Engine::Pmpeg, Nv50Engine::Pvp,    Nv50Engine::Pbsp, Nv50Engine::Pcrypt,
                                     Nv50Engine::Msvld,  Nv50Engine::Mspdec, Nv50Engine::Msppp, Nv50Engine::Sec,  Nv50Engine::Ce0};

}  // namespace

const char* nv50_fifo_status_name(Nv50FifoStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::BadArgument: return "bad argument";
    case S::NotReady: return "PFIFO not started";
    case S::NoChannel: return "no free channel id";
    case S::OutOfMemory: return "out of memory";
    case S::Exists: return "handle exists";
    case S::Full: return "RAMHT full";
    case S::InUse: return "in use";
    case S::Timeout: return "timed out";
    case S::NoDevice: return "device does not answer";
  }
  return "unknown";
}

Nv50FifoEngine nv50_fifo_engine(Nv50Engine engine) {
  switch (engine) {
    case Nv50Engine::Pgraph: return FE::Graph;
    case Nv50Engine::Pmpeg:
    case Nv50Engine::Msppp: return FE::Mpeg;
    case Nv50Engine::Ce0: return FE::Ce0;
    case Nv50Engine::Pvp:
    case Nv50Engine::Mspdec: return FE::Vp;
    case Nv50Engine::Pcrypt:
    case Nv50Engine::Sec: return FE::Crypt;
    case Nv50Engine::Pbsp:
    case Nv50Engine::Msvld: return FE::Bsp;
    default: return FE::Count;
  }
}

Optional<uint32_t> nv50_tlb_client(Nv50FifoEngine engine) {
  switch (engine) {
    case FE::Graph: return mf::kNvmfNv50TlbGr;
    case FE::Vp: return mf::kNvmfNv50TlbVp;
    case FE::Mpeg: return mf::kNvmfNv50TlbMpeg;
    case FE::Bsp: return mf::kNvmfNv50TlbBsp;
    case FE::Crypt: return mf::kNvmfNv50TlbCipher;
    case FE::Ce0: return mf::kNvmfNv50TlbCe;
    default: return {};
  }
}

Optional<Nv50ClassInfo> nv50_class_info(const Nv50Chip& chip, Nv50EngineSet engines, uint16_t cls) {
  if (cls == 0 || chip.row == nullptr) [[unlikely]] return {};
  Nv50ClassInfo info;
  if (cls == kNv50SoftwareClass) return info;   // engine 0, no instance, no hardware unit
  const bool graph = cls == chip.class_null || cls == chip.class_2d || cls == chip.class_m2mf || cls == chip.compute_class ||
                     (chip.compute_class_gt214 != 0 && cls == chip.compute_class_gt214) || cls == chip.row->class_3d;
  if (graph) {
    if (!nv50_has(engines, Nv50Engine::Pgraph)) [[unlikely]] return {};
    info.engine = FE::Graph;
    info.unit = Nv50Engine::Pgraph;
    info.instance = true;
    return info;
  }
  for (Nv50Engine unit : kFifoUnits) {
    if (unit == Nv50Engine::Pgraph || chip.class_of(unit) != cls) continue;
    if (!nv50_has(engines, unit)) [[unlikely]] return {};
    info.engine = nv50_fifo_engine(unit);
    info.unit = unit;
    // 10.7: PMPEG and PCIPHER objects carry the graphics instance format; the falcon and xtensa engines take none.
    info.instance = unit == Nv50Engine::Pmpeg || unit == Nv50Engine::Pcrypt;
    return info;
  }
  return {};
}

Nv50Fifo::Nv50Fifo(allocators::IAllocator& allocator, const Nv50Chip& chip, Nv50EngineSet engines, const mf::NvMemFifoChip& memfifo,
                   driver::IRegisterSpace& bar0, driver::ITimeSource& time, Nv50Instmem& instmem)
    : allocator_(allocator), chip_(chip), engines_(engines), memfifo_(memfifo), bar0_(bar0), time_(time), instmem_(instmem) {}

Nv50Fifo::Channel* Nv50Fifo::channel(uint32_t id) { return id < kNv50Channels ? channels_[id].get() : nullptr; }
const Nv50Fifo::Channel* Nv50Fifo::channel(uint32_t id) const { return id < kNv50Channels ? channels_[id].get() : nullptr; }
bool Nv50Fifo::channel_open(uint32_t id) const { return channel(id) != nullptr; }
bool Nv50Fifo::channel_running(uint32_t id) const {
  const Channel* c = channel(id);
  return c != nullptr && c->running;
}
uint32_t Nv50Fifo::open_channels() const {
  uint32_t n = 0;
  for (const UniquePointer<Channel>& c : channels_) n += c.get() != nullptr;
  return n;
}
Nv50Object Nv50Fifo::instance_block(uint32_t id) const {
  const Channel* c = channel(id);
  return c ? c->block : Nv50Object{};
}
mf::NvMemFifoAddressSpace* Nv50Fifo::vm(uint32_t id) {
  Channel* c = channel(id);
  return c ? c->vm.get() : nullptr;
}
bool Nv50Fifo::has_context(uint32_t id, Nv50FifoEngine engine) const {
  const Channel* c = channel(id);
  return c != nullptr && static_cast<uint8_t>(engine) < kEngineCount && c->contexts[static_cast<uint8_t>(engine)].valid();
}
const Nv50VblankSemaphore* Nv50Fifo::vblank_semaphore(uint32_t id) const {
  const Channel* c = channel(id);
  return c ? &c->vblank : nullptr;
}

// ---- PFIFO (10.2, 10.5) ----

Nv50FifoStatus Nv50Fifo::start() {
  if (ready_) [[unlikely]] return S::InUse;
  if (!instmem_.ready() || chip_.chipset != memfifo_.chipset) [[unlikely]] return S::NotReady;
  for (Nv50Object& buffer : runlist_buffers_) {
    const Optional<Nv50Object> made = instmem_.allocate(0x1000, 0x1000);
    if (!made.has_value()) [[unlikely]] {
      stop();
      return S::OutOfMemory;
    }
    buffer = made.value();
  }
  mf::NvMemFifoRunlist::Buffer first{runlist_buffers_[0].view, runlist_buffers_[0].address, mf::NvMemFifoAperture::Vram};
  mf::NvMemFifoRunlist::Buffer second{runlist_buffers_[1].view, runlist_buffers_[1].address, mf::NvMemFifoAperture::Vram};
  runlist_ = UniquePointer<mf::NvMemFifoRunlist>::make(allocator_, memfifo_, first, second);
  if (!runlist_) [[unlikely]] {
    stop();
    return S::OutOfMemory;
  }
  // The empty runlist of 10.2 step 6 goes out of the second buffer: the double-buffered runlist starts with that one as "submitted", so
  // its first commit writes the other (10.5 step 1: never rewrite the buffer the hardware reads).
  const S status = from_wait(mf::nvmf_nv50_fifo_init(memfifo_, bar0_, time_, runlist_buffers_[1].address));
  if (status != S::Ok) [[unlikely]] {
    stop();
    return status;
  }
  ready_ = true;
  return S::Ok;
}

void Nv50Fifo::stop() {
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    if (channels_[id]) (void)close_channel(id);
  }
  runlist_.reset();
  for (Nv50Object& buffer : runlist_buffers_) {
    if (buffer.valid()) (void)instmem_.release(buffer);
    buffer = Nv50Object{};
  }
  ready_ = false;
}

Nv50FifoStatus Nv50Fifo::suspend() {
  if (!ready_ || suspended_) [[unlikely]] return S::NotReady;
  S result = S::Ok;
  bool any_running = false;
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    const Channel* c = channels_[id].get();
    if (c == nullptr || !c->running) continue;
    any_running = true;
    bar0_.write32(kFifoChannelTable + 4 * id, c->table_value);   // stop (bit 31 cleared)
  }
  // Off the runlist (the running flags stay: they say what resume starts again).
  if (any_running) {
    const S committed = from_wait(runlist_->commit(bar0_, time_, ArrayView<const mf::NvMemFifoRunlistItem>()));
    if (committed != S::Ok) [[unlikely]] result = committed;
  }
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    Channel* c = channels_[id].get();
    if (c == nullptr) continue;
    for (uint8_t e = 1; e < kEngineCount; ++e) {
      if (!c->contexts[e].valid()) continue;
      const Optional<uint32_t> slot = mf::nvmf_nv50_engine_slot(memfifo_, e);
      ByteView record;
      if (!slot.has_value() || !c->block.view.try_subview(slot.value(), kDmaObjectBytes, &record)) [[unlikely]] continue;
      uint8_t words[kDmaObjectBytes];
      (void)ByteView(words, sizeof(words)).copy_from(record);
      const bool kicked = mf::nvmf_nv50_engine_unbind(memfifo_, bar0_, time_, e, c->block.address, record);
      (void)record.copy_from(ConstByteView(words, sizeof(words)));
      if (!kicked && result == S::Ok) [[unlikely]] result = S::Timeout;
    }
    if (c->running) bar0_.write32(kFifoChannelTable + 4 * id, 0);   // unbind
  }
  const S flushed = from_wait(instmem_.flush());
  if (flushed != S::Ok && result == S::Ok) [[unlikely]] result = flushed;
  suspended_ = true;
  return result;
}

Nv50FifoStatus Nv50Fifo::resume_channels() {
  if (!ready_ || !suspended_) [[unlikely]] return S::NotReady;
  // A runlist state that starts again from the second buffer (10.5 step 1), as at start.
  mf::NvMemFifoRunlist::Buffer first{runlist_buffers_[0].view, runlist_buffers_[0].address, mf::NvMemFifoAperture::Vram};
  mf::NvMemFifoRunlist::Buffer second{runlist_buffers_[1].view, runlist_buffers_[1].address, mf::NvMemFifoAperture::Vram};
  UniquePointer<mf::NvMemFifoRunlist> runlist = UniquePointer<mf::NvMemFifoRunlist>::make(allocator_, memfifo_, first, second);
  if (!runlist) [[unlikely]] return S::OutOfMemory;
  runlist_ = util::move(runlist);
  const S init = from_wait(mf::nvmf_nv50_fifo_init(memfifo_, bar0_, time_, runlist_buffers_[1].address));
  if (init != S::Ok) [[unlikely]] return init;
  suspended_ = false;
  bool any_running = false;
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    const Channel* c = channels_[id].get();
    if (c == nullptr || !c->running) continue;
    any_running = true;
    bar0_.write32(kFifoChannelTable + 4 * id, c->table_value);
    bar0_.write32(kFifoChannelTable + 4 * id, c->table_value | kChannelEnable);
  }
  return any_running ? commit_runlist() : S::Ok;
}

Nv50FifoStatus Nv50Fifo::commit_runlist() {
  uint32_t count = 0;
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    const Channel* c = channels_[id].get();
    if (c == nullptr || !c->running) continue;
    runlist_items_[count] = mf::NvMemFifoRunlistItem{};
    runlist_items_[count].id = id;
    ++count;
  }
  return from_wait(runlist_->commit(bar0_, time_, ArrayView<const mf::NvMemFifoRunlistItem>(runlist_items_, count)));
}

// ---- Channels (10.3) ----

Nv50FifoStatus Nv50Fifo::open_channel(uint32_t* id_out) {
  if (!ready_) [[unlikely]] return S::NotReady;
  uint32_t id = 0;
  for (uint32_t candidate = memfifo_.first_channel; candidate <= memfifo_.last_channel && candidate < kNv50Channels; ++candidate) {
    if (!channels_[candidate]) {
      id = candidate;
      break;
    }
  }
  if (id == 0) return S::NoChannel;   // id 0 is never usable (10.1), so 0 means none was free

  UniquePointer<Channel> made = UniquePointer<Channel>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return S::OutOfMemory;
  channels_[id] = util::move(made);
  Channel& c = *channels_[id];
  // From here a failure frees what was built through free_channel().
  auto fail = [&](S status) {
    free_channel(id);
    return status;
  };

  // Step 1: the instance block and the sub-objects at their fixed places.
  const Optional<Nv50Object> block = instmem_.allocate(memfifo_.instance_block_bytes, 0x1000);
  if (!block.has_value()) [[unlikely]] return fail(S::OutOfMemory);
  c.block = block.value();
  if (!mf::nvmf_nv50_channel_layout(memfifo_, &c.layout)) [[unlikely]] return fail(S::BadArgument);
  const uint64_t ramfc = c.block.address + c.layout.ramfc;
  if (chip_.g84_or_later) {
    if ((ramfc >> 32) != 0) [[unlikely]] return fail(S::BadArgument);   // the table entry holds RAMFC >> 8 in bits 23:0
    c.table_value = static_cast<uint32_t>(ramfc >> 8);
  } else {
    c.table_value = static_cast<uint32_t>(ramfc >> 12);
  }

  // The channel VM: its page directory is the copy at the fixed offset of the block (9.2).
  c.vm = UniquePointer<mf::NvMemFifoAddressSpace>::make(allocator_, allocator_, instmem_);
  if (!c.vm) [[unlikely]] return fail(S::OutOfMemory);
  mf::NvMemFifoSpaceConfig space;
  space.start = 0;
  space.bytes = kNv50ChannelVmBytes;
  space.stolen_base = instmem_.config().stolen_base;
  if (!c.vm->initialize(memfifo_, space)) [[unlikely]] return fail(S::OutOfMemory);
  // The block is fresh and large enough (the layout says so), so a refused join is the list of joined blocks failing to grow.
  if (!c.vm->join(c.block.view)) [[unlikely]] return fail(S::OutOfMemory);
  c.vm_joined = true;

  // RAMHT (4096 entries) and the object area after it.
  if (!c.ramht.initialize(memfifo_, c.block.view.subview(c.layout.ramht, c.layout.ramht_bytes))) [[unlikely]] return fail(S::BadArgument);
  const uint32_t area_start = c.layout.ramht + c.layout.ramht_bytes;
  if (area_start >= memfifo_.instance_block_bytes || !c.area.reset(area_start, memfifo_.instance_block_bytes - area_start)) [[unlikely]]
    return fail(S::BadArgument);

  // Step 2: the pushbuffer DMA object, a VM-target object over the whole space.
  const Optional<uint64_t> pushbuf = c.area.allocate(32, 16);
  if (!pushbuf.has_value()) [[unlikely]] return fail(S::OutOfMemory);
  c.pushbuf = static_cast<uint32_t>(pushbuf.value());
  mf::NvMemFifoDmaObject object = mf::nvmf_dma_object_defaults(memfifo_, mf::NvMemFifoDmaTarget::Vm, 0, kNv50ChannelVmBytes - 1);
  object.cls = mf::kNvmfDmaFromMemory;
  if (!mf::nvmf_nv50_dma_object(memfifo_, object, c.block.view.subview(c.pushbuf, kDmaObjectBytes))) [[unlikely]] return fail(S::BadArgument);
  const S flushed = from_wait(instmem_.flush());
  if (flushed != S::Ok) [[unlikely]] return fail(flushed);
  *id_out = id;
  return S::Ok;
}

Nv50FifoStatus Nv50Fifo::start_channel(uint32_t id, uint64_t ib_va, uint32_t ib_entries) {
  Channel* c = channel(id);
  if (!ready_ || c == nullptr || c->faulted) [[unlikely]] return S::BadArgument;
  if (c->running) [[unlikely]] return S::InUse;
  // Step 3: RAMFC.
  mf::NvMemFifoNv50Ramfc ramfc;
  ramfc.instance = c->block.address;
  ramfc.gpfifo.address = ib_va;
  ramfc.gpfifo.entries = ib_entries;
  ramfc.pushbuf_object = c->pushbuf;
  ramfc.ramht_entries = c->ramht.entries();
  if (!mf::nvmf_nv50_ramfc(memfifo_, c->block.view, ramfc)) [[unlikely]] return S::BadArgument;
  const S flushed = from_wait(instmem_.flush());
  if (flushed != S::Ok) [[unlikely]] return flushed;
  // Step 5 before step 4: USERD reads PUT = GET = 0 before the channel can be scheduled (status file: order decision).
  for (uint32_t word : kUserdClear) bar0_.write32(userd(id) + word, 0);
  // Step 4: bind, then start, then the runlist.
  bar0_.write32(kFifoChannelTable + 4 * id, c->table_value);
  bar0_.write32(kFifoChannelTable + 4 * id, c->table_value | kChannelEnable);
  c->running = true;
  const S committed = commit_runlist();
  if (committed == S::Ok || committed == S::Timeout) return committed;   // a timed-out update may still be read: the channel stays
  c->running = false;
  bar0_.write32(kFifoChannelTable + 4 * id, c->table_value);
  bar0_.write32(kFifoChannelTable + 4 * id, 0);
  return committed;
}

Nv50FifoStatus Nv50Fifo::kick(uint32_t id, uint32_t ib_put) {
  const Channel* c = channel(id);
  if (c == nullptr || !c->running) [[unlikely]] return S::BadArgument;
  bar0_.write32(userd(id) + kUserdIbPut, ib_put);
  return S::Ok;
}

Nv50FifoStatus Nv50Fifo::fault_channel(uint32_t id) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  if (c->faulted) return S::Ok;
  c->faulted = true;
  c->vblank.armed_head = -1;
  S result = S::Ok;
  const bool was_running = c->running;
  if (was_running) {
    // 15.5: stop the channel (bit 31 cleared), then take it off the runlist.
    bar0_.write32(kFifoChannelTable + 4 * id, c->table_value);
    c->running = false;
    const S committed = commit_runlist();
    if (committed != S::Ok) [[unlikely]] result = committed;
  }
  for (uint8_t e = 1; e < kEngineCount; ++e) {
    if (!c->contexts[e].valid()) continue;
    const S detached = detach_context(id, static_cast<FE>(e));
    if (detached != S::Ok && result == S::Ok) [[unlikely]] result = detached;
  }
  if (was_running) bar0_.write32(kFifoChannelTable + 4 * id, 0);
  return result;
}

bool Nv50Fifo::channel_faulted(uint32_t id) const {
  const Channel* c = channel(id);
  return c != nullptr && c->faulted;
}

Optional<uint32_t> Nv50Fifo::channel_of_instance(uint64_t instance) const {
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    const Channel* c = channels_[id].get();
    if (c != nullptr && c->block.address == instance) return id;
  }
  return {};
}

Nv50Object Nv50Fifo::context_image(uint32_t id, Nv50FifoEngine engine) const {
  const Channel* c = channel(id);
  const uint8_t e = static_cast<uint8_t>(engine);
  if (c == nullptr || e >= kEngineCount) [[unlikely]] return Nv50Object{};
  return c->contexts[e];
}

Nv50FifoStatus Nv50Fifo::close_channel(uint32_t id) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  S result = S::Ok;
  const bool was_running = c->running;
  if (was_running) {
    c->running = false;
    const S committed = commit_runlist();
    if (committed != S::Ok) [[unlikely]] result = committed;
  }
  for (uint8_t e = 1; e < kEngineCount; ++e) {
    if (!c->contexts[e].valid()) continue;
    const S detached = detach_context(id, static_cast<FE>(e));
    if (detached != S::Ok && result == S::Ok) [[unlikely]] result = detached;
  }
  if (was_running) {
    // Stop (bit 31 cleared), then unbind.
    bar0_.write32(kFifoChannelTable + 4 * id, c->table_value);
    bar0_.write32(kFifoChannelTable + 4 * id, 0);
  }
  free_channel(id);
  return result;
}

void Nv50Fifo::free_channel(uint32_t id) {
  Channel* c = channel(id);
  if (c == nullptr) return;
  for (Nv50Object& image : c->contexts) {
    if (image.valid()) (void)instmem_.release(image);
    image = Nv50Object{};
  }
  if (c->vm) {
    if (c->vm_joined) (void)c->vm->part(c->block.view);
    c->vm->shutdown();
  }
  if (c->block.valid()) (void)instmem_.release(c->block);
  channels_[id].reset();
}

// ---- The channel VM (9.2, 9.3) ----

Nv50FifoStatus Nv50Fifo::flush_vm(const Channel& c) {
  S result = S::Ok;
  for (uint8_t e = 1; e < kEngineCount; ++e) {
    if (!c.contexts[e].valid()) continue;
    S status = S::Ok;
    if (static_cast<FE>(e) == FE::Graph) {
      const Nv50GrStatus gr = nv50_gr_tlb_flush(chip_, memfifo_, bar0_, time_);
      status = gr == Nv50GrStatus::Ok ? S::Ok : (gr == Nv50GrStatus::Timeout ? S::Timeout : S::BadArgument);
    } else {
      const Optional<uint32_t> client = nv50_tlb_client(static_cast<FE>(e));
      if (client.has_value()) status = from_wait(mf::nvmf_nv50_tlb_flush(memfifo_, bar0_, time_, client.value()));
    }
    if (status != S::Ok && result == S::Ok) [[unlikely]] result = status;
  }
  return result;
}

Nv50FifoStatus Nv50Fifo::vm_map(uint32_t id, const mf::NvMemFifoMapRequest& request) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  const mf::NvMemFifoMapResult mapped = c->vm->map(request);
  if (mapped == mf::NvMemFifoMapResult::OutOfMemory) [[unlikely]] return S::OutOfMemory;
  if (mapped == mf::NvMemFifoMapResult::AlreadyMapped) [[unlikely]] return S::InUse;
  if (mapped != mf::NvMemFifoMapResult::Done) [[unlikely]] return S::BadArgument;
  return flush_vm(*c);
}

Nv50FifoStatus Nv50Fifo::vm_unmap(uint32_t id, uint64_t va, uint64_t bytes) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  if (c->vm->unmap(va, bytes) != mf::NvMemFifoMapResult::Done) [[unlikely]] return S::BadArgument;
  return flush_vm(*c);
}

// ---- Engine contexts (10.8) ----

Nv50FifoStatus Nv50Fifo::attach_context(uint32_t id, Nv50FifoEngine engine, uint64_t bytes, Nv50Object* image) {
  Channel* c = channel(id);
  const uint8_t e = static_cast<uint8_t>(engine);
  if (c == nullptr || c->faulted || engine == FE::Software || e >= kEngineCount || bytes == 0) [[unlikely]] return S::BadArgument;
  bool present = false;
  for (Nv50Engine unit : kFifoUnits) present |= nv50_fifo_engine(unit) == engine && nv50_has(engines_, unit);
  const Optional<uint32_t> slot = mf::nvmf_nv50_engine_slot(memfifo_, e);
  if (!present || !slot.has_value()) [[unlikely]] return S::BadArgument;
  if (c->contexts[e].valid()) [[unlikely]] return S::InUse;
  const Optional<Nv50Object> made = instmem_.allocate(bytes, 0x1000);
  if (!made.has_value()) [[unlikely]] return S::OutOfMemory;
  if (!mf::nvmf_nv50_engine_bind(c->block.view.subview(slot.value(), kDmaObjectBytes), made.value().address, bytes)) [[unlikely]] {
    (void)instmem_.release(made.value());
    return S::BadArgument;
  }
  c->contexts[e] = made.value();
  *image = made.value();
  return from_wait(instmem_.flush());
}

Nv50FifoStatus Nv50Fifo::detach_context(uint32_t id, Nv50FifoEngine engine) {
  Channel* c = channel(id);
  const uint8_t e = static_cast<uint8_t>(engine);
  if (c == nullptr || e >= kEngineCount || !c->contexts[e].valid()) [[unlikely]] return S::BadArgument;
  const Optional<uint32_t> slot = mf::nvmf_nv50_engine_slot(memfifo_, e);
  if (!slot.has_value()) [[unlikely]] return S::BadArgument;
  // Steps 1-4: kick, poll, restore, clear the six words. A timed-out kick still clears and frees (reported, not fatal).
  const bool kicked =
      mf::nvmf_nv50_engine_unbind(memfifo_, bar0_, time_, e, c->block.address, c->block.view.subview(slot.value(), kDmaObjectBytes));
  (void)instmem_.release(c->contexts[e]);
  c->contexts[e] = Nv50Object{};
  const S flushed = from_wait(instmem_.flush());
  if (!kicked) [[unlikely]] return S::Timeout;
  return flushed;
}

// ---- Objects (10.6, 10.7) ----

Nv50Fifo::Object* Nv50Fifo::find_object(Channel& c, uint32_t handle) {
  for (Object& o : c.objects) {
    if (o.handle == handle) return &o;
  }
  return nullptr;
}

Optional<uint32_t> Nv50Fifo::dma_object(uint32_t id, uint32_t handle) const {
  const Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return {};
  for (const Object& o : c->objects) {
    if (o.handle != handle) continue;
    const bool dma = o.cls == mf::kNvmfDmaFromMemory || o.cls == mf::kNvmfDmaToMemory || o.cls == mf::kNvmfDmaInMemory;
    if (!dma || o.software || o.offset == 0 || (o.offset >> 4) > 0xffff) [[unlikely]] return {};
    return static_cast<uint32_t>(o.offset >> 4);
  }
  return {};
}

Nv50FifoStatus Nv50Fifo::insert(Channel& c, uint32_t id, uint32_t handle, uint32_t engine, Optional<uint32_t> instance, const Object& object) {
  if (!c.objects.reserve(c.objects.count() + 1)) [[unlikely]] return S::OutOfMemory;
  const S paused = pause();
  if (paused != S::Ok) [[unlikely]] {
    resume();
    return paused;
  }
  const mf::NvMemFifoRamhtStatus inserted = c.ramht.insert(id, handle, engine, instance);
  const S flushed = from_wait(instmem_.flush());
  resume();
  switch (inserted) {
    case mf::NvMemFifoRamhtStatus::Ok: break;
    case mf::NvMemFifoRamhtStatus::Exists: return S::Exists;
    case mf::NvMemFifoRamhtStatus::Full: return S::Full;
    default: return S::BadArgument;
  }
  if (!c.objects.push_back(object)) [[unlikely]] return S::OutOfMemory;   // cannot fail: reserved above
  return flushed;
}

Nv50FifoStatus Nv50Fifo::create_object(uint32_t id, uint32_t handle, uint16_t cls) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  const Optional<Nv50ClassInfo> info = nv50_class_info(chip_, engines_, cls);
  if (!info.has_value()) [[unlikely]] return S::BadArgument;
  if (find_object(*c, handle) != nullptr) [[unlikely]] return S::Exists;
  Object object;
  object.handle = handle;
  object.cls = cls;
  object.software = cls == kNv50SoftwareClass;
  Optional<uint32_t> instance;
  if (info.value().instance) {
    // The 16-byte object instance: word 0 = class, words 1-3 = 0.
    const Optional<uint64_t> at = c->area.allocate(kObjectBytes, 16);
    if (!at.has_value()) [[unlikely]] return S::OutOfMemory;
    if (!mf::nvmf_store32(c->block.view, at.value(), cls)) [[unlikely]] {
      (void)c->area.release(at.value());
      return S::BadArgument;
    }
    object.offset = at.value();
    instance = static_cast<uint32_t>(at.value());
  }
  const S status = insert(*c, id, handle, static_cast<uint32_t>(info.value().engine), instance, object);
  if (status != S::Ok && object.offset != 0 && find_object(*c, handle) == nullptr) [[unlikely]] (void)c->area.release(object.offset);
  return status;
}

Nv50FifoStatus Nv50Fifo::create_dma_object(uint32_t id, uint32_t handle, const mf::NvMemFifoDmaObject& dma) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  if (find_object(*c, handle) != nullptr) [[unlikely]] return S::Exists;
  const Optional<uint64_t> at = c->area.allocate(32, 16);
  if (!at.has_value()) [[unlikely]] return S::OutOfMemory;
  if (!mf::nvmf_nv50_dma_object(memfifo_, dma, c->block.view.subview(at.value(), kDmaObjectBytes))) [[unlikely]] {
    (void)c->area.release(at.value());
    return S::BadArgument;
  }
  Object object;
  object.handle = handle;
  object.cls = static_cast<uint16_t>(dma.cls);
  object.offset = at.value();
  const S status = insert(*c, id, handle, static_cast<uint32_t>(FE::Software), static_cast<uint32_t>(at.value()), object);
  if (status != S::Ok && find_object(*c, handle) == nullptr) [[unlikely]] (void)c->area.release(at.value());
  return status;
}

Nv50FifoStatus Nv50Fifo::destroy_object(uint32_t id, uint32_t handle) {
  Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return S::BadArgument;
  uint64_t index = 0;
  for (; index < c->objects.count(); ++index) {
    if (c->objects[index].handle == handle) break;
  }
  if (index == c->objects.count()) [[unlikely]] return S::BadArgument;
  const Object object = c->objects[index];
  const S paused = pause();
  if (paused != S::Ok) [[unlikely]] {
    resume();
    return paused;
  }
  const bool removed = c->ramht.remove(id, handle);
  const S flushed = from_wait(instmem_.flush());
  resume();
  if (!removed) [[unlikely]] return S::BadArgument;
  if (object.offset != 0) (void)c->area.release(object.offset);
  (void)c->objects.remove_at(index);
  if (object.software) {
    bool another = false;
    for (const Object& o : c->objects) another |= o.software;
    if (!another) {
      c->software_subchannels = 0;
      c->vblank = Nv50VblankSemaphore{};
    }
  }
  return flushed;
}

Optional<uint32_t> Nv50Fifo::lookup(uint32_t id, uint32_t handle) const {
  const Channel* c = channel(id);
  if (c == nullptr) [[unlikely]] return {};
  return c->ramht.lookup(id, handle);
}

// ---- Pause (10.10) ----

Nv50FifoStatus Nv50Fifo::pause() {
  bar0_.write32(kFifoCaches, 0);
  bar0_.write32(kFifoPull0, bar0_.read32(kFifoPull0) & ~kFifoPull0Enable);
  uint32_t pull0 = 0;
  const bool idle = driver::IRegisterSpace::poll(time_, kPauseTimeoutUs, kPollUs, [&] {
    pull0 = bar0_.read32(kFifoPull0);
    return pull0 == 0xffffffffu || (pull0 & kFifoPull0HashBusy) == 0;
  });
  if (pull0 == 0xffffffffu) [[unlikely]] return S::NoDevice;
  if (!idle) [[unlikely]] return S::Timeout;
  if ((pull0 & kFifoPull0HashFailed) != 0) bar0_.write32(kFifoIntr, 1);
  bar0_.write32(kFifoHash, 0);
  return S::Ok;
}

void Nv50Fifo::resume() {
  bar0_.write32(kFifoPull0, bar0_.read32(kFifoPull0) | kFifoPull0Enable);
  bar0_.write32(kFifoCaches, 1);
}

// ---- The software class (10.7) ----

bool Nv50Fifo::bind_object(uint32_t channel_id, uint32_t subchannel, uint32_t handle) {
  Channel* c = channel(channel_id);
  if (c == nullptr || subchannel > 7) [[unlikely]] return false;
  const Object* object = find_object(*c, handle);
  if (object == nullptr || !object->software) return false;
  c->software_subchannels = static_cast<uint8_t>(c->software_subchannels | (1u << subchannel));
  return true;
}

bool Nv50Fifo::method(uint32_t channel_id, uint32_t subchannel, uint32_t method, uint32_t data) {
  Channel* c = channel(channel_id);
  if (c == nullptr || subchannel > 7 || (c->software_subchannels & (1u << subchannel)) == 0) [[unlikely]] return false;
  switch (method) {
    case 0x018c: {
      // An object-handle argument (14.2): the DMA object's instance offset, as the RAMHT lookup gives it.
      const Object* object = find_object(*c, data);
      if (object == nullptr || object->software || object->offset == 0) [[unlikely]] return false;
      const Optional<uint32_t> context = c->ramht.lookup(channel_id, data);
      if (!context.has_value() || (context.value() >> 20) != static_cast<uint32_t>(FE::Software)) [[unlikely]] return false;
      c->vblank.ctxdma = static_cast<uint32_t>(object->offset >> 4);
      c->vblank.has_ctxdma = true;
      return true;
    }
    case 0x0400: c->vblank.offset = data; return true;
    case 0x0404: c->vblank.value = data; return true;
    case 0x0408:
      if (!c->vblank.has_ctxdma || data > 1) [[unlikely]] return false;   // the NV50 display has two heads
      c->vblank.armed_head = static_cast<int32_t>(data);
      return true;
    default: return false;
  }
}

uint32_t Nv50Fifo::vblank_release(uint32_t head) {
  uint32_t released = 0;
  for (uint32_t id = 0; id < kNv50Channels; ++id) {
    Channel* c = channels_[id].get();
    if (c == nullptr || c->vblank.armed_head < 0 || static_cast<uint32_t>(c->vblank.armed_head) != head) continue;
    bar0_.write32(kSemaInstance, static_cast<uint32_t>(c->block.address >> 12));
    bar0_.write32(kSemaDma, kSemaDmaValid | c->vblank.ctxdma);
    (void)instmem_.flush();   // a flush that times out still lets the release through: the semaphore write is what waiters need
    bar0_.write32(chip_.g84_or_later ? kSemaOffsetG84 : kSemaOffsetG80, c->vblank.offset);
    bar0_.write32(chip_.g84_or_later ? kSemaValueG84 : kSemaValueG80, c->vblank.value);
    c->vblank.armed_head = -1;
    ++released;
  }
  return released;
}

}  // namespace hardware::nv_nv50
