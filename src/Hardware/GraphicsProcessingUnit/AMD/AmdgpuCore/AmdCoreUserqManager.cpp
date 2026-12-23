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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqManager.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_core {

using namespace userq;

namespace {

// Waiting for a queue's last fence before it is removed: the poll step.
constexpr uint64_t kLastFencePollUs = 1000;
// Signalled kernel fences are dropped from the front of the pending list once this many have collected.
constexpr uint64_t kCompactAfter = 64;
constexpr uint32_t kMaxGlobalId = 0x7FFF'FFFEu;   // the doorbell table takes IDs below 2^31 - 1

// A queue's seq64 slot as its fences and waiters share it: given back to the area when the last reference goes.
class SeqSlot final : public AmdUserqFenceSlot {
 public:
  SeqSlot(AmdCoreSeq64& seq64, uint32_t index, uint64_t context, uint64_t va) : AmdUserqFenceSlot(context, va), seq64_(seq64), index_(index) {}
  ~SeqSlot() { seq64_.free(index_); }
  SeqSlot(const SeqSlot&) = delete;
  SeqSlot& operator=(const SeqSlot&) = delete;

 private:
  AmdCoreSeq64& seq64_;
  uint32_t index_;
};

MesQueueType mes_type_of(uint32_t ip_type) {
  switch (ip_type) {
    case kIpGfx: return MesQueueType::kGfx;
    case kIpDma: return MesQueueType::kSdma;
    default: return MesQueueType::kCompute;
  }
}

}  // namespace

int userq_errno_of(MesStatus status) {
  switch (status) {
    case MesStatus::kOk: return 0;
    case MesStatus::kTimeout: return kEtimedout;
    case MesStatus::kBadRequest: return kEinval;
    case MesStatus::kUnsupported: return kEopnotsupp;
    case MesStatus::kBusy:
    case MesStatus::kNoRoom: return kEbusy;
    case MesStatus::kNotReady: return kEnodev;
    case MesStatus::kFailed:
    case MesStatus::kNoWriteback: return kEio;
  }
  return kEio;
}

// --- the MES side -----------------------------------------------------------------------------------------------------------------------

int AmdCoreMesUserq::add_queue(MesUserQueue& queue, uint32_t userq_flags) {
  queue.gang_priority = mes_priority_of_user_queue(mes_.layout(), userq_flags);
  return userq_errno_of(mes_.add_queue(queue));
}

int AmdCoreMesUserq::remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, MesQueueType type, bool context_indices,
                                  uint32_t gang_index) {
  return userq_errno_of(mes_.remove_queue(doorbell_offset, gang_context_address, type, false, context_indices, gang_index));
}

Optional<uint32_t> AmdCoreMesContextIndices::take(uint64_t* words, uint32_t count) {
  for (uint32_t w = 0; w < count / 64; ++w) {
    uint64_t bits = __atomic_load_n(&words[w], __ATOMIC_RELAXED);
    while (bits != ~0ull) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(~bits));
      if (__atomic_compare_exchange_n(&words[w], &bits, bits | (1ull << bit), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return w * 64 + bit;
    }
  }
  return {};
}

void AmdCoreMesContextIndices::give(uint64_t* words, uint32_t count, uint32_t index) {
  if (index >= count) [[unlikely]] return;
  __atomic_fetch_and(&words[index / 64], ~(1ull << (index % 64)), __ATOMIC_ACQ_REL);
}

Optional<uint32_t> AmdCoreMesContextIndices::allocate_process() { return take(processes_, kMesMaxProcessIndices); }
Optional<uint32_t> AmdCoreMesContextIndices::allocate_gang() { return take(gangs_, kMesMaxGangIndices); }
void AmdCoreMesContextIndices::free_process(uint32_t index) { give(processes_, kMesMaxProcessIndices, index); }
void AmdCoreMesContextIndices::free_gang(uint32_t index) { give(gangs_, kMesMaxGangIndices, index); }
uint32_t AmdCoreMesContextIndices::used_processes() const {
  uint32_t n = 0;
  for (const uint64_t& w : processes_) n += static_cast<uint32_t>(__builtin_popcountll(__atomic_load_n(&w, __ATOMIC_RELAXED)));
  return n;
}
uint32_t AmdCoreMesContextIndices::used_gangs() const {
  uint32_t n = 0;
  for (const uint64_t& w : gangs_) n += static_cast<uint32_t>(__builtin_popcountll(__atomic_load_n(&w, __ATOMIC_RELAXED)));
  return n;
}

// --- the device -------------------------------------------------------------------------------------------------------------------------

int AmdCoreUserqDevice::add(AmdCoreUserqQueue& queue) {
  kernel::ScopedMutex guard(lock_);
  if (registry_.count() >= AmdCoreUserqTable::kCapacity) [[unlikely]] return kEnospc;
  uint32_t id = next_global_;
  while (registry_.contains(id)) id = id >= kMaxGlobalId ? 1 : id + 1;   // (fewer than kCapacity are taken: this ends)
  const int inserted = doorbells_.insert(queue.doorbell_index_, id);
  if (inserted != 0) [[unlikely]] return inserted == kEexist ? kEbusy : inserted;
  if (!registry_.put(id, &queue)) [[unlikely]] {
    (void)doorbells_.erase(queue.doorbell_index_, id);
    return kEnomem;
  }
  queue.global_id_ = id;
  next_global_ = id >= kMaxGlobalId ? 1 : id + 1;
  return 0;
}

void AmdCoreUserqDevice::remove(AmdCoreUserqQueue& queue) {
  kernel::ScopedMutex guard(lock_);
  (void)doorbells_.erase(queue.doorbell_index_, queue.global_id_);
  (void)registry_.remove(queue.global_id_);
}

uint32_t AmdCoreUserqDevice::on_end_of_pipe(uint32_t doorbell) {
  const Optional<uint32_t> id = doorbells_.find(doorbell);
  if (!id) return 0;   // a queue just freed, or a kernel queue's doorbell
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* const* found = registry_.find(*id);
  if (found == nullptr) return 0;
  AmdCoreUserqQueue& queue = **found;
  kernel::ScopedMutex queue_guard(queue.lock_);
  return AmdCoreUserqManager::process_fences_locked(queue, seq64_.read(queue.slot_.index), time_.now_us(), true);
}

bool AmdCoreUserqDevice::on_reset_interrupt(uint32_t doorbell) {
  const Optional<uint32_t> id = doorbells_.find(doorbell);
  if (!id) return false;
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* const* found = registry_.find(*id);
  if (found == nullptr) return false;
  (*found)->watchdog_.on_reset_interrupt(time_.now_us());
  return true;
}

uint32_t AmdCoreUserqDevice::expired(ArrayView<uint32_t> out) {
  kernel::ScopedMutex guard(lock_);
  const uint64_t now = time_.now_us();
  uint32_t n = 0;
  for (auto& entry : registry_) {
    if (n >= out.size()) break;
    AmdCoreUserqQueue& queue = *entry.value;
    kernel::ScopedMutex queue_guard(queue.lock_);
    // The fences once more: progress without an interrupt is still progress.
    (void)AmdCoreUserqManager::process_fences_locked(queue, seq64_.read(queue.slot_.index), now, false);
    if (queue.watchdog_.expired(now)) out[n++] = entry.key;
  }
  return n;
}

uint32_t AmdCoreUserqDevice::registered() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(registry_.count());
}

// --- the manager ------------------------------------------------------------------------------------------------------------------------

AmdCoreUserqManager::AmdCoreUserqManager(allocators::IAllocator& allocator, AmdCoreUserqDevice& device, IUserqPlatform& platform,
                                         IUserqMes& mes, const UserqProcess& process, const Config& config)
    : allocator_(allocator), device_(device), platform_(platform), mes_(mes), process_(process), config_(config), queues_(allocator) {}

AmdCoreUserqManager::~AmdCoreUserqManager() {
  for (;;) {
    uint32_t id = 0;
    {
      kernel::ScopedMutex guard(lock_);
      for (AmdCoreUserqQueue& queue : queues_) {
        id = queue.id_;
        break;
      }
    }
    if (id == 0) break;
    (void)free(id);
  }
  if (process_ctx_.gpu_address != 0) platform_.free_gtt(process_ctx_);
  if (has_process_index_) device_.context_indices().free_process(process_index_);
}

uint64_t AmdCoreUserqManager::timeout_for(uint32_t ip_type) const {
  return ip_type < 3 ? config_.timeouts_us[ip_type] : config_.timeouts_us[kIpCompute];
}

AmdCoreUserqQueue* AmdCoreUserqManager::find_locked(uint32_t queue_id) {
  if (queue_id == 0) return nullptr;
  for (AmdCoreUserqQueue& queue : queues_)
    if (queue.id_ == queue_id) return &queue;
  return nullptr;
}

Optional<uint32_t> AmdCoreUserqManager::allocate_id_locked() {
  for (uint32_t id = 1; id <= kMaxQueues; ++id)
    if (find_locked(id) == nullptr) return id;
  return {};
}

int AmdCoreUserqManager::ioctl(const UserqIn& in, bool privileged, uint32_t* queue_id) {
  if (in.op == kOpFree) {
    const int checked = userq_check_request(in, config_.tmz, privileged);
    if (checked != 0) [[unlikely]] return checked;
    return free(in.queue_id);
  }
  return create(in, privileged, queue_id);
}

int AmdCoreUserqManager::create(const UserqIn& in, bool privileged, uint32_t* queue_id) {
  const int checked = userq_check_request(in, config_.tmz, privileged);
  if (checked != 0) [[unlikely]] return checked;
  if (in.op != kOpCreate) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(lock_);
  const uint32_t hw_mqd = platform_.mqd_bytes(in.ip_type);
  if (hw_mqd == 0) [[unlikely]] return kEinval;
  const Optional<uint32_t> mqd_buffer = mes_mqd_buffer_bytes(hw_mqd);
  if (!mqd_buffer) [[unlikely]] return kEinval;

  AmdCoreUserqQueue* queue = queues_.emplace(allocator_, timeout_for(in.ip_type));
  if (queue == nullptr) [[unlikely]] return kEnomem;
  AmdCoreUserqQueue& q = *queue;
  q.owner_ = this;
  q.ip_type_ = in.ip_type;
  q.flags_ = in.flags;
  q.doorbell_handle_ = in.doorbell_handle;
  q.queue_va_ = in.queue_va;
  q.queue_bytes_ = in.queue_size;
  q.rptr_va_ = in.rptr_va;
  q.wptr_va_ = in.wptr_va;
  const auto fail = [&](int error) {
    release_locked(q);
    (void)queues_.erase(&q);
    return error;
  };

  // The fence slot.
  const Optional<AmdCoreSeq64::Slot> slot = device_.seq64().allocate();
  if (!slot) [[unlikely]] return fail(kEnospc);
  q.slot_ = *slot;
  q.slot_ref_ = AmdUserqSlotRef::make_as<SeqSlot>(allocator_, device_.seq64(), slot->index, device_.new_context(), slot->va);
  if (!q.slot_ref_) [[unlikely]] {
    device_.seq64().free(slot->index);
    return fail(kEnomem);
  }

  // The ring and the pointers must be backed by mappings of the process VM.
  IUserqAddressSpace& vm = platform_.address_space();
  if (userq_check_range(vm, in.queue_va, in.queue_size) != 0 || userq_check_range(vm, in.rptr_va, 8) != 0 ||
      userq_check_range(vm, in.wptr_va, 8) != 0) [[unlikely]] {
    return fail(kEinval);
  }

  // The doorbell: a slot of the DOORBELL-domain buffer, as an absolute 32-bit slot on the BAR (64-bit doorbells: two slots each).
  uint64_t doorbell_bytes = 0;
  uint32_t first_slot = 0;
  if (!platform_.pin_doorbell(in.doorbell_handle, &doorbell_bytes, &first_slot)) [[unlikely]] return fail(kEinval);
  q.pinned_ = true;
  if (userq_check_doorbell(in.doorbell_offset, doorbell_bytes) != 0) [[unlikely]] return fail(kEinval);
  const uint64_t index = uint64_t{first_slot} + uint64_t{in.doorbell_offset} * (kDoorbellBytes / 4);
  if (index > 0xFFFF'FFFFull) [[unlikely]] return fail(kEinval);
  q.doorbell_index_ = static_cast<uint32_t>(index);

  // The per-IP MQD input and its areas.
  const uint32_t input_bytes = userq_mqd_bytes(in.ip_type);
  uint8_t input[kMqdGfxBytes] = {};
  bool copied = false;
  if (in.mqd != 0 && in.mqd_size == input_bytes && input_bytes <= sizeof(input))
    copied = platform_.copy_from_user(in.mqd, ByteView(input, input_bytes));
  const int read = userq_read_mqd(in.ip_type, in.mqd, in.mqd_size, copied ? ConstByteView(input, input_bytes) : ConstByteView(), q.mqd_input_);
  if (read != 0) [[unlikely]] return fail(read);
  const int ranges = userq_check_ranges(vm, in, q.mqd_input_, platform_.gfx_shadow_info());
  if (ranges != 0) [[unlikely]] return fail(ranges);

  // The MQD, the process context (once per process) and the gang context.
  if (!platform_.allocate_gtt(*mqd_buffer, &q.mqd_)) [[unlikely]] return fail(kEnomem);
  q.has_mqd_ = true;
  if (process_ctx_.gpu_address == 0 && !platform_.allocate_gtt(kContextBytes, &process_ctx_)) [[unlikely]] {
    process_ctx_ = UserqBuffer();
    return fail(kEnomem);
  }
  if (!platform_.allocate_gtt(kContextBytes, &q.gang_)) [[unlikely]] return fail(kEnomem);
  q.has_gang_ = true;
  if (q.mqd_.cpu.size() < hw_mqd) [[unlikely]] return fail(kEnomem);

  UserqMqdProperties props;
  props.ip_type = in.ip_type;
  props.queue_va = in.queue_va;
  props.queue_bytes = in.queue_size;
  props.rptr_va = in.rptr_va;
  props.wptr_va = in.wptr_va;
  props.mqd_gpu_address = q.mqd_.gpu_address;
  props.doorbell_index = q.doorbell_index_;
  props.fence_address = q.slot_.gpu_address;
  props.eop_va = q.mqd_input_.eop_va;
  props.shadow_va = q.mqd_input_.shadow_va;
  props.csa_va = q.mqd_input_.csa_va;
  props.priority = in.flags & kFlagPriorityMask;
  props.secure = (in.flags & kFlagSecure) != 0;
  const int built = platform_.build_mqd(props, q.mqd_.cpu.first(hw_mqd));
  if (built != 0) [[unlikely]] return fail(built);

  // The write-pointer page, read by the MES through GART.
  const int mapped = platform_.map_wptr(in.wptr_va, &q.wptr_mc_, &q.wptr_handle_);
  if (mapped != 0) [[unlikely]] return fail(mapped);
  q.has_wptr_ = true;

  // The doorbell, for the end-of-pipe interrupt.
  const int registered = device_.add(q);
  if (registered != 0) [[unlikely]] return fail(registered);
  q.registered_ = true;

  // ADD_QUEUE.
  const bool indices = mes_.context_indices();
  if (indices) {
    if (!has_process_index_) {
      const Optional<uint32_t> process = device_.context_indices().allocate_process();
      if (!process) [[unlikely]] return fail(kEnospc);
      process_index_ = *process;
      has_process_index_ = true;
    }
    const Optional<uint32_t> gang = device_.context_indices().allocate_gang();
    if (!gang) [[unlikely]] return fail(kEnospc);
    q.gang_index_ = *gang;
    q.has_gang_index_ = true;
  }
  MesUserQueue add;
  add.pasid = process_.pasid;
  add.page_table_base = process_.page_table_base;
  add.va_end_pages = process_.va_end_pages;
  add.process_context_address = process_ctx_.gpu_address;
  add.gang_context_address = q.gang_.gpu_address;
  add.doorbell_offset = q.doorbell_index_;
  add.mqd_address = q.mqd_.gpu_address;
  add.wptr_mc_address = q.wptr_mc_;
  add.wptr_va = in.wptr_va;
  add.type = mes_type_of(in.ip_type);
  add.ring_size_dwords = static_cast<uint32_t>(in.queue_size >> 2);
  add.tmz = props.secure;
  add.context_indices = indices;
  add.process_index = process_index_;
  add.gang_index = q.gang_index_;
  q.add_ = add;
  q.add_flags_ = in.flags;
  if (suspends_ != 0) {
    q.suspended_ = true;   // the process's memory is moving: added when it is resumed
  } else {
    const int added = mes_.add_queue(add, in.flags);
    if (added != 0) [[unlikely]] return fail(added);
    q.added_ = true;
  }

  // The queue ID.
  const Optional<uint32_t> id = allocate_id_locked();
  if (!id) [[unlikely]] return fail(kEbusy);
  q.id_ = *id;
  if (queue_id != nullptr) *queue_id = q.id_;
  return 0;
}

int AmdCoreUserqManager::remove_locked(AmdCoreUserqQueue& queue) {
  if (!queue.added_) return 0;
  queue.added_ = false;
  const int removed = mes_.remove_queue(queue.doorbell_index_, queue.gang_.gpu_address, mes_type_of(queue.ip_type_), queue.has_gang_index_,
                                        queue.gang_index_);
  if (removed != 0) [[unlikely]] platform_.request_reset();   // the MES could not remove it: recover before the next queue trips over it
  return removed;
}

int AmdCoreUserqManager::suspend() {
  kernel::ScopedMutex guard(lock_);
  if (suspends_ != 0) {
    ++suspends_;
    return 0;
  }
  for (AmdCoreUserqQueue& q : queues_) {
    if (!q.added_) continue;
    const int removed = remove_locked(q);
    if (removed != 0) [[unlikely]] {
      // Put back what this call took off; the failing queue is left to the reset remove_locked() asked for.
      for (AmdCoreUserqQueue& back : queues_) {
        if (!back.suspended_) continue;
        back.suspended_ = false;
        if (mes_.add_queue(back.add_, back.add_flags_) == 0) {
          back.added_ = true;
        } else {
          platform_.request_reset();
        }
      }
      return removed;
    }
    q.suspended_ = true;
  }
  suspends_ = 1;
  return 0;
}

void AmdCoreUserqManager::resume() {
  kernel::ScopedMutex guard(lock_);
  if (suspends_ == 0 || --suspends_ != 0) return;
  for (AmdCoreUserqQueue& q : queues_) {
    if (!q.suspended_) continue;
    q.suspended_ = false;
    if (mes_.add_queue(q.add_, q.add_flags_) == 0) {
      q.added_ = true;
    } else {
      platform_.request_reset();   // it cannot run again without the recovery
    }
  }
}

bool AmdCoreUserqManager::suspended() const {
  kernel::ScopedMutex guard(lock_);
  return suspends_ != 0;
}

void AmdCoreUserqManager::release_locked(AmdCoreUserqQueue& queue) {
  if (queue.registered_) {
    device_.remove(queue);
    queue.registered_ = false;
  }
  (void)remove_locked(queue);
  {
    kernel::ScopedMutex queue_guard(queue.lock_);
    fail_fences_locked(queue);
    queue.held_.clear();
    queue.last_fence_ = nullptr;
  }
  if (queue.has_gang_index_) {
    device_.context_indices().free_gang(queue.gang_index_);
    queue.has_gang_index_ = false;
  }
  if (queue.has_wptr_) {
    platform_.unmap_wptr(queue.wptr_handle_);
    queue.has_wptr_ = false;
  }
  if (queue.has_gang_) {
    platform_.free_gtt(queue.gang_);
    queue.has_gang_ = false;
  }
  if (queue.has_mqd_) {
    platform_.free_gtt(queue.mqd_);
    queue.has_mqd_ = false;
  }
  if (queue.pinned_) {
    platform_.unpin_doorbell(queue.doorbell_handle_);
    queue.pinned_ = false;
  }
  // The slot goes back to the area when the queue's last fence and its last waiter let go of it too.
  queue.slot_ref_ = nullptr;
}

void AmdCoreUserqManager::wait_last_fence(AmdCoreUserqQueue& queue) {
  driver::ITimeSource& time = device_.time();
  const uint64_t start = time.now_us();
  const uint64_t limit = timeout_for(queue.ip_type_);
  for (;;) {
    {
      kernel::ScopedMutex queue_guard(queue.lock_);
      (void)process_fences_locked(queue, device_.seq64().read(queue.slot_.index), time.now_us(), false);
      if (queue.pending_head_ >= queue.pending_.count()) return;
    }
    const uint64_t spent = time.now_us() - start;
    if (spent >= limit) return;   // the rest are failed by the teardown
    const uint64_t left = limit - spent;
    time.delay_us(left < kLastFencePollUs ? left : kLastFencePollUs);
  }
}

int AmdCoreUserqManager::free(uint32_t queue_id) {
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* queue = find_locked(queue_id);
  if (queue == nullptr) [[unlikely]] return kEnoent;
  wait_last_fence(*queue);
  // The doorbell first, so the interrupt no longer reaches the queue; then the firmware lets go of it.
  if (queue->registered_) {
    device_.remove(*queue);
    queue->registered_ = false;
  }
  const int removed = remove_locked(*queue);
  release_locked(*queue);
  (void)queues_.erase(queue);
  return removed;
}

// --- fences -----------------------------------------------------------------------------------------------------------------------------

uint32_t AmdCoreUserqManager::process_fences_locked(AmdCoreUserqQueue& queue, uint64_t slot_value, uint64_t now_us, bool interrupt) {
  uint32_t signalled = 0;
  while (queue.pending_head_ < queue.pending_.count()) {
    const AmdCoreUserqQueue::Pending& next = queue.pending_[queue.pending_head_];
    if (!userq_fence_signaled(slot_value, next.target)) break;
    next.fence->signal(0);
    ++queue.pending_head_;
    ++signalled;
  }
  if (queue.pending_head_ == queue.pending_.count()) {
    queue.pending_.clear();
    queue.pending_head_ = 0;
  } else if (queue.pending_head_ >= kCompactAfter) {
    // Move the unsignalled entries to the front, then drop the tail.
    const uint64_t live = queue.pending_.count() - queue.pending_head_;
    for (uint64_t i = 0; i < live; ++i) queue.pending_[i] = queue.pending_[queue.pending_head_ + i];
    while (queue.pending_.count() > live) (void)queue.pending_.remove_at(queue.pending_.count() - 1);
    queue.pending_head_ = 0;
  }
  release_held_locked(queue, slot_value);
  const bool moved = slot_value != queue.last_slot_;
  queue.last_slot_ = slot_value;
  if (queue.watchdog_.armed() && (interrupt || moved)) (void)queue.watchdog_.on_fence_interrupt(slot_value, now_us);
  return signalled;
}

void AmdCoreUserqManager::release_held_locked(AmdCoreUserqQueue& queue, uint64_t slot_value) {
  uint64_t kept = 0;
  const ArrayView<AmdCoreUserqQueue::Held> all = queue.held_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    if (all[i].covered && userq_fence_signaled(slot_value, all[i].until)) continue;
    if (kept != i) all[kept] = all[i];
    ++kept;
  }
  while (queue.held_.count() > kept) (void)queue.held_.remove_at(queue.held_.count() - 1);
}

void AmdCoreUserqManager::fail_fences_locked(AmdCoreUserqQueue& queue) {
  for (uint64_t i = queue.pending_head_; i < queue.pending_.count(); ++i) queue.pending_[i].fence->signal(kEcanceled);
  queue.pending_.clear();
  queue.pending_head_ = 0;
}

int AmdCoreUserqManager::signal(uint32_t queue_id, AmdFenceRef* fence, uint64_t* target) {
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* queue = find_locked(queue_id);
  if (queue == nullptr) [[unlikely]] return kEnoent;
  uint64_t wptr = 0;
  const int read = platform_.read_wptr(queue->wptr_va_, &wptr);
  if (read != 0) [[unlikely]] return read;
  AmdFenceRef created = AmdFenceRef::make(allocator_);
  if (!created) [[unlikely]] return kEnomem;
  created->set_user_queue(queue->slot_ref_, wptr);
  kernel::ScopedMutex queue_guard(queue->lock_);
  AmdCoreUserqQueue::Pending pending;
  pending.fence = created;
  pending.target = wptr;
  if (!queue->pending_.push_back(static_cast<AmdCoreUserqQueue::Pending&&>(pending))) [[unlikely]] return kEnomem;
  queue->last_fence_ = created;
  // The slots held for earlier waits: the queue is past those waits once this fence signals.
  for (AmdCoreUserqQueue::Held& held : queue->held_.view()) {
    if (held.covered) continue;
    held.covered = true;
    held.until = wptr;
  }
  const uint64_t now = device_.time().now_us();
  (void)queue->watchdog_.request(wptr, now);
  (void)process_fences_locked(*queue, device_.seq64().read(queue->slot_.index), now, false);
  if (fence != nullptr) *fence = created;
  if (target != nullptr) *target = wptr;
  return 0;
}

bool AmdCoreUserqManager::exists(uint32_t queue_id) {
  kernel::ScopedMutex guard(lock_);
  return find_locked(queue_id) != nullptr;
}

int AmdCoreUserqManager::hold(uint32_t queue_id, ArrayView<const AmdUserqSlotRef> slots) {
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* queue = find_locked(queue_id);
  if (queue == nullptr) [[unlikely]] return kEinval;
  kernel::ScopedMutex queue_guard(queue->lock_);
  for (const AmdUserqSlotRef& slot : slots) {
    if (!slot) [[unlikely]] continue;
    // One entry per slot until the next USERQ_SIGNAL covers it.
    bool present = false;
    for (const AmdCoreUserqQueue::Held& held : queue->held_.view()) present |= !held.covered && held.slot.get() == slot.get();
    if (present) continue;
    AmdCoreUserqQueue::Held added;
    added.slot = slot;
    if (!queue->held_.push_back(static_cast<AmdCoreUserqQueue::Held&&>(added))) [[unlikely]] return kEnomem;
  }
  return 0;
}

uint32_t AmdCoreUserqManager::held(uint32_t queue_id) {
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* queue = find_locked(queue_id);
  if (queue == nullptr) return 0;
  kernel::ScopedMutex queue_guard(queue->lock_);
  return static_cast<uint32_t>(queue->held_.count());
}

AmdFenceRef AmdCoreUserqManager::last_fence(uint32_t queue_id) {
  kernel::ScopedMutex guard(lock_);
  AmdCoreUserqQueue* queue = find_locked(queue_id);
  if (queue == nullptr) return nullptr;
  kernel::ScopedMutex queue_guard(queue->lock_);
  return queue->last_fence_;
}

const AmdCoreUserqQueue* AmdCoreUserqManager::queue(uint32_t queue_id) {
  kernel::ScopedMutex guard(lock_);
  return find_locked(queue_id);
}

uint32_t AmdCoreUserqManager::count() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(queues_.count());
}

}  // namespace hardware::amd_core
