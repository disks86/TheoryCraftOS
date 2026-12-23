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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandBuffers.hpp"
#include "Utility/Move.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {

using Header = layout::SVGACBHeader;

// The header words the device writes (status, errorOffset) are read and written as whole aligned 32-bit words, so that a word the device stores at the
// same time is never seen half old, half new. The only cast of the unit's command-buffer code: valid because every header lies at a multiple of 64
// bytes in memory the engine owns, and `offset` is a multiple of 4 inside the 64-byte header (checked).
uint32_t* header_word(ByteView header, uint32_t offset) {
  ByteView word = header.subview(offset, 4);
  return reinterpret_cast<uint32_t*>(word.data());
}
uint32_t load_word(ByteView header, uint32_t offset) { return __atomic_load_n(header_word(header, offset), __ATOMIC_ACQUIRE); }
void store_word(ByteView header, uint32_t offset, uint32_t value) { __atomic_store_n(header_word(header, offset), value, __ATOMIC_RELEASE); }

}  // namespace

const char* cb_status_name(CbStatus status) {
  switch (status) {
    case CbStatus::Ok: return "ok";
    case CbStatus::NotStarted: return "command buffers not running";
    case CbStatus::NoMemory: return "out of memory";
    case CbStatus::BadStream: return "invalid command stream";
    case CbStatus::BadContext: return "invalid submission context";
    case CbStatus::TimedOut: return "command buffers timed out";
    case CbStatus::DeviceRefused: return "device refused the command buffer";
  }
  return "unknown";
}

CbStatus VmwSvgaCommandBuffers::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  if (running_) return CbStatus::Ok;
  if (!info.has(reg::kCapCommandBuffers)) [[unlikely]] return CbStatus::NotStarted;
  high_priority_ = info.has(reg::kCapHpCmdQueue);
  mob_pool_allowed_ = info.has(reg::kCapDx) && info.mobs_usable;
  max_buffer_bytes_ = info.has2(reg::kCap2CbMaxSize4mb) ? reg::kCbMaxSize4mb : kDefaultMaxBytes;
  if (!slots_.allocate(allocator_, uint64_t{kSlots} * kSlotBytes, kSlotBytes, driver::DmaZone::Anywhere)) [[unlikely]] return CbStatus::NoMemory;
  for (Slot& s : slot_) s = Slot{};
  for (uint32_t c = 0; c < kContexts; ++c) {
    in_flight_[c].clear();
    pending_[c].clear();
    stopped_[c] = false;
    resume_[c] = 0;
  }
  flight_total_ = 0;
  stats_ = Statistics{};
  // 15.2, then 15.3.
  irq_.enable(reg::kIrqflagError);
  error_enabled_ = true;
  running_ = true;
  const uint32_t start_words[3] = {def::kDcCmdStartStopContext, 1, def::kCbContext0};
  const CbStatus started = device_command_locked(ArrayView<const uint32_t>(start_words, 3));
  if (started != CbStatus::Ok) [[unlikely]] {
    irq_.disable(reg::kIrqflagError);
    error_enabled_ = false;
    running_ = false;
    slots_.release();
    return started;
  }
  return CbStatus::Ok;
}

CbStatus VmwSvgaCommandBuffers::enable_pool(VmwSvgaMobs* mobs) {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) [[unlikely]] return CbStatus::NotStarted;
    if (pool_kind_ != PoolKind::None) return CbStatus::Ok;
    if (pool_busy_) [[unlikely]] return CbStatus::NotStarted;
    if (pool_.allocate(allocator_, kPoolBytes, 4096, driver::DmaZone::Anywhere)) {
      if (!pool_space_.reset(pool_.bus(), kPoolBytes)) [[unlikely]] {
        pool_.release();
        return CbStatus::NoMemory;
      }
      pool_kind_ = PoolKind::Contiguous;
      pool_open_ = true;
      return CbStatus::Ok;
    }
    if (mobs == nullptr || !mob_pool_allowed_) [[unlikely]] return CbStatus::NoMemory;
    pool_busy_ = true;
  }
  // The MOB pool (outside the lock: DEFINE_GB_MOB64 goes through this engine, in an inline buffer).
  driver::DmaBuffer chunks[kMobPoolChunks];
  constexpr uint32_t kPagesPerChunk = kMobChunkBytes / 4096;
  uint64_t ppns[kMobPoolChunks * kPagesPerChunk];
  bool allocated = true;
  for (uint32_t i = 0; i < kMobPoolChunks && allocated; ++i) {
    allocated = chunks[i].allocate(allocator_, kMobChunkBytes, 4096, driver::DmaZone::Anywhere);
    for (uint32_t p = 0; allocated && p < kPagesPerChunk; ++p) ppns[i * kPagesPerChunk + p] = chunks[i].bus() / 4096 + p;
  }
  VmwSvgaMob* mob = nullptr;
  const bool defined = allocated && mobs->create_from_pages(ArrayView<const uint64_t>(ppns, kMobPoolChunks * kPagesPerChunk), &mob) ==
                                        MobLifeStatus::Ok;
  kernel::ScopedMutex guard(mutex_);
  pool_busy_ = false;
  if (!defined) [[unlikely]] return CbStatus::NoMemory;   // (the chunks are freed on return; no MOB reached the device)
  bool reserved = pool_space_.reset(kMobPoolBase, 2 * uint64_t{kMobChunkBytes} * kMobPoolChunks);
  for (uint32_t i = 0; reserved && i < kMobPoolChunks; ++i)
    reserved = pool_space_.reserve(kMobPoolBase + (2 * uint64_t{i} + 1) * kMobChunkBytes, kMobChunkBytes);
  for (uint32_t i = 0; i < kMobPoolChunks; ++i) mob_chunks_[i] = util::move(chunks[i]);
  mobs_ = mobs;
  pool_mob_ = mob;
  pool_mob_id_ = mob->id;
  if (!reserved) [[unlikely]] return CbStatus::NoMemory;   // (cannot happen with this capacity; the MOB is given back by release_pool())
  pool_kind_ = PoolKind::Mob;
  pool_open_ = true;
  return CbStatus::Ok;
}

CbStatus VmwSvgaCommandBuffers::release_pool() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (pool_busy_) [[unlikely]] return CbStatus::NotStarted;
    if (pool_kind_ == PoolKind::None) return CbStatus::Ok;
    pool_open_ = false;   // new buffers are inline from here; the pooled ones still queued finish first
  }
  if (!drain(kDrainTimeoutUs)) [[unlikely]] {
    kernel::ScopedMutex guard(mutex_);
    pool_open_ = true;
    return CbStatus::TimedOut;
  }
  VmwSvgaMobs* mobs = nullptr;
  VmwSvgaMob* mob = nullptr;
  {
    kernel::ScopedMutex guard(mutex_);
    if (pool_kind_ == PoolKind::Contiguous) {
      pool_kind_ = PoolKind::None;
      pool_.release();
      return CbStatus::Ok;
    }
    mobs = mobs_;
    mob = pool_mob_;
    pool_busy_ = true;
  }
  uint64_t fence = 0;
  const bool destroyed = mobs->destroy(mob, &fence) == MobLifeStatus::Ok && mobs->wait(fence) == driver::FenceStatus::Done;
  kernel::ScopedMutex guard(mutex_);
  pool_busy_ = false;
  if (!destroyed) [[unlikely]] return CbStatus::TimedOut;   // (the chunks stay until this object goes: the device may still hold the MOB)
  pool_kind_ = PoolKind::None;
  pool_mob_ = nullptr;
  mobs_ = nullptr;
  for (driver::DmaBuffer& chunk : mob_chunks_) chunk.release();
  return CbStatus::Ok;
}

bool VmwSvgaCommandBuffers::has_pool() const {
  kernel::ScopedMutex guard(mutex_);
  return pool_kind_ != PoolKind::None && pool_open_;
}

bool VmwSvgaCommandBuffers::pool_is_mob() const {
  kernel::ScopedMutex guard(mutex_);
  return pool_kind_ == PoolKind::Mob;
}

uint32_t VmwSvgaCommandBuffers::pool_mob_id() const {
  kernel::ScopedMutex guard(mutex_);
  return pool_kind_ == PoolKind::Mob ? pool_mob_id_ : 0;
}

ByteView VmwSvgaCommandBuffers::pool_view(uint64_t at, uint64_t bytes) const {
  if (pool_kind_ != PoolKind::Mob) return pool_.view().subview(at - pool_.bus(), bytes);
  const uint64_t rel = at - kMobPoolBase;
  const uint64_t chunk = rel / (2 * uint64_t{kMobChunkBytes});
  return mob_chunks_[chunk].view().subview(rel % (2 * uint64_t{kMobChunkBytes}), bytes);
}

uint32_t VmwSvgaCommandBuffers::chunk_limit_locked() const {
  if (!pool_open_) return kInlineBytes;
  switch (pool_kind_) {
    case PoolKind::Contiguous: return max_buffer_bytes_ < kPoolBytes ? max_buffer_bytes_ : static_cast<uint32_t>(kPoolBytes);
    case PoolKind::Mob: return max_buffer_bytes_ < kMobChunkBytes ? max_buffer_bytes_ : kMobChunkBytes;
    case PoolKind::None: break;
  }
  return kInlineBytes;
}

void VmwSvgaCommandBuffers::release_memory() {
  pool_kind_ = PoolKind::None;
  pool_open_ = false;
  pool_.release();
  // The MOB pool's chunks only once its MOB is gone (release_pool()); otherwise they stay until this object goes.
  if (pool_mob_ == nullptr)
    for (driver::DmaBuffer& chunk : mob_chunks_) chunk.release();
  slots_.release();
}

uint32_t VmwSvgaCommandBuffers::in_flight(uint32_t context) const {
  kernel::ScopedMutex guard(mutex_);
  return context < kContexts ? in_flight_[context].count : 0;
}

uint32_t VmwSvgaCommandBuffers::pending(uint32_t context) const {
  kernel::ScopedMutex guard(mutex_);
  return context < kContexts ? pending_[context].count : 0;
}

VmwSvgaCommandBuffers::Statistics VmwSvgaCommandBuffers::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  return stats_;
}

ConstByteView VmwSvgaCommandBuffers::commands_of(uint32_t slot) const {
  const Slot& s = slot_[slot];
  if (s.pool_bytes == 0) {
    const uint64_t base = header_bus(slot) + kHeaderBytes;
    return inline_area(slot).subview(s.command_bus - base, s.length);
  }
  return pool_view(s.command_bus, s.length);
}

void VmwSvgaCommandBuffers::write_header(uint32_t slot, uint32_t flags, uint32_t dx_context) {
  const Slot& s = slot_[slot];
  ByteWriter writer(header(slot));
  writer.le32(def::kCbStatusNone);
  writer.le32(0);                                // errorOffset
  writer.le64(++next_id_);                       // id: a running counter (never 0, so PREEMPT's ignoreIDZero never applies to it)
  writer.le32(flags);
  writer.le32(s.length);
  if ((flags & def::kCbFlagMob) != 0) {
    writer.le32(pool_mob_id_);                   // ptr.mob.mobid
    writer.le32(mob_offset(s.command_bus));      // ptr.mob.mobOffset
  } else {
    writer.le64(s.command_bus);                  // ptr.pa
  }
  writer.le32(0);                                // offset
  writer.le32(dx_context == kNoDxContext ? 0 : dx_context);
  writer.zeros(Header::kBytes - Header::mustBeZero);
  driver::dma_clean(header(slot));
}

uint32_t VmwSvgaCommandBuffers::read_status(uint32_t slot) {
  driver::dma_invalidate(header(slot));
  return load_word(header(slot), Header::status);
}

uint32_t VmwSvgaCommandBuffers::ring(uint32_t slot, uint32_t context) {
  const uint64_t bus = header_bus(slot);
  registers_.write(reg::kRegCommandHigh, static_cast<uint32_t>(bus >> 32));
  registers_.write(reg::kRegCommandLow, (static_cast<uint32_t>(bus) & ~reg::kCbContextMask) | context);
  return read_status(slot);
}

void VmwSvgaCommandBuffers::free_slot_locked(uint32_t slot) {
  Slot& s = slot_[slot];
  if (s.pool_bytes != 0) (void)pool_space_.release(s.pool_offset);
  s = Slot{};
}

void VmwSvgaCommandBuffers::track_flight_locked(int delta) {
  if (delta > 0) {
    if (flight_total_++ == 0) irq_.enable(reg::kIrqflagCommandBuffer);
    return;
  }
  if (flight_total_ == 0) [[unlikely]] return;
  if (--flight_total_ == 0) irq_.disable(reg::kIrqflagCommandBuffer);
}

bool VmwSvgaCommandBuffers::send_locked(uint32_t slot) {
  Slot& s = slot_[slot];
  const uint32_t flags = (s.dx_context != kNoDxContext ? def::kCbFlagDxContext : def::kCbFlagNone) | (s.in_mob ? def::kCbFlagMob : def::kCbFlagNone);
  write_header(slot, flags, s.dx_context);
  // COMMAND_BUFFER is enabled before the buffer can complete, so its completion cannot slip past the mask (10.3, "Interrupt use").
  track_flight_locked(+1);
  const uint32_t status = ring(slot, s.context);
  if (status == def::kCbStatusQueueFull) [[unlikely]] {
    track_flight_locked(-1);
    store_word(header(slot), Header::status, def::kCbStatusNone);
    ++stats_.queue_full;
    return false;
  }
  if (status == def::kCbStatusSubmissionError) [[unlikely]] {
    track_flight_locked(-1);
    refused_ = true;
    return true;   // (taken off the pending list and freed by the caller)
  }
  s.state = SlotState::InFlight;
  in_flight_[s.context].push_back(static_cast<uint8_t>(slot));
  ++stats_.submitted;
  return true;
}

void VmwSvgaCommandBuffers::flush_pending_locked(uint32_t context) {
  if (stopped_[context]) return;
  while (pending_[context].count != 0 && in_flight_[context].count < kMaxInFlight) {
    const uint8_t slot = pending_[context].front();
    if (!send_locked(slot)) return;   // QUEUE_FULL: sent again after a completion
    (void)pending_[context].pop_front();
    if (resume_[context] > 0) --resume_[context];
    if (slot_[slot].state != SlotState::InFlight) free_slot_locked(slot);   // refused (SUBMISSION_ERROR)
  }
}

VmwSvgaCommandBuffers::Try VmwSvgaCommandBuffers::try_queue_locked(uint32_t context, ConstByteView chunk, uint32_t dx_context) {
  if (!running_) [[unlikely]] return Try::Failed;
  if (in_flight_[context].count + pending_[context].count > kMaxInFlight) return Try::NoRoom;
  uint32_t slot = 0;
  for (uint32_t i = 1; i < kSlots; ++i)
    if (slot_[i].state == SlotState::Free) {
      slot = i;
      break;
    }
  if (slot == 0) return Try::NoRoom;
  Slot& s = slot_[slot];
  const uint32_t bytes = static_cast<uint32_t>(chunk.size());
  if (bytes <= kInlineBytes) {
    inline_area(slot).first(bytes).copy_from(chunk);
    driver::dma_clean(inline_area(slot).first(bytes));
    s.command_bus = header_bus(slot) + kHeaderBytes;
    s.pool_bytes = 0;
    s.in_mob = false;
  } else {
    if (pool_kind_ == PoolKind::None || !pool_open_ || bytes > chunk_limit_locked()) [[unlikely]] return Try::Failed;
    const Optional<uint64_t> at = pool_space_.allocate(bytes, kHeaderBytes);
    if (!at.has_value()) return Try::NoRoom;
    s.in_mob = pool_kind_ == PoolKind::Mob;
    ByteView area = pool_view(at.value(), bytes);
    area.copy_from(chunk);
    driver::dma_clean(area);
    s.command_bus = at.value();
    s.pool_offset = at.value();
    s.pool_bytes = bytes;
  }
  s.length = bytes;
  s.dx_context = dx_context;
  s.context = static_cast<uint8_t>(context);
  s.state = SlotState::Pending;
  pending_[context].push_back(static_cast<uint8_t>(slot));
  refused_ = false;
  flush_pending_locked(context);
  if (refused_) [[unlikely]] {
    refused_ = false;
    return Try::Failed;
  }
  return Try::Done;
}

CbStatus VmwSvgaCommandBuffers::submit(uint32_t context, ConstByteView commands, uint32_t dx_context) {
  if (context >= kContexts) [[unlikely]] return CbStatus::BadContext;
  uint32_t chunk_limit;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) [[unlikely]] return CbStatus::NotStarted;
    if (context == 1 && !high_priority_) [[unlikely]] return CbStatus::BadContext;
    chunk_limit = chunk_limit_locked();
  }
  if (commands.empty() || (commands.size() & 3) != 0 || check_stream(commands, true) != StreamError::None) [[unlikely]] return CbStatus::BadStream;

  uint64_t offset = 0;
  while (offset < commands.size()) {
    // As many whole commands as fit one buffer (G5: the 512 KiB rule).
    uint64_t length = 0;
    while (offset + length < commands.size()) {
      uint32_t bytes = 0;
      if (command_size(commands.subview(offset + length), true, &bytes) != StreamError::None) [[unlikely]] return CbStatus::BadStream;
      if (length + bytes > chunk_limit) break;
      length += bytes;
    }
    if (length == 0) [[unlikely]] return CbStatus::NoMemory;   // one command larger than an inline buffer, and no pool yet
    const ConstByteView chunk = commands.subview(offset, length);
    Try result = Try::NoRoom;
    bool dropped = false;
    const bool placed = irq_.wait_until(
        [&] {
          kernel::ScopedMutex guard(mutex_);
          result = try_queue_locked(context, chunk, dx_context);
          if (result == Try::NoRoom) {
            dropped |= scan_locked();
            for (uint32_t c = 0; c < kContexts; ++c) flush_pending_locked(c);
            result = try_queue_locked(context, chunk, dx_context);
          }
          return result != Try::NoRoom;
        },
        kRoomTimeoutUs);
    if (dropped && drop_hook_) drop_hook_->buffer_dropped();
    if (!placed) [[unlikely]] return CbStatus::TimedOut;
    if (result == Try::Failed) [[unlikely]] {
      kernel::ScopedMutex guard(mutex_);
      return running_ ? CbStatus::DeviceRefused : CbStatus::NotStarted;
    }
    offset += length;
  }
  return CbStatus::Ok;
}

CbStatus VmwSvgaCommandBuffers::device_command_locked(ArrayView<const uint32_t> words) {
  if (!slots_.valid()) [[unlikely]] return CbStatus::NotStarted;
  const uint64_t bytes = words.size() * 4;
  if (bytes == 0 || bytes > kInlineBytes) [[unlikely]] return CbStatus::BadStream;
  ByteWriter writer(inline_area(kDeviceSlot));
  for (uint32_t w : words) writer.le32(w);
  driver::dma_clean(inline_area(kDeviceSlot).first(bytes));
  Slot& s = slot_[kDeviceSlot];
  s.command_bus = header_bus(kDeviceSlot) + kHeaderBytes;
  s.length = static_cast<uint32_t>(bytes);
  s.pool_bytes = 0;
  write_header(kDeviceSlot, def::kCbFlagNone, kNoDxContext);
  // Executed during the COMMAND_LOW write: the status is final when it returns (10.3, "Device context").
  const uint32_t status = ring(kDeviceSlot, def::kCbContextDevice);
  s = Slot{};
  return status == def::kCbStatusCompleted ? CbStatus::Ok : CbStatus::DeviceRefused;
}

CbStatus VmwSvgaCommandBuffers::start_stop_context(bool enable) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return CbStatus::NotStarted;
  const uint32_t words[3] = {def::kDcCmdStartStopContext, enable ? 1u : 0u, def::kCbContext0};   // context must be 0: it starts or stops both
  const CbStatus status = device_command_locked(ArrayView<const uint32_t>(words, 3));
  if (status == CbStatus::Ok && enable)
    for (uint32_t c = 0; c < kContexts; ++c) flush_pending_locked(c);
  return status;
}

CbStatus VmwSvgaCommandBuffers::preempt(bool ignore_id_zero) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return CbStatus::NotStarted;
  const uint32_t words[3] = {def::kDcCmdPreempt, def::kCbContext0, ignore_id_zero ? 1u : 0u};
  return device_command_locked(ArrayView<const uint32_t>(words, 3));
}

CbStatus VmwSvgaCommandBuffers::start_queue(uint32_t context) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return CbStatus::NotStarted;
  if (!high_priority_ || context >= kContexts) [[unlikely]] return CbStatus::BadContext;
  const uint32_t words[2] = {def::kDcCmdStartQueue, context};
  const CbStatus status = device_command_locked(ArrayView<const uint32_t>(words, 2));
  if (status == CbStatus::Ok) {
    stopped_[context] = false;
    flush_pending_locked(context);
  }
  return status;
}

CbStatus VmwSvgaCommandBuffers::async_stop_queue(uint32_t context) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return CbStatus::NotStarted;
  if (!high_priority_ || context >= kContexts) [[unlikely]] return CbStatus::BadContext;
  const uint32_t words[2] = {def::kDcCmdAsyncStopQueue, context};
  const CbStatus status = device_command_locked(ArrayView<const uint32_t>(words, 2));
  if (status == CbStatus::Ok) stopped_[context] = true;   // nothing more is sent to it until start_queue()
  return status;
}

CbStatus VmwSvgaCommandBuffers::empty_context_queue(uint32_t context) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return CbStatus::NotStarted;
  // Only while the queue is stopped (10.3).
  if (!high_priority_ || context >= kContexts || !stopped_[context]) [[unlikely]] return CbStatus::BadContext;
  (void)scan_locked();   // (a PARTIAL_COMPLETE buffer is trimmed and goes first)
  const uint32_t words[2] = {def::kDcCmdEmptyContextQueue, context};
  const CbStatus status = device_command_locked(ArrayView<const uint32_t>(words, 2));
  if (status != CbStatus::Ok) [[unlikely]] return status;
  // The discarded buffers did not start: they go back, in their order, behind the trimmed one and ahead of anything not yet sent.
  SlotList kept;
  SlotList& flight = in_flight_[context];
  while (flight.count != 0) {
    const uint8_t slot = flight.pop_front();
    if (read_status(slot) == def::kCbStatusNone) {
      track_flight_locked(-1);
      slot_[slot].state = SlotState::Pending;
      insert_resumed_locked(context, slot);
    } else {
      kept.push_back(slot);
    }
  }
  flight = kept;
  return CbStatus::Ok;
}

void VmwSvgaCommandBuffers::insert_resumed_locked(uint32_t context, uint8_t slot) {
  // Pending = [resumed buffers (resume_ of them), then new ones]: the slot goes at the end of the resumed part.
  SlotList& list = pending_[context];
  SlotList rebuilt;
  for (uint32_t i = 0; i < resume_[context] && i < list.count; ++i) rebuilt.push_back(list.at(i));
  rebuilt.push_back(slot);
  for (uint32_t i = resume_[context]; i < list.count; ++i) rebuilt.push_back(list.at(i));
  list = rebuilt;
  ++resume_[context];
}

bool VmwSvgaCommandBuffers::scan_locked() {
  bool dropped = false;
  for (uint32_t context = 0; context < kContexts; ++context) {
    SlotList& flight = in_flight_[context];
    while (flight.count != 0) {
      const uint8_t slot = flight.front();
      const uint32_t status = read_status(slot);
      if (status == def::kCbStatusNone) break;
      if (status == def::kCbStatusCommandError) {
        ++stats_.command_errors;
        dropped |= recover_locked(context);
        continue;
      }
      (void)flight.pop_front();
      track_flight_locked(-1);
      switch (status) {
        case def::kCbStatusCompleted:
          ++stats_.completed;
          free_slot_locked(slot);
          break;
        case def::kCbStatusPartialComplete: {
          // Stopped by ASYNC_STOP_QUEUE: what ran before errorOffset is done; the rest is sent again, first.
          ++stats_.partial;
          const uint32_t done = load_word(header(slot), Header::errorOffset);
          Slot& s = slot_[slot];
          if (done >= s.length) {
            free_slot_locked(slot);
            break;
          }
          s.command_bus += done;
          s.length -= done;
          s.state = SlotState::Pending;
          insert_resumed_locked(context, slot);
          break;
        }
        case def::kCbStatusPreempted:
          ++stats_.preempted;
          slot_[slot].state = SlotState::Pending;
          insert_resumed_locked(context, slot);
          break;
        default:   // CB_HEADER_ERROR and values the unit does not know: the commands are lost
          ++stats_.header_errors;
          ++stats_.dropped;
          free_slot_locked(slot);
          dropped = true;
          break;
      }
    }
  }
  return dropped;
}

bool VmwSvgaCommandBuffers::recover_locked(uint32_t context) {
  bool dropped = false;
  SlotList& flight = in_flight_[context];
  const uint8_t failed = flight.pop_front();
  track_flight_locked(-1);
  // Step 1: the failing command starts at errorOffset (counted from ptr.pa); its size from the command language.
  Slot& s = slot_[failed];
  const uint32_t error_offset = load_word(header(failed), Header::errorOffset);
  uint64_t skip = 0;
  bool known = false;
  if (error_offset < s.length && (error_offset & 3) == 0) {
    uint32_t bytes = 0;
    if (command_size(commands_of(failed).subview(error_offset), true, &bytes) == StreamError::None) {
      skip = uint64_t{error_offset} + bytes;
      known = true;
    }
  }
  // Step 2: resume after it, or drop the buffer.
  bool trimmed = false;
  if (known && skip < s.length) {
    s.command_bus += skip;
    s.length -= static_cast<uint32_t>(skip);
    s.state = SlotState::Pending;
    trimmed = true;
  } else {
    ++stats_.dropped;
    free_slot_locked(failed);
    dropped = true;
  }
  // Step 3: the queued buffers come back as PREEMPTED (context 0; context 1 keeps what the device keeps, Svga.md 19).
  const uint32_t preempt_words[3] = {def::kDcCmdPreempt, def::kCbContext0, 0};
  (void)device_command_locked(ArrayView<const uint32_t>(preempt_words, 3));
  // Step 4: per context, the trimmed buffer first, then the preempted ones in their order, ahead of everything not yet sent.
  SlotList resubmit[kContexts];
  if (trimmed) resubmit[context].push_back(failed);
  for (uint32_t c = 0; c < kContexts; ++c) {
    SlotList kept;
    while (in_flight_[c].count != 0) {
      const uint8_t slot = in_flight_[c].pop_front();
      const uint32_t status = read_status(slot);
      if (status == def::kCbStatusPreempted) {
        ++stats_.preempted;
        track_flight_locked(-1);
        slot_[slot].state = SlotState::Pending;
        resubmit[c].push_back(slot);
      } else if (status == def::kCbStatusCompleted) {
        ++stats_.completed;
        track_flight_locked(-1);
        free_slot_locked(slot);
      } else if (status == def::kCbStatusNone || status == def::kCbStatusCommandError) {
        kept.push_back(slot);   // still queued (context 1), or failed too: the next scan takes it
      } else {
        ++stats_.header_errors;
        ++stats_.dropped;
        track_flight_locked(-1);
        free_slot_locked(slot);
        dropped = true;
      }
    }
    in_flight_[c] = kept;
    const uint32_t resumed = resubmit[c].count;
    for (uint32_t i = 0; i < pending_[c].count; ++i) resubmit[c].push_back(pending_[c].at(i));
    resume_[c] += resumed;
    pending_[c] = resubmit[c];
  }
  // Step 5: restart (both contexts), then send.
  const uint32_t start_words[3] = {def::kDcCmdStartStopContext, 1, def::kCbContext0};
  (void)device_command_locked(ArrayView<const uint32_t>(start_words, 3));
  for (uint32_t c = 0; c < kContexts; ++c) flush_pending_locked(c);
  return dropped;
}

void VmwSvgaCommandBuffers::process() {
  bool dropped = false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) return;
    dropped = scan_locked();
    for (uint32_t c = 0; c < kContexts; ++c) flush_pending_locked(c);
  }
  if (dropped && drop_hook_) drop_hook_->buffer_dropped();   // (step 6: the owner emits a new fence)
}

bool VmwSvgaCommandBuffers::drain(uint64_t timeout_us) {
  bool dropped = false;
  const bool done = irq_.wait_until(
      [&] {
        kernel::ScopedMutex guard(mutex_);
        if (!running_) return true;
        dropped |= scan_locked();
        for (uint32_t c = 0; c < kContexts; ++c) flush_pending_locked(c);
        uint32_t left = 0;
        for (uint32_t c = 0; c < kContexts; ++c) left += in_flight_[c].count + pending_[c].count;
        return left == 0;
      },
      timeout_us);
  if (dropped && drop_hook_) drop_hook_->buffer_dropped();
  return done;
}

bool VmwSvgaCommandBuffers::stop() {
  const bool drained = drain(kDrainTimeoutUs);
  bool dropped = false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) return drained;
    // What did not complete: queued buffers are taken back first, so the device reads none of the memory that is about to be freed.
    const uint32_t preempt_words[3] = {def::kDcCmdPreempt, def::kCbContext0, 0};
    const uint32_t stop_words[3] = {def::kDcCmdStartStopContext, 0, def::kCbContext0};
    if (!drained) (void)device_command_locked(ArrayView<const uint32_t>(preempt_words, 3));
    (void)device_command_locked(ArrayView<const uint32_t>(stop_words, 3));
    for (uint32_t c = 0; c < kContexts; ++c) {
      while (in_flight_[c].count != 0) {
        free_slot_locked(in_flight_[c].pop_front());
        ++stats_.dropped;
        dropped = true;
      }
      while (pending_[c].count != 0) {
        free_slot_locked(pending_[c].pop_front());
        ++stats_.dropped;
        dropped = true;
      }
      resume_[c] = 0;
    }
    if (flight_total_ != 0) irq_.disable(reg::kIrqflagCommandBuffer);
    flight_total_ = 0;
    if (error_enabled_) irq_.disable(reg::kIrqflagError);
    error_enabled_ = false;
    running_ = false;
    release_memory();
  }
  if (dropped && drop_hook_) drop_hook_->buffer_dropped();
  return drained;
}

}  // namespace hardware::vmw_svga
