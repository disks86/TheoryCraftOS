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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"

namespace hardware::nv_maxwell {

namespace {

using A = nv_memfifo::NvMemFifoAperture;
constexpr uint64_t k4K = 0x1000;
constexpr uint32_t kPushRingWords = kSubmitPushBytes / 4;
constexpr uint64_t kRingBytes = uint64_t{kSubmitGpfifoEntries} * 8 + kSubmitPushBytes;
// 11.6: SET_SELECT_MAXWELL_TEXTURE_HEADERS of the 3D (0x0f10) and compute (0x0218) classes, written TRUE on every class that has it.
constexpr uint32_t kSelectMaxwellTextureHeaders3d = 0x0f10, kSelectMaxwellTextureHeadersCompute = 0x0218;
constexpr uint32_t kHostMethodsEnd = 0x100;   // methods 0x0000..0x00ff are the channel class's (10.4)

constexpr uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

// The semaphore slots are written by the GPU: each read must go to memory. The slot is 16-byte aligned inside a page-aligned DMA buffer
// that lives as long as the object, so the cast to a 32-bit word is aligned and in bounds (the view was checked by the caller).
uint32_t load_device_word(ConstByteView view, uint64_t offset) {
  const uint32_t* word = reinterpret_cast<const uint32_t*>(view.data() + offset);
  return __atomic_load_n(word, __ATOMIC_ACQUIRE);
}

// Clears a slot before a new channel uses it (no engine writes it then: its last channel is off the hardware).
void store_device_word(ByteView view, uint64_t offset, uint32_t value) {
  uint32_t* word = reinterpret_cast<uint32_t*>(view.data() + offset);
  __atomic_store_n(word, value, __ATOMIC_RELEASE);
}

bool passed(uint32_t semaphore, uint64_t fence) { return static_cast<int32_t>(semaphore - static_cast<uint32_t>(fence)) >= 0; }

uint32_t bit_of(uint32_t id) { return id - 1; }

}  // namespace

const char* nvmaxwell_channel_error_name(NvMaxwellChannelErrorKind kind) {
  switch (kind) {
    case NvMaxwellChannelErrorKind::None: return "none";
    case NvMaxwellChannelErrorKind::MmuFault: return "MMU fault";
    case NvMaxwellChannelErrorKind::Pbdma: return "PBDMA error";
    case NvMaxwellChannelErrorKind::Graphics: return "PGRAPH error";
    case NvMaxwellChannelErrorKind::Hang: return "hang";
    case NvMaxwellChannelErrorKind::Lost: return "lost with the GPU's state";
  }
  return "unknown";
}

NvMaxwellSubmission::NvMaxwellSubmission(allocators::IAllocator& allocator)
    : allocator_(allocator), tables_(allocator), space_(allocator, tables_), channels_(allocator) {}

bool NvMaxwellSubmission::alive() const {
  return attached_ && !nvmaxwell_is_dead(attach_.bar0->read32(reg::kPmcBoot0));
}

NvMaxwellSubmission::Channel* NvMaxwellSubmission::find(uint32_t id) {
  ObjectCursor cursor;
  for (bool more = channels_.first(&cursor); more; more = channels_.next(&cursor)) {
    Channel* c = channels_.element(cursor);
    if (c->id == id) return c;
  }
  return nullptr;
}

NvMaxwellSubmission::Channel* NvMaxwellSubmission::find_instance(uint64_t instance) {
  ObjectCursor cursor;
  for (bool more = channels_.first(&cursor); more; more = channels_.next(&cursor)) {
    Channel* c = channels_.element(cursor);
    if (c->instance.bus() == instance) return c;
  }
  return nullptr;
}

uint32_t NvMaxwellSubmission::channel_count() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(channels_.count());
}

const NvMaxwellEngine* NvMaxwellSubmission::engine_for(NvMaxwellQueue queue, uint8_t copy) const {
  return queue == NvMaxwellQueue::Graphics ? fifo_.find(NvMaxwellEngineKind::Gr, 0) : fifo_.find(NvMaxwellEngineKind::Ce, copy);
}

uint32_t NvMaxwellSubmission::semaphore_value(const Channel& c) const {
  return load_device_word(semaphores_.view(), uint64_t{c.id} * kSubmitSemaphoreSlot);
}

ArrayView<uint32_t> NvMaxwellSubmission::push_words(Channel& c) {
  const ByteView bytes = c.ring.view().subview(uint64_t{kSubmitGpfifoEntries} * 8, kSubmitPushBytes);
  // The ring is a page-aligned DMA buffer of whole words: viewing its push part as words is aligned and in bounds.
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), kPushRingWords);
}

// ---- Memory in the shared space ----

NvMaxwellStatus NvMaxwellSubmission::map_buffer(driver::DmaBuffer& buffer, uint64_t bytes, bool privileged, uint64_t* va) {
  const uint64_t mapped = round_up(bytes, k4K);
  const uint64_t limit = uint64_t{1} << nvmaxwell_sysmem_bits(chip_);
  if (!buffer.allocate(allocator_, mapped, k4K, driver::DmaZone::Anywhere) || buffer.bus() > limit - buffer.size()) [[unlikely]] {
    buffer.release();
    return NvMaxwellStatus::OutOfMemory;
  }
  // An unmapped guard page after each buffer: a run past its end faults instead of reaching the next one.
  const Optional<uint64_t> at = vas_.allocate(mapped + k4K, k4K);
  if (!at.has_value()) [[unlikely]] {
    buffer.release();
    return NvMaxwellStatus::OutOfMemory;
  }
  NvMaxwellMapRequest map;
  map.va = at.value();
  map.bytes = mapped;
  map.aperture = A::SystemCoherent;
  map.physical = buffer.bus();
  map.page_shift = 12;
  map.kind = 0;
  map.attributes.privileged = privileged;
  const NvMaxwellStatus s = space_.map(map);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    (void)vas_.release(at.value());
    buffer.release();
    return s;
  }
  tables_.tables_written();
  *va = at.value();
  return NvMaxwellStatus::Ok;
}

void NvMaxwellSubmission::unmap_buffer(uint64_t va, uint64_t bytes) {
  if (va == 0) return;
  (void)space_.unmap(va, round_up(bytes, k4K));
  (void)vas_.release(va);
}

NvMaxwellStatus NvMaxwellSubmission::create_space() {
  tables_.set_limit_bits(nvmaxwell_sysmem_bits(chip_));
  NvMaxwellSpaceSetup setup;
  setup.start = 0;
  setup.bytes = kSubmitSpaceBytes;
  setup.mode = attach_.big_page;
  setup.big_page_bytes = attach_.big_page_bytes;
  NvMaxwellStatus s = space_.initialize(chip_, setup);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (!vas_.reset(kSubmitFirstVa, kSubmitSpaceBytes - kSubmitFirstVa)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  // One 16-byte slot per channel ID (0 unused): the fences' semaphores, mapped into every channel's (the one) space.
  return map_buffer(semaphores_, uint64_t{kSubmitMaxChannels + 1} * kSubmitSemaphoreSlot, false, &semaphore_va_);
}

NvMaxwellStatus NvMaxwellSubmission::create_globals() {
  NvMaxwellStatus s = nvmaxwell_gr_buffer_sizes(chip_, *attach_.topology, &global_sizes_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // 11.2: privileged mappings, aligned as the patch writes need (0x100, 0x100, 0x1000: every VA here is 4 KiB aligned).
  if (s = map_buffer(page_pool_, global_sizes_.page_pool, true, &globals_.page_pool); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = map_buffer(bundle_, global_sizes_.bundle, true, &globals_.bundle); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = map_buffer(attrib_, global_sizes_.attrib, true, &globals_.attrib); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  globals_ready_ = true;
  return NvMaxwellStatus::Ok;
}

// ---- attach / detach ----

NvMaxwellStatus NvMaxwellSubmission::attach(const NvMaxwellSubmissionAttach& a) {
  kernel::ScopedMutex guard(mutex_);
  if (attached_ || !a.bar0 || !a.time || !a.fifo || !a.hooks) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (a.fifo->channels <= kSubmitMaxChannels || (a.userd_address & (k4K - 1)) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint64_t runlists_at = round_up(uint64_t{a.fifo->channels} * kFifoUserdBytes, k4K);
  if (a.userd.size() < runlists_at + kSubmitRunlistArea) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (have_chip_ && chip_.chipset != a.chip.chipset) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellStatus s = nvmaxwell_memfifo_chip(a.chip, &mf_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  attach_ = a;
  clock_ = a.time;
  fifo_ = *a.fifo;
  if (!have_chip_) {
    chip_ = a.chip;
    if (s = create_space(); s != NvMaxwellStatus::Ok) [[unlikely]] {
      unmap_buffer(semaphore_va_, semaphores_.size());
      semaphores_.release();
      semaphore_va_ = 0;
      space_.shutdown();
      tables_.trim();
      return s;
    }
    have_chip_ = true;
  }
  if (a.topology && !globals_ready_) {
    if (s = create_globals(); s != NvMaxwellStatus::Ok) [[unlikely]] {
      unmap_buffer(globals_.page_pool, page_pool_.size());
      unmap_buffer(globals_.bundle, bundle_.size());
      unmap_buffer(globals_.attrib, attrib_.size());
      page_pool_.release();
      bundle_.release();
      attrib_.release();
      globals_ = {};
      return s;
    }
  }

  // The runlists (10.2): two buffers each in the USERD block after the USERD array, for every runlist an engine of PTOP uses.
  scheduler_.emplace(allocator_, chip_, fifo_);
  uint32_t used = 0;
  for (uint32_t e = 0; e < fifo_.engine_count; ++e) used |= fifo_.engines[e].runlist < kMaxRunlists ? 1u << fifo_.engines[e].runlist : 0u;
  for (uint32_t r = 0; r < kMaxRunlists; ++r) {
    if (((used >> r) & 1) == 0) continue;
    NvMaxwellRunlistBuffer buffers[2];
    for (uint32_t i = 0; i < 2; ++i) {
      const uint64_t at = runlists_at + (uint64_t{r} * 2 + i) * kSubmitRunlistBytes;
      buffers[i].view = a.userd.subview(at, kSubmitRunlistBytes);
      buffers[i].address = a.userd_address + at;
      buffers[i].aperture = A::Vram;
    }
    if (s = scheduler_.value().add_runlist(static_cast<uint8_t>(r), buffers[0], buffers[1]); s != NvMaxwellStatus::Ok) [[unlikely]] {
      scheduler_.reset();
      return s;
    }
  }
  attached_ = true;
  noted_ = 0;
  __atomic_store_n(&hung_, 0, __ATOMIC_RELEASE);
  fault_count_ = 0;

  // The channels that exist come back onto the hardware (15: "resubmit the runlists"). Their space was kept, so its TLB is cleared first.
  if (s = space_.invalidate(*a.bar0, *a.time, false); s != NvMaxwellStatus::Ok) [[unlikely]] {
    attached_ = false;
    scheduler_.reset();
    return s;
  }
  ObjectCursor cursor;
  for (bool more = channels_.first(&cursor); more; more = channels_.next(&cursor)) {
    Channel& c = *channels_.element(cursor);
    if (c.dead) continue;
    if (s = to_hardware(c); s != NvMaxwellStatus::Ok) [[unlikely]] break;
  }
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    for (bool more = channels_.first(&cursor); more; more = channels_.next(&cursor)) {
      Channel& c = *channels_.element(cursor);
      if (c.on_hardware) off_hardware(c);
      fail_all(c);
    }
    attached_ = false;
    scheduler_.reset();
    return s;
  }
  return NvMaxwellStatus::Ok;
}

void NvMaxwellSubmission::detach() {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_) return;
  ObjectCursor cursor;
  for (bool more = channels_.first(&cursor); more; more = channels_.next(&cursor)) {
    Channel& c = *channels_.element(cursor);
    retire(c);
    if (c.on_hardware) off_hardware(c);
    fail_all(c);   // 15: what was in flight is lost with the GPU's state
  }
  scheduler_.reset();
  attached_ = false;
  attach_ = NvMaxwellSubmissionAttach{};
}

void NvMaxwellSubmission::release() {
  detach();
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  while (channels_.first(&cursor)) {
    Channel* c = channels_.element(cursor);
    fail_all(*c);
    if (c->waiters != 0) {
      // A waiter is still inside wait(): it holds no lock while it sleeps, so let it leave first.
      mutex_.unlock();
      while (__atomic_load_n(&c->waiters, __ATOMIC_ACQUIRE) != 0) {
        if (clock_) clock_->delay_us(10);
      }
      mutex_.lock();
    }
    free_channel(c);
  }
  channels_.clear();   // the Hive's blocks too: a released submission holds no memory
  unmap_buffer(globals_.page_pool, page_pool_.size());
  unmap_buffer(globals_.bundle, bundle_.size());
  unmap_buffer(globals_.attrib, attrib_.size());
  page_pool_.release();
  bundle_.release();
  attrib_.release();
  globals_ = {};
  globals_ready_ = false;
  unmap_buffer(semaphore_va_, semaphores_.size());
  semaphores_.release();
  semaphore_va_ = 0;
  space_.shutdown();
  tables_.trim();
  have_chip_ = false;
}

// ---- Channels on the hardware ----

NvMaxwellStatus NvMaxwellSubmission::to_hardware(Channel& c) {
  const NvMaxwellEngine* engine = engine_for(c.queue, c.copy);
  if (!engine) [[unlikely]] return NvMaxwellStatus::BadArgument;
  c.runlist = engine->runlist;
  NvMaxwellScheduler& sched = scheduler_.value();
  // Every channel in a group of its own (KEPLER_CHANNEL_GROUP_A, 1.3; mandatory on Pascal), with the TSG ID the channel's.
  NvMaxwellStatus s = sched.create_tsg(c.runlist, c.id);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  NvMaxwellChannelDesc desc;
  desc.id = c.id;
  desc.runlist = c.runlist;
  desc.privileged = false;
  if (s = space_.root(false, &desc.root); s != NvMaxwellStatus::Ok) [[unlikely]] {
    (void)sched.destroy_tsg(c.id);
    return s;
  }
  desc.memory.instance = c.instance.view();
  desc.memory.instance_address = c.instance.bus();
  desc.memory.instance_aperture = A::SystemCoherent;
  desc.memory.userd = attach_.userd.subview(uint64_t{c.id} * kFifoUserdBytes, kFifoUserdBytes);
  desc.memory.userd_address = attach_.userd_address + uint64_t{c.id} * kFifoUserdBytes;
  desc.memory.userd_aperture = A::Vram;
  desc.memory.gpfifo_address = c.ring_va;
  desc.memory.gpfifo_entries = kSubmitGpfifoEntries;
  // The ring starts empty: USERD's GP_GET and GP_PUT are cleared by the RAMFC set-up (10.1 step 4).
  c.put = 0;
  c.push_head = c.push_tail = 0;
  if (s = sched.open_channel(*attach_.bar0, *attach_.time, desc, Optional<uint32_t>(c.id), 0); s != NvMaxwellStatus::Ok) [[unlikely]] {
    (void)sched.destroy_tsg(c.id);
    return s;
  }
  c.on_hardware = true;
  if (s = bind_objects(c); s != NvMaxwellStatus::Ok) [[unlikely]] {
    off_hardware(c);
    return s;
  }
  return NvMaxwellStatus::Ok;
}

void NvMaxwellSubmission::off_hardware(Channel& c) {
  if (!c.on_hardware) return;
  NvMaxwellScheduler& sched = scheduler_.value();
  if (alive()) (void)sched.close_channel(*attach_.bar0, *attach_.time, c.id);
  (void)sched.destroy_tsg(c.id);
  c.on_hardware = false;
}

NvMaxwellStatus NvMaxwellSubmission::bind_objects(Channel& c) {
  uint32_t words[32];
  nv_memfifo::NvMemFifoPushWriter w(mf_, ArrayView<uint32_t>(words, 32));
  bool ok = true;
  if (c.queue == NvMaxwellQueue::Graphics) {
    ok = w.set_object(kSubcThreeD, chip_.class_3d) && w.set_object(kSubcCompute, chip_.class_compute) &&
         w.set_object(kSubcInlineToMemory, chip_.class_inline_to_memory) && w.set_object(kSubcTwoD, chip_.class_2d) &&
         w.method(kSubcThreeD, kSelectMaxwellTextureHeaders3d, 1) && w.method(kSubcCompute, kSelectMaxwellTextureHeadersCompute, 1);
  } else {
    ok = w.set_object(kSubcCopy, chip_.class_copy[0]);
  }
  if (!ok || w.failed()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const NvMaxwellStatus s = push(c, w.words(), c.timeline.last_created() + 1);
  if (s == NvMaxwellStatus::Ok) (void)c.timeline.create();
  return s;
}

// ---- Submission ----

bool NvMaxwellSubmission::validate(const Channel& c, ArrayView<const uint32_t> words) {
  nv_memfifo::NvMemFifoPushReader reader(mf_, words);
  nv_memfifo::NvMemFifoPushCommand command;
  const uint32_t first_engine_subc = c.queue == NvMaxwellQueue::Graphics ? kSubcThreeD : kSubcCopy;
  const uint32_t last_engine_subc = c.queue == NvMaxwellQueue::Graphics ? kSubcTwoD : kSubcCopy;
  while (reader.next(&command)) {
    refused_at_ = command.word_index;
    switch (command.kind) {
      case nv_memfifo::NvMemFifoPushKind::Increasing:
      case nv_memfifo::NvMemFifoPushKind::NonIncreasing:
      case nv_memfifo::NvMemFifoPushKind::IncreaseOnce:
      case nv_memfifo::NvMemFifoPushKind::Immediate: break;
      case nv_memfifo::NvMemFifoPushKind::SetSubdeviceMask:
      case nv_memfifo::NvMemFifoPushKind::StoreSubdeviceMask:
      case nv_memfifo::NvMemFifoPushKind::UseSubdeviceMask: continue;
      default: return false;   // END_PB_SEGMENT would skip the fence; the jumps and calls are not GPFIFO forms
    }
    // The span of methods the command touches (Immediate: one; non-incrementing: one; increase-once: two at most).
    const uint64_t count = command.kind == nv_memfifo::NvMemFifoPushKind::Immediate ? 1 : command.data.size();
    uint64_t last = command.method;
    if (command.kind == nv_memfifo::NvMemFifoPushKind::Increasing && count > 0) last += (count - 1) * 4;
    if (command.kind == nv_memfifo::NvMemFifoPushKind::IncreaseOnce && count > 1) last += 4;
    if (command.method < kHostMethodsEnd) {
      // Host methods on any subchannel, but the objects are the kernel's (SET_OBJECT, method 0) and a run must not leave the host range.
      if (command.method == 0 || last >= kHostMethodsEnd) return false;
      continue;
    }
    // Engine methods only on the subchannels the kernel bound; 5-7 would go to software objects, of which none is bound.
    if (command.subchannel < first_engine_subc || command.subchannel > last_engine_subc) return false;
  }
  if (reader.error() != nv_memfifo::NvMemFifoPushError::None) {
    refused_at_ = reader.error_word();
    return false;
  }
  return true;
}

NvMaxwellStatus NvMaxwellSubmission::push(Channel& c, ArrayView<const uint32_t> words, uint64_t fence) {
  // The fence words: SEMAPHOREA-D, 16-byte release after wait-for-idle, payload = the fence's low 32 bits; then NON_STALL_INTERRUPT.
  uint32_t fence_words[kSubmitFenceWords];
  nv_memfifo::NvMemFifoPushWriter w(mf_, ArrayView<uint32_t>(fence_words, kSubmitFenceWords));
  uint32_t semaphored = 0;
  if (!nv_memfifo::nvmf_semaphored_value(mf_, nv_memfifo::NvMemFifoSemaphoreOp::Release, false, true, false, &semaphored) ||
      !w.semaphore(0, semaphore_va(c), static_cast<uint32_t>(fence), semaphored) || !w.non_stall_interrupt(0)) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  const uint64_t total = words.size() + w.size();
  // Room: a GPFIFO entry (one is always left empty), a pending record, and `total` contiguous words of the push ring.
  retire(c);
  const uint32_t next_put = (c.put + 1) & (kSubmitGpfifoEntries - 1);
  uint32_t start = c.push_head;
  bool room = c.pending_count < kSubmitMaxInFlight;
  if (c.pending_count == 0) {
    start = 0;
  } else if (c.push_head >= c.push_tail) {
    if (kPushRingWords - c.push_head < total) {
      start = 0;   // wrap: the words at the end stay unused until the ring comes round
      room = room && c.push_tail > total;
    }
  } else {
    room = room && c.push_tail - c.push_head > total;
  }
  if (!room) return NvMaxwellStatus::Timeout;   // the caller waits for space
  const ArrayView<uint32_t> ring = push_words(c);
  ArrayView<uint32_t> at = ring.subview(start, total);
  at.first(words.size()).copy_from(words);
  at.subview(words.size(), w.size()).copy_from(w.words());
  const uint64_t address = c.ring_va + uint64_t{kSubmitGpfifoEntries} * 8 + uint64_t{start} * 4;
  const Optional<NvMaxwellGpfifoEntry> entry = nvmaxwell_gpfifo_entry(address, static_cast<uint32_t>(total));
  if (!entry.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const ByteView gp = c.ring.view();
  if (!nv_memfifo::nvmf_store32(gp, uint64_t{c.put} * 8, entry->word0) || !nv_memfifo::nvmf_store32(gp, uint64_t{c.put} * 8 + 4, entry->word1))
      [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  Pending& p = c.pending[(c.pending_first + c.pending_count) % kSubmitMaxInFlight];
  p.fence = fence;
  p.push_end = static_cast<uint32_t>(start + total);
  p.submitted_us = attach_.time->now_us();
  ++c.pending_count;
  c.push_head = p.push_end;
  if (c.pending_count == 1) c.push_tail = start;
  c.put = next_put;
  // 10.4: the entries before GP_PUT (the CPU's stores ordered before it, MemoryAndFifo 6.5); the host polls USERD.
  nv_memfifo::nvmf_write_barrier();
  const NvMaxwellStatus s = nvmaxwell_kick(attach_.userd.subview(uint64_t{c.id} * kFifoUserdBytes, kFifoUserdBytes), c.put,
                                           kSubmitGpfifoEntries);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  ++counters_.submissions;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellSubmission::submit(uint32_t channel, ArrayView<const uint32_t> words, uint64_t* fence) {
  kernel::ScopedMutex guard(mutex_);
  Channel* c = find(channel);
  if (!c || !fence || words.size() == 0 || words.size() > kSubmitMaxWords) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!attached_ || c->dead || !c->on_hardware) [[unlikely]] return NvMaxwellStatus::InUse;
  if (!validate(*c, words)) [[unlikely]] {
    ++counters_.refused;
    return NvMaxwellStatus::BadArgument;
  }
  const uint64_t deadline = attach_.time->now_us() + kSubmitJobTimeoutUs;
  for (;;) {
    // The fence is taken only once the words are in: a refused or timed-out submission leaves no fence nobody will signal.
    const uint64_t next = c->timeline.last_created() + 1;
    const NvMaxwellStatus s = push(*c, words, next);
    if (s == NvMaxwellStatus::Ok) {
      *fence = c->timeline.create();
      return NvMaxwellStatus::Ok;
    }
    if (s != NvMaxwellStatus::Timeout) [[unlikely]] return s;
    if (attach_.time->now_us() >= deadline || c->dead) [[unlikely]] return NvMaxwellStatus::Timeout;
    mutex_.unlock();
    attach_.time->delay_us(kSubmitPollUs);
    mutex_.lock();
    if (!attached_ || find(channel) != c || c->dead) [[unlikely]] return NvMaxwellStatus::InUse;
  }
}

void NvMaxwellSubmission::retire(Channel& c) {
  if (c.pending_count == 0) return;
  const uint32_t value = semaphore_value(c);
  while (c.pending_count != 0) {
    const Pending& p = c.pending[c.pending_first];
    if (!passed(value, p.fence)) break;
    c.timeline.signal(p.fence);
    c.push_tail = p.push_end;
    c.pending_first = (c.pending_first + 1) % kSubmitMaxInFlight;
    --c.pending_count;
  }
  if (c.pending_count == 0) c.push_tail = c.push_head;
}

void NvMaxwellSubmission::fail_all(Channel& c) {
  // Each fence still pending is signalled failed, in order (Fence.hpp: a fence skipped over would count as done). There are never more
  // than the timeline remembers (kSubmitMaxInFlight).
  for (uint32_t i = 0; i < c.pending_count; ++i) c.timeline.signal(c.pending[(c.pending_first + i) % kSubmitMaxInFlight].fence, true);
  c.pending_first = c.pending_count = 0;
  c.push_head = c.push_tail = 0;
  c.put = 0;
}

bool NvMaxwellSubmission::finished(uint32_t channel, uint64_t fence) {
  kernel::ScopedMutex guard(mutex_);
  Channel* c = find(channel);
  if (!c) return false;
  if (attached_) retire(*c);
  return c->timeline.finished(fence);
}

driver::FenceStatus NvMaxwellSubmission::wait(uint32_t channel, uint64_t fence, uint64_t timeout_us) {
  mutex_.lock();
  Channel* c = find(channel);
  if (!c || fence == 0 || fence > c->timeline.last_created()) [[unlikely]] {
    mutex_.unlock();
    return driver::FenceStatus::Failed;
  }
  __atomic_add_fetch(&c->waiters, 1, __ATOMIC_ACQ_REL);
  driver::ITimeSource* time = clock_;
  const uint64_t start = time ? time->now_us() : 0;
  driver::FenceStatus result = driver::FenceStatus::TimedOut;
  for (;;) {
    if (attached_) {
      retire(*c);
      // A submission older than the job timeout is a hang: the next service() recovers the channel (14.3) and fails its fences.
      if (c->pending_count != 0 && !c->dead && time->now_us() - c->pending[c->pending_first].submitted_us > kSubmitJobTimeoutUs)
        __atomic_fetch_or(&hung_, uint64_t{1} << bit_of(c->id), __ATOMIC_ACQ_REL);
    }
    mutex_.unlock();
    result = c->timeline.wait(fence, 0);
    if (result != driver::FenceStatus::TimedOut) break;
    const uint64_t spent = time ? time->now_us() - start : timeout_us;
    if (spent >= timeout_us) break;
    // The semaphore is polled: the non-stall interrupt is not routed to a waiter (the device's service() retires on any interrupt), and
    // the poll period bounds the latency either way. A failure signalled by service() on another thread is seen at the next look.
    time->delay_us(timeout_us - spent < kSubmitPollUs ? timeout_us - spent : kSubmitPollUs);
    mutex_.lock();
  }
  __atomic_sub_fetch(&c->waiters, 1, __ATOMIC_ACQ_REL);
  return result;
}

// ---- Opening and closing ----

NvMaxwellStatus NvMaxwellSubmission::prepare_context(Channel& c) {
  const ConstByteView golden = attach_.golden;
  if (golden.size() < kGrContextHeaderBytes) [[unlikely]] return NvMaxwellStatus::Unsupported;
  uint64_t va = 0;
  NvMaxwellStatus s = map_buffer(c.context, uint64_t{kGrPatchListBytes} + round_up(golden.size(), k4K), true, &va);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  c.context_va = va;
  // 11.2: the patch list points PGRAPH at the global buffers of this space; the image is the golden one with its header patched.
  scratch_.count = 0;
  scratch_.overflow = false;
  if (s = nvmaxwell_gr_buffer_writes(chip_, *attach_.topology, globals_, global_sizes_, &scratch_); s != NvMaxwellStatus::Ok) [[unlikely]]
    return s;
  NvMaxwellPatchList patch(c.context.view().first(kGrPatchListBytes));
  if (s = patch.add(scratch_); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  NvMaxwellGrContextParams params;
  params.patch_va = va;
  params.patch_count = patch.count();
  params.nouveau_firmware = attach_.nouveau_firmware;
  if (s = nvmaxwell_gr_context_from_golden(golden, c.context.view().subview(kGrPatchListBytes, c.context.size() - kGrPatchListBytes), params);
      s != NvMaxwellStatus::Ok) [[unlikely]]
    return s;
  return nvmaxwell_gr_bind_context(c.instance.view(), va + kGrPatchListBytes);
}

void NvMaxwellSubmission::free_channel(Channel* c) {
  unmap_buffer(c->ring_va, kRingBytes);
  unmap_buffer(c->context_va, c->context.size());
  c->ring.release();
  c->context.release();
  c->instance.release();
  if (have_chip_ && attached_) (void)space_.invalidate(*attach_.bar0, *attach_.time, false);
  (void)channels_.erase(c);
  tables_.trim();
}

NvMaxwellStatus NvMaxwellSubmission::open(NvMaxwellQueue queue, uint8_t copy, uint32_t* channel) {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_ || !channel) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!engine_for(queue, copy)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (queue == NvMaxwellQueue::Graphics && (!globals_ready_ || !attach_.topology || attach_.golden.size() == 0)) [[unlikely]]
    return NvMaxwellStatus::Unsupported;
  uint32_t id = 0;
  for (uint32_t candidate = 1; candidate <= kSubmitMaxChannels && id == 0; ++candidate)
    if (!find(candidate)) id = candidate;
  if (id == 0) [[unlikely]] return NvMaxwellStatus::InUse;
  Channel* c = channels_.emplace();
  if (!c) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  c->id = id;
  c->queue = queue;
  c->copy = copy;
  NvMaxwellStatus s = NvMaxwellStatus::Ok;
  const uint64_t limit = uint64_t{1} << 40;   // the instance word holds address >> 12 in 28 bits
  if (!c->instance.allocate(allocator_, k4K, k4K, driver::DmaZone::Anywhere) || c->instance.bus() > limit - k4K) [[unlikely]]
    s = NvMaxwellStatus::OutOfMemory;
  if (s == NvMaxwellStatus::Ok) s = map_buffer(c->ring, kRingBytes, false, &c->ring_va);
  // The fence slot of the id starts at 0 with the new timeline: a value a closed channel of the same id left there (a recovered channel
  // stops short of its last fences) would otherwise read as fences of this one passed.
  if (s == NvMaxwellStatus::Ok && uint64_t{id + 1} * kSubmitSemaphoreSlot > semaphores_.size()) [[unlikely]] s = NvMaxwellStatus::BadArgument;
  if (s == NvMaxwellStatus::Ok) store_device_word(semaphores_.view(), uint64_t{id} * kSubmitSemaphoreSlot, 0);
  if (s == NvMaxwellStatus::Ok && queue == NvMaxwellQueue::Graphics) s = prepare_context(*c);
  if (s == NvMaxwellStatus::Ok) s = space_.invalidate(*attach_.bar0, *attach_.time, false);
  if (s == NvMaxwellStatus::Ok) s = to_hardware(*c);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    free_channel(c);
    return s;
  }
  *channel = id;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellSubmission::close(uint32_t channel) {
  kernel::ScopedMutex guard(mutex_);
  Channel* c = find(channel);
  if (!c) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellStatus result = NvMaxwellStatus::Ok;
  if (attached_ && c->on_hardware && !c->dead) {
    // The channel's work first (10.1 "To stop" preempts whatever is still running): up to the job timeout.
    const uint64_t deadline = attach_.time->now_us() + kSubmitJobTimeoutUs;
    retire(*c);
    while (c->pending_count != 0 && attach_.time->now_us() < deadline) {
      mutex_.unlock();
      attach_.time->delay_us(kSubmitPollUs);
      mutex_.lock();
      retire(*c);
    }
    if (c->pending_count != 0) result = NvMaxwellStatus::Timeout;
  }
  if (attached_ && c->on_hardware) off_hardware(*c);
  fail_all(*c);
  while (__atomic_load_n(&c->waiters, __ATOMIC_ACQUIRE) != 0) {
    mutex_.unlock();
    if (clock_) clock_->delay_us(10);
    mutex_.lock();
  }
  free_channel(c);
  return result;
}

// ---- Mapping the client's memory ----

NvMaxwellStatus NvMaxwellSubmission::map(uint64_t bus, uint64_t bytes, bool read_only, uint64_t* va, uint8_t kind) {
  kernel::ScopedMutex guard(mutex_);
  const uint64_t limit = uint64_t{1} << (have_chip_ ? nvmaxwell_sysmem_bits(chip_) : 40);
  if (!have_chip_ || !va || bytes == 0 || ((bus | bytes) & (k4K - 1)) != 0 || bus > limit - bytes) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  const Optional<uint64_t> at = vas_.allocate(bytes + k4K, k4K);
  if (!at.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  NvMaxwellMapRequest map;
  map.va = at.value();
  map.bytes = bytes;
  map.aperture = A::SystemCoherent;
  map.physical = bus;
  map.page_shift = 12;
  map.kind = kind;
  map.attributes.read_only = read_only;
  NvMaxwellStatus s = space_.map(map);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    (void)vas_.release(at.value());
    return s;
  }
  tables_.tables_written();
  if (attached_ && (s = space_.invalidate(*attach_.bar0, *attach_.time, false)) != NvMaxwellStatus::Ok) [[unlikely]] {
    (void)space_.unmap(at.value(), bytes);
    (void)vas_.release(at.value());
    return s;
  }
  *va = at.value();
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellSubmission::unmap(uint64_t va) {
  kernel::ScopedMutex guard(mutex_);
  uint64_t bytes = 0;
  if (!have_chip_ || !vas_.release(va, &bytes)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellStatus s = space_.unmap(va, bytes - k4K);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (attached_) s = space_.invalidate(*attach_.bar0, *attach_.time, false);
  tables_.trim();
  return s;
}

// ---- ZBC ----

NvMaxwellStatus NvMaxwellSubmission::add_zbc_color(const NvMaxwellZbcColor& color, uint32_t* index) {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!attach_.zbc) [[unlikely]] return NvMaxwellStatus::Unsupported;
  return attach_.zbc->add_color(*attach_.bar0, color, index);
}

NvMaxwellStatus NvMaxwellSubmission::add_zbc_depth(const NvMaxwellZbcValue& depth, uint32_t* index) {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!attach_.zbc) [[unlikely]] return NvMaxwellStatus::Unsupported;
  return attach_.zbc->add_depth(*attach_.bar0, depth, index);
}

NvMaxwellStatus NvMaxwellSubmission::add_zbc_stencil(const NvMaxwellZbcValue& stencil, uint32_t* index) {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!attach_.zbc) [[unlikely]] return NvMaxwellStatus::Unsupported;
  return attach_.zbc->add_stencil(*attach_.bar0, stencil, index);
}

// ---- Errors and recovery ----

void NvMaxwellSubmission::note(uint32_t id, const NvMaxwellChannelError& error) {
  if (id == 0 || id > kSubmitMaxChannels) return;
  if (((noted_ >> bit_of(id)) & 1) == 0) noted_error_[bit_of(id)] = error;   // the first error of a pass is the cause
  noted_ |= uint64_t{1} << bit_of(id);
}

void NvMaxwellSubmission::note_fault(const NvMaxwellMmuFault& fault) {
  if (fault_count_ == kNotedFaults) return;   // the rest of a storm: the first faults already name the channels
  NvMaxwellChannelError error;
  error.kind = NvMaxwellChannelErrorKind::MmuFault;
  error.fault = fault;
  faults_[fault_count_++] = NotedFault{fault.instance, error};
}

void NvMaxwellSubmission::note_pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1) {
  NvMaxwellChannelError error;
  error.kind = NvMaxwellChannelErrorKind::Pbdma;
  error.pbdma = pbdma;
  error.intr0 = intr0;
  error.intr1 = intr1;
  note(channel, error);
}

void NvMaxwellSubmission::note_gr_error(uint64_t instance, uint32_t status) {
  if (fault_count_ == kNotedFaults) return;
  NvMaxwellChannelError error;
  error.kind = NvMaxwellChannelErrorKind::Graphics;
  error.gr_status = status;
  faults_[fault_count_++] = NotedFault{instance, error};
}

void NvMaxwellSubmission::kill(Channel& c, const NvMaxwellChannelError& error) {
  retire(c);   // what finished before the error stays finished
  c.dead = true;
  c.error = error;
  fail_all(c);
}

void NvMaxwellSubmission::recover(Channel& c, NvMaxwellChannelError error) {
  if (!c.on_hardware || c.dead) return;
  error.recovery = nvmaxwell_fifo_recover(chip_, fifo_, scheduler_.value(), *attach_.bar0, *attach_.time, *attach_.hooks, c.id, &error.report);
  ++counters_.recoveries;
  kill(c, error);
}

void NvMaxwellSubmission::service() {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_) {
    noted_ = 0;
    fault_count_ = 0;
    return;
  }
  for (uint32_t i = 0; i < fault_count_; ++i) {
    Channel* c = find_instance(faults_[i].instance);
    if (!c) {
      counters_.foreign_faults += faults_[i].error.kind == NvMaxwellChannelErrorKind::MmuFault;
      continue;
    }
    counters_.faults += faults_[i].error.kind == NvMaxwellChannelErrorKind::MmuFault;
    note(c->id, faults_[i].error);
  }
  fault_count_ = 0;
  uint64_t hung = __atomic_exchange_n(&hung_, 0, __ATOMIC_ACQ_REL) & ~noted_;
  const uint64_t noted = noted_;
  noted_ = 0;
  for (uint64_t bits = noted | hung; bits != 0; bits &= bits - 1) {
    const uint32_t id = static_cast<uint32_t>(__builtin_ctzll(bits)) + 1;
    Channel* c = find(id);
    if (!c) continue;
    NvMaxwellChannelError error;
    if ((noted >> bit_of(id)) & 1) {
      error = noted_error_[bit_of(id)];
    } else {
      error.kind = NvMaxwellChannelErrorKind::Hang;
      ++counters_.hangs;
    }
    recover(*c, error);
  }
  ObjectCursor cursor;
  for (bool more = channels_.first(&cursor); more; more = channels_.next(&cursor)) retire(*channels_.element(cursor));
}

bool NvMaxwellSubmission::dead(uint32_t channel) {
  kernel::ScopedMutex guard(mutex_);
  Channel* c = find(channel);
  return !c || c->dead;
}

NvMaxwellChannelError NvMaxwellSubmission::error(uint32_t channel) {
  kernel::ScopedMutex guard(mutex_);
  Channel* c = find(channel);
  if (!c) return NvMaxwellChannelError{};
  return c->error;
}

Optional<NvMaxwellSubmission::ChannelInfo> NvMaxwellSubmission::info(uint32_t channel) {
  kernel::ScopedMutex guard(mutex_);
  Channel* c = find(channel);
  if (!c) return {};
  ChannelInfo i;
  i.queue = c->queue;
  i.runlist = c->runlist;
  i.instance_bus = c->instance.bus();
  i.ring_va = c->ring_va;
  i.context_va = c->context_va == 0 ? 0 : c->context_va + kGrPatchListBytes;
  i.semaphore_va = semaphore_va(*c);
  i.put = c->put;
  return i;
}

}  // namespace hardware::nv_maxwell
