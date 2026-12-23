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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"

namespace hardware::qcom_aic {

namespace {
void count(uint32_t& field) { __atomic_add_fetch(&field, 1, __ATOMIC_RELAXED); }
bool assigned_now(const bool& flag) { return __atomic_load_n(&flag, __ATOMIC_ACQUIRE); }
}  // namespace

const char* data_status_name(DataStatus status) {
  switch (status) {
    case DataStatus::Ok: return "ok";
    case DataStatus::NoDevice: return "no device";
    case DataStatus::NoMemory: return "out of memory";
    case DataStatus::BadArgument: return "bad argument";
    case DataStatus::BadSlice: return "bad slice";
    case DataStatus::NoPermission: return "not the owner";
    case DataStatus::Pipe: return "under subsystem restart";
    case DataStatus::NoSpace: return "never fits the queue";
    case DataStatus::TryAgain: return "queue full";
    case DataStatus::Busy: return "busy";
    case DataStatus::Timeout: return "timed out";
    case DataStatus::Failed: return "device reported a failure";
  }
  return "?";
}

const char* dbc_state_name(DbcState state) {
  switch (state) {
    case DbcState::Idle: return "IDLE";
    case DbcState::Assigned: return "ASSIGNED";
    case DbcState::BeforeShutdown: return "BEFORE_SHUTDOWN";
    case DbcState::AfterShutdown: return "AFTER_SHUTDOWN";
    case DbcState::BeforePowerUp: return "BEFORE_POWER_UP";
    case DbcState::AfterPowerUp: return "AFTER_POWER_UP";
  }
  return "?";
}

QcomAicDataPath::QcomAicDataPath(driver::IRegisterSpace& dbc_bar, driver::ITimeSource& time, allocators::IAllocator& allocator, bool polled)
    : bar_(dbc_bar), time_(time), allocator_(allocator), polled_(polled), bos_(allocator) {}

QcomAicDataPath::~QcomAicDataPath() {
  release_all(Reason::Offline);
  kernel::ScopedMutex lock(mutex_);
  bos_.clear();
}

DataStatus QcomAicDataPath::abort_status(QcomAicBufferObject::Abort abort) {
  switch (abort) {
    case QcomAicBufferObject::Abort::None: return DataStatus::Ok;
    case QcomAicBufferObject::Abort::Released: return DataStatus::NoPermission;   // 17 WAIT: the DBC lost its owner
    case QcomAicBufferObject::Abort::Ssr: return DataStatus::Pipe;
    case QcomAicBufferObject::Abort::Offline: return DataStatus::NoDevice;        // 15.3 step 1
  }
  return DataStatus::NoDevice;
}

DataStatus QcomAicDataPath::read_index(uint32_t dbc_id, uint32_t reg, uint32_t limit, uint32_t* out) {
  const uint32_t value = bar_.read32(window(dbc_id) + reg);
  if (value == kLinkDown) [[unlikely]] {
    count(stats_.link_down);
    return DataStatus::NoDevice;
  }
  if (value >= limit) [[unlikely]] {
    count(stats_.bad_pointers);
    return DataStatus::NoDevice;
  }
  *out = value;
  return DataStatus::Ok;
}

QcomAicBufferObject* QcomAicDataPath::find_bo(uint32_t client, QcomAicBufferObject* bo) {
  if (!bo || !bos_.contains(bo) || bo->client_ != client) [[unlikely]] return nullptr;
  return bo;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// DBC life cycle

DataStatus QcomAicDataPath::allocate_queue(uint32_t elements, driver::DmaBuffer* queue, dbc::QueueLayout* layout) {
  if (!dbc::queue_layout(elements, layout)) [[unlikely]] return DataStatus::BadArgument;
  if (!queue->allocate(allocator_, layout->bytes, dbc::kQueueRoundBytes, driver::DmaZone::Anywhere)) [[unlikely]] return DataStatus::NoMemory;
  return DataStatus::Ok;
}

DataStatus QcomAicDataPath::install(uint32_t dbc_id, uint32_t client, driver::DmaBuffer&& queue, const dbc::QueueLayout& layout) {
  if (dbc_id >= dbc::kCount || !queue.valid() || layout.elements == 0 || queue.size() < layout.bytes) [[unlikely]] return DataStatus::BadArgument;
  Dbc& d = dbcs_[dbc_id];
  kernel::ScopedMutex request(d.request_mutex);
  kernel::ScopedMutex response(d.response_mutex);
  kernel::ScopedMutex lock(mutex_);
  if (d.assigned || d.queue.valid()) return DataStatus::Busy;   // the previous owner has not released it yet: the caller waits
  // In flight: at most one BO per used element; most queues never hold more than a few. The list grows past this (under mutex_) if needed.
  const uint32_t initial = layout.elements < 64 ? layout.elements : 64;
  if (!d.in_flight.emplace(allocator_).reserve(initial)) [[unlikely]] {
    d.in_flight.reset();
    return DataStatus::NoMemory;
  }
  d.queue = static_cast<driver::DmaBuffer&&>(queue);
  d.layout = layout;
  d.owner = client;
  d.enabled = true;
  d.state = static_cast<uint8_t>(DbcState::Assigned);
  __atomic_store_n(&d.assigned, true, __ATOMIC_RELEASE);
  return DataStatus::Ok;
}

bool QcomAicDataPath::disable(uint32_t dbc_id, uint32_t client) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return false;
  Dbc& d = dbcs_[dbc_id];
  kernel::ScopedMutex lock(mutex_);
  if (!d.assigned || d.owner != client) [[unlikely]] return false;
  d.enabled = false;
  d.owner = 0;
  __atomic_store_n(&d.assigned, false, __ATOMIC_RELEASE);
  return true;
}

void QcomAicDataPath::enable(uint32_t dbc_id, uint32_t client) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return;
  Dbc& d = dbcs_[dbc_id];
  kernel::ScopedMutex lock(mutex_);
  if (!d.queue.valid() || d.assigned) return;   // released in the meantime (an orphaned deactivate, a reset): nothing to give back
  d.owner = client;
  d.enabled = true;
  __atomic_store_n(&d.assigned, true, __ATOMIC_RELEASE);
}

void QcomAicDataPath::unqueue(Dbc& d, QcomAicBufferObject* bo) {
  if (!d.in_flight.has_value()) return;
  List<InFlight>& list = d.in_flight.value();
  for (uint64_t i = 0; i < list.count(); ++i) {
    if (list[i].bo == bo) {
      (void)list.remove_at(i);
      break;
    }
  }
  bo->queued_ = false;
  bo->responses_left_ = 0;
}

void QcomAicDataPath::release_locked(Dbc& d, uint32_t dbc_id, QcomAicBufferObject::Abort abort) {
  // Every BO bound to this DBC: its submission abandoned (the waiter wakes with the reason) and its slices detached.
  ObjectCursor cursor;
  for (bool more = bos_.first(&cursor); more; more = bos_.next(&cursor)) {
    QcomAicBufferObject* bo = bos_.element(cursor);
    if (!bo->sliced_ || bo->dbc_ != dbc_id) continue;
    bo->abort_ = abort;
    bo->queued_ = false;
    bo->responses_left_ = 0;
    bo->sliced_ = false;
    bo->requests_.clear();
    bo->slices_.clear();
  }
  d.in_flight.reset();
  d.queue.release();
  d.layout = dbc::QueueLayout{};
  d.owner = 0;
  d.enabled = false;
  __atomic_store_n(&d.assigned, false, __ATOMIC_RELEASE);
  d.state = static_cast<uint8_t>(DbcState::Idle);
}

void QcomAicDataPath::release(uint32_t dbc_id, Reason reason) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return;
  Dbc& d = dbcs_[dbc_id];
  const QcomAicBufferObject::Abort abort = reason == Reason::Ssr       ? QcomAicBufferObject::Abort::Ssr
                                           : reason == Reason::Offline ? QcomAicBufferObject::Abort::Offline
                                                                       : QcomAicBufferObject::Abort::Released;
  kernel::ScopedMutex request(d.request_mutex);
  kernel::ScopedMutex response(d.response_mutex);
  kernel::ScopedMutex lock(mutex_);
  release_locked(d, dbc_id, abort);
}

void QcomAicDataPath::release_all(Reason reason) {
  for (uint32_t i = 0; i < dbc::kCount; ++i) release(i, reason);
}

void QcomAicDataPath::release_client(uint32_t client) {
  for (uint32_t i = 0; i < dbc::kCount; ++i) {
    bool mine;
    {
      kernel::ScopedMutex lock(mutex_);
      mine = dbcs_[i].assigned && dbcs_[i].owner == client;
    }
    if (mine) release(i, Reason::Released);
  }
  // The client's BOs. One may still be queued on a DBC the client deactivated (disabled, awaiting the device's answer): the device released
  // everything the client owned on TERMINATE (10.2.9), so it is taken off that list before it is freed.
  for (uint32_t i = 0; i < dbc::kCount; ++i) {
    Dbc& d = dbcs_[i];
    kernel::ScopedMutex request(d.request_mutex);
    kernel::ScopedMutex response(d.response_mutex);
    kernel::ScopedMutex lock(mutex_);
    ObjectCursor cursor;
    for (bool more = bos_.first(&cursor); more; more = bos_.next(&cursor)) {
      QcomAicBufferObject* bo = bos_.element(cursor);
      if (bo->client_ == client && bo->queued_ && bo->dbc_ == i) unqueue(d, bo);
    }
  }
  kernel::ScopedMutex lock(mutex_);
  ObjectCursor cursor;
  bool more = bos_.first(&cursor);
  while (more) more = bos_.element(cursor)->client_ == client ? bos_.erase(&cursor) : bos_.next(&cursor);
}

void QcomAicDataPath::set_ssr_state(uint32_t dbc_id, DbcState state) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return;
  Dbc& d = dbcs_[dbc_id];
  if (state == DbcState::BeforeShutdown) {
    kernel::ScopedMutex request(d.request_mutex);
    kernel::ScopedMutex response(d.response_mutex);
    kernel::ScopedMutex lock(mutex_);
    d.ssr = true;
    release_locked(d, dbc_id, QcomAicBufferObject::Abort::Ssr);
    d.state = static_cast<uint8_t>(DbcState::BeforeShutdown);
    return;
  }
  kernel::ScopedMutex lock(mutex_);
  if (state == DbcState::AfterPowerUp) {
    d.ssr = false;
    d.state = static_cast<uint8_t>(DbcState::Idle);
    return;
  }
  d.state = static_cast<uint8_t>(state);
}

DbcState QcomAicDataPath::state(uint32_t dbc_id) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return DbcState::Idle;
  kernel::ScopedMutex lock(mutex_);
  return static_cast<DbcState>(dbcs_[dbc_id].state);
}

bool QcomAicDataPath::owned_by(uint32_t dbc_id, uint32_t client) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  return dbcs_[dbc_id].assigned && dbcs_[dbc_id].owner == client;
}

bool QcomAicDataPath::has_queue(uint32_t dbc_id) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  return dbcs_[dbc_id].queue.valid();
}

bool QcomAicDataPath::under_ssr(uint32_t dbc_id) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  return dbcs_[dbc_id].ssr;
}

bool QcomAicDataPath::busy() {
  kernel::ScopedMutex lock(mutex_);
  for (const Dbc& d : dbcs_)
    if (d.assigned && d.in_flight.has_value() && d.in_flight.value().count() > 0) return true;
  return false;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Buffer objects and slices

DataStatus QcomAicDataPath::create_bo(uint32_t client, uint64_t bytes, QcomAicBufferObject** out) {
  if (!online()) [[unlikely]] return DataStatus::NoDevice;
  if (bytes == 0 || !out) [[unlikely]] return DataStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  QcomAicBufferObject* bo = bos_.emplace(allocator_, client);
  if (!bo) [[unlikely]] return DataStatus::NoMemory;
  if (!bo->allocate(bytes)) [[unlikely]] {
    (void)bos_.erase(bo);
    return DataStatus::NoMemory;
  }
  *out = bo;
  return DataStatus::Ok;
}

DataStatus QcomAicDataPath::free_bo(uint32_t client, QcomAicBufferObject* bo) {
  kernel::ScopedMutex lock(mutex_);
  QcomAicBufferObject* found = find_bo(client, bo);
  if (!found) [[unlikely]] return DataStatus::BadArgument;
  if (found->queued_) [[unlikely]] return DataStatus::Busy;
  (void)bos_.erase(found);
  return DataStatus::Ok;
}

DataStatus QcomAicDataPath::attach_slices(uint32_t client, QcomAicBufferObject* bo, uint32_t dbc_id, dbc::Direction direction,
                                          ArrayView<const dbc::Slice> slices, dbc::SliceError* slice_error) {
  if (slice_error) *slice_error = dbc::SliceError::None;
  if (!online()) [[unlikely]] return DataStatus::NoDevice;
  if (slices.empty() || dbc_id >= dbc::kCount || (direction != dbc::Direction::ToDevice && direction != dbc::Direction::FromDevice)) [[unlikely]]
    return DataStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  Dbc& d = dbcs_[dbc_id];
  if (d.ssr) [[unlikely]] return DataStatus::Pipe;
  if (!d.assigned || d.owner != client) [[unlikely]] return DataStatus::NoPermission;
  QcomAicBufferObject* b = find_bo(client, bo);
  if (!b || b->sliced_) [[unlikely]] return DataStatus::BadArgument;

  uint64_t total = 0;
  for (const dbc::Slice& slice : slices) {
    const dbc::SliceError error = dbc::validate_slice(slice, b->size_);
    if (error != dbc::SliceError::None) [[unlikely]] {
      if (slice_error) *slice_error = error;
      return DataStatus::BadSlice;
    }
    total += dbc::slice_request_count(slice, b->segments());
  }
  // At most queue size - 1: one element always stays empty (10.6, 10.7).
  if (total > d.layout.elements - 1) [[unlikely]] return DataStatus::NoSpace;

  List<dbc::Request> requests(allocator_);
  List<QcomAicBufferObject::SliceInfo> infos(allocator_);
  if (!requests.reserve(total) || !infos.reserve(slices.size())) [[unlikely]] return DataStatus::NoMemory;
  for (const dbc::Slice& slice : slices) {
    QcomAicBufferObject::SliceInfo info;
    info.first = static_cast<uint32_t>(requests.count());
    info.offset = slice.offset;
    info.size = slice.size;
    if (!dbc::build_slice(slice, direction, b->segments(), requests)) [[unlikely]] return DataStatus::NoMemory;
    info.count = static_cast<uint32_t>(requests.count()) - info.first;
    (void)infos.push_back(info);   // reserved
  }
  if (!b->requests_.swap(requests) || !b->slices_.swap(infos)) [[unlikely]] {
    b->requests_.clear();
    b->slices_.clear();
    return DataStatus::NoMemory;
  }
  b->sliced_ = true;
  b->dbc_ = static_cast<uint8_t>(dbc_id);
  b->direction_ = direction;
  b->abort_ = QcomAicBufferObject::Abort::None;
  b->completed_ = false;
  b->failed_ = false;
  return DataStatus::Ok;
}

DataStatus QcomAicDataPath::detach_slices(uint32_t client, QcomAicBufferObject* bo) {
  kernel::ScopedMutex lock(mutex_);
  QcomAicBufferObject* b = find_bo(client, bo);
  if (!b || !b->sliced_) [[unlikely]] return DataStatus::BadArgument;
  if (b->queued_) [[unlikely]] return DataStatus::Busy;
  b->sliced_ = false;
  b->requests_.clear();
  b->slices_.clear();
  b->completed_ = false;
  return DataStatus::Ok;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Submission (10.7)

bool QcomAicDataPath::take_req_id(Dbc& d, uint16_t* id) {
  const List<InFlight>& list = d.in_flight.value();
  for (uint32_t tries = 0; tries <= UINT16_MAX; ++tries) {
    const uint16_t candidate = d.next_req_id++;
    bool used = false;
    for (const InFlight& f : list) used |= f.req_id == candidate;
    if (!used) {
      *id = candidate;
      return true;
    }
  }
  return false;
}

DataStatus QcomAicDataPath::execute(uint32_t client, uint32_t dbc_id, ArrayView<const ExecuteEntry> entries, bool partial) {
  if (!online()) [[unlikely]] return DataStatus::NoDevice;
  if (entries.empty() || dbc_id >= dbc::kCount) [[unlikely]] return DataStatus::BadArgument;
  const uint64_t entry_us = time_.now_us();
  Dbc& d = dbcs_[dbc_id];
  kernel::ScopedMutex request(d.request_mutex);
  kernel::ScopedMutex lock(mutex_);
  if (d.ssr) [[unlikely]] return DataStatus::Pipe;
  if (!d.assigned || !d.enabled || d.owner != client) [[unlikely]] return DataStatus::NoPermission;
  const uint32_t n = d.layout.elements;
  uint32_t head = 0, tail = 0;
  if (read_index(dbc_id, reg::kDbcReqhp, n, &head) != DataStatus::Ok || read_index(dbc_id, reg::kDbcReqtp, n, &tail) != DataStatus::Ok)
      [[unlikely]]
    return DataStatus::NoDevice;
  uint32_t space = dbc::free_space(head, tail, n);
  const uint32_t level = dbc::queue_level(head, tail, n);
  List<InFlight>& in_flight = d.in_flight.value();
  const uint64_t first_recorded = in_flight.count();
  ByteView queue = d.queue.view();

  DataStatus failure = DataStatus::Ok;
  for (const ExecuteEntry& entry : entries) {
    QcomAicBufferObject* bo = find_bo(client, entry.bo);
    if (!bo || !bo->sliced_ || bo->dbc_ != dbc_id || bo->queued_ || (partial && entry.resize > bo->size_)) [[unlikely]] {
      failure = DataStatus::BadArgument;
      break;
    }
    const ArrayView<const dbc::Request> all = bo->requests_.view();
    uint64_t needed = 0;
    for (const QcomAicBufferObject::SliceInfo& s : bo->slices_) {
      const ArrayView<const dbc::Request> slice = all.subview(s.first, s.count);
      needed += partial ? dbc::plan_partial(slice, s.offset, s.size, entry.resize).elements : s.count;
    }
    if (needed > space) {   // a full queue is an ordinary outcome
      failure = DataStatus::TryAgain;
      break;
    }
    uint16_t id = 0;
    if (!take_req_id(d, &id)) {
      failure = DataStatus::TryAgain;
      break;
    }
    if (!in_flight.push_back(InFlight{bo, id})) [[unlikely]] {
      failure = DataStatus::NoMemory;
      break;
    }
    for (const QcomAicBufferObject::SliceInfo& s : bo->slices_) {
      const ArrayView<const dbc::Request> slice = all.subview(s.first, s.count);
      const dbc::SliceSend plan = partial ? dbc::plan_partial(slice, s.offset, s.size, entry.resize) : dbc::SliceSend{true, s.count, 0, 0};
      for (uint32_t k = 0; k < plan.elements; ++k) {
        dbc::Request element = dbc::slice_element(slice, plan, k);
        element.req_id = id;
        dbc::store_request(queue, tail, element);
        tail = tail + 1 == n ? 0 : tail + 1;
      }
    }
    space -= static_cast<uint32_t>(needed);
    bo->clean();   // 10.7 step 3: the pages reach memory before the device reads or writes them
    bo->queued_ = true;
    bo->completed_ = false;
    bo->failed_ = false;
    bo->abort_ = QcomAicBufferObject::Abort::None;
    bo->req_id_ = id;
    bo->responses_left_ = static_cast<uint32_t>(bo->slices_.count());
    bo->queue_level_before_ = level;
    bo->elements_submitted_ = static_cast<uint32_t>(needed);
    bo->entry_us_ = entry_us;
  }

  if (failure != DataStatus::Ok) {
    // 10.7 step 4: the tail is not written, so nothing reached the device; this call's BOs come off the in-flight list again.
    while (in_flight.count() > first_recorded) {
      QcomAicBufferObject* bo = in_flight[in_flight.count() - 1].bo;
      bo->queued_ = false;
      bo->responses_left_ = 0;
      (void)in_flight.remove_at(in_flight.count() - 1);
    }
    return failure;
  }
  __atomic_thread_fence(__ATOMIC_RELEASE);   // the elements are in memory before the device sees the new tail (6.4)
  bar_.write32(window(dbc_id) + reg::kDbcReqtp, tail);
  const uint64_t queued_us = time_.now_us();
  for (uint64_t i = first_recorded; i < in_flight.count(); ++i) in_flight[i].bo->queued_us_ = queued_us;
  return DataStatus::Ok;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Completion (14.3, 14.4)

void QcomAicDataPath::complete(Dbc& d, const dbc::Response& response) {
  count(stats_.responses);
  List<InFlight>& list = d.in_flight.value();
  for (uint64_t i = 0; i < list.count(); ++i) {
    if (list[i].req_id != response.req_id) continue;
    QcomAicBufferObject* bo = list[i].bo;
    if (response.status != 0) [[unlikely]] {
      bo->failed_ = true;   // 16.3: reported to the waiter
      bo->last_status_ = response.status;
      count(stats_.failed_responses);
    }
    if (bo->responses_left_ > 0) --bo->responses_left_;
    if (bo->responses_left_ == 0) {
      bo->invalidate();   // the CPU reads what the device wrote
      bo->queued_ = false;
      bo->completed_ = true;
      bo->done_us_ = time_.now_us();
      (void)list.remove_at(i);
    }
    return;
  }
  count(stats_.unmatched_responses);
}

uint32_t QcomAicDataPath::drain(uint32_t dbc_id, bool linger) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return 0;
  Dbc& d = dbcs_[dbc_id];
  kernel::ScopedMutex response(d.response_mutex);
  uint32_t n;
  ByteView queue;
  uint64_t response_offset;
  {
    kernel::ScopedMutex lock(mutex_);
    if (!d.assigned) return 0;
    n = d.layout.elements;
    queue = d.queue.view();
    response_offset = d.layout.response_offset;
  }
  uint32_t head = 0;
  if (read_index(dbc_id, reg::kDbcRsphp, n, &head) != DataStatus::Ok) [[unlikely]] return 0;
  uint32_t consumed = 0, idle = 0;
  for (;;) {
    if (!assigned_now(d.assigned)) break;   // the DBC lost its owner (deactivate): stop
    uint32_t tail = 0;
    if (read_index(dbc_id, reg::kDbcRsptp, n, &tail) != DataStatus::Ok) [[unlikely]] break;
    if (head == tail) {
      if (!linger || idle >= kLingerRounds) break;
      ++idle;
      time_.delay_us(kLingerUs);
      continue;
    }
    idle = 0;
    uint32_t batch = 0;
    {
      kernel::ScopedMutex lock(mutex_);
      while (head != tail && batch < kMaxResponsesPerRound) {
        complete(d, dbc::load_response(queue, response_offset, head));
        head = head + 1 == n ? 0 : head + 1;
        ++batch;
      }
    }
    bar_.write32(window(dbc_id) + reg::kDbcRsphp, head);
    consumed += batch;
  }
  return consumed;
}

bool QcomAicDataPath::interrupt() {
  if (polled_) return false;   // 14.3 hard step 1: the vector is live only for MHI
  uint32_t mask = 0;
  for (uint32_t i = 0; i < dbc::kCount; ++i) {
    if (!assigned_now(dbcs_[i].assigned)) continue;
    const uint32_t head = bar_.read32(window(i) + reg::kDbcRsphp);
    const uint32_t tail = bar_.read32(window(i) + reg::kDbcRsptp);
    const bool work = (head != kLinkDown) & (tail != kLinkDown) & (head != tail);
    mask |= uint32_t{work} << i;
  }
  if (mask != 0) __atomic_or_fetch(&pending_, mask, __ATOMIC_ACQ_REL);
  return mask != 0;
}

void QcomAicDataPath::service() {
  uint32_t mask = __atomic_exchange_n(&pending_, 0, __ATOMIC_ACQ_REL);
  while (mask != 0) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(mask));
    mask &= mask - 1;
    (void)drain(i, true);
  }
}

void QcomAicDataPath::poll() {
  for (uint32_t i = 0; i < dbc::kCount; ++i) {
    {
      kernel::ScopedMutex lock(mutex_);
      const Dbc& d = dbcs_[i];
      if (!d.assigned || !d.in_flight.has_value() || d.in_flight.value().count() == 0) continue;
    }
    const uint32_t head = bar_.read32(window(i) + reg::kDbcRsphp);
    const uint32_t tail = bar_.read32(window(i) + reg::kDbcRsptp);
    if (head != tail && head != kLinkDown && tail != kLinkDown) (void)drain(i, false);
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// WAIT, PERF_STATS

DataStatus QcomAicDataPath::wait(uint32_t client, QcomAicBufferObject* bo, uint32_t dbc_id, uint32_t timeout_ms) {
  if (!online()) [[unlikely]] return DataStatus::NoDevice;
  if (dbc_id >= dbc::kCount) [[unlikely]] return DataStatus::BadArgument;
  const uint64_t timeout_us = uint64_t{timeout_ms != 0 ? timeout_ms : kDefaultWaitMs} * 1000;
  const uint64_t start = time_.now_us();
  Dbc& d = dbcs_[dbc_id];
  enum class Look : uint8_t { Waiting, Done };
  auto look = [&](DataStatus* result) {
    kernel::ScopedMutex lock(mutex_);
    QcomAicBufferObject* b = find_bo(client, bo);
    if (!b) [[unlikely]] {
      *result = DataStatus::BadArgument;
      return Look::Done;
    }
    if (b->abort_ != QcomAicBufferObject::Abort::None) {
      *result = abort_status(b->abort_);
      return Look::Done;
    }
    if (!b->sliced_ || b->dbc_ != dbc_id) [[unlikely]] {
      *result = DataStatus::BadArgument;
      return Look::Done;
    }
    if (d.ssr) [[unlikely]] {
      *result = DataStatus::Pipe;
      return Look::Done;
    }
    if (b->completed_) {
      *result = b->failed_ ? DataStatus::Failed : DataStatus::Ok;
      return Look::Done;
    }
    if (!d.assigned || d.owner != client) [[unlikely]] {
      *result = DataStatus::NoPermission;
      return Look::Done;
    }
    return Look::Waiting;
  };
  for (;;) {
    DataStatus result = DataStatus::Ok;
    if (look(&result) == Look::Done) return result;
    if (!online()) [[unlikely]] return DataStatus::NoDevice;
    if (drain(dbc_id, false) > 0) {
      if (look(&result) == Look::Done) return result;
    }
    if (time_.now_us() - start >= timeout_us) return DataStatus::Timeout;
    time_.delay_us(kPollUs);
  }
}

DataStatus QcomAicDataPath::perf_stats(uint32_t client, uint32_t dbc_id, ArrayView<PerfEntry> entries) {
  if (!online()) [[unlikely]] return DataStatus::NoDevice;
  if (entries.empty() || dbc_id >= dbc::kCount) [[unlikely]] return DataStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  for (PerfEntry& entry : entries) {
    QcomAicBufferObject* b = find_bo(client, entry.bo);
    if (!b || !b->sliced_ || b->dbc_ != dbc_id) [[unlikely]] return DataStatus::BadArgument;
    entry.queue_level_before = b->queue_level_before_;
    entry.elements = b->elements_submitted_;
    entry.submit_latency_us = static_cast<uint32_t>(b->queued_us_ >= b->entry_us_ ? b->queued_us_ - b->entry_us_ : 0);
    entry.device_latency_us = static_cast<uint32_t>(b->completed_ && b->done_us_ >= b->queued_us_ ? b->done_us_ - b->queued_us_ : 0);
  }
  return DataStatus::Ok;
}

uint32_t QcomAicDataPath::queue_size(uint32_t dbc_id) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return 0;
  kernel::ScopedMutex lock(mutex_);
  return dbcs_[dbc_id].layout.elements;
}

uint32_t QcomAicDataPath::in_flight(uint32_t dbc_id) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return 0;
  kernel::ScopedMutex lock(mutex_);
  const Dbc& d = dbcs_[dbc_id];
  return d.in_flight.has_value() ? static_cast<uint32_t>(d.in_flight.value().count()) : 0;
}

QcomAicDataPath::Stats QcomAicDataPath::stats() {
  Stats s;
  s.responses = __atomic_load_n(&stats_.responses, __ATOMIC_RELAXED);
  s.unmatched_responses = __atomic_load_n(&stats_.unmatched_responses, __ATOMIC_RELAXED);
  s.failed_responses = __atomic_load_n(&stats_.failed_responses, __ATOMIC_RELAXED);
  s.bad_pointers = __atomic_load_n(&stats_.bad_pointers, __ATOMIC_RELAXED);
  s.link_down = __atomic_load_n(&stats_.link_down, __ATOMIC_RELAXED);
  return s;
}

}  // namespace hardware::qcom_aic
