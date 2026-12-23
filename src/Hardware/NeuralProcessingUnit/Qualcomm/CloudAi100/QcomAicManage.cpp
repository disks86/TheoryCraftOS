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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicManage.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

namespace {
constexpr uint32_t type_of(reg::Transaction t) { return static_cast<uint32_t>(t); }
// The length a transaction has in the user layout of 17 (what the 4096-byte MANAGE limit counts).
uint64_t user_length(const ManageTransaction& t) {
  switch (t.kind) {
    case ManageTransaction::Kind::Passthrough: return control::kTransactionHeaderBytes + t.bytes.size();
    case ManageTransaction::Kind::Dma: return control::kUserDmaBytes;
    case ManageTransaction::Kind::Activate: return control::kUserActivateBytes;
    case ManageTransaction::Kind::Deactivate: return control::kUserDeactivateBytes;
    case ManageTransaction::Kind::Status: return control::kUserStatusBytes;
  }
  return 0;
}
// A response that is exactly one DMA_XFER_CONT (10.2.8 step 2).
bool continuation_of(ConstByteView reply, control::DmaContinuation* out) {
  control::Header header;
  if (control::check_response(reply, &header) != control::ResponseError::None || header.count != 1) return false;
  control::TransactionReader reader(reply);
  control::Transaction t;
  return reader.next(&t) && control::decode_dma_continuation(t, out);
}
}  // namespace

const char* manage_status_name(ManageStatus status) {
  switch (status) {
    case ManageStatus::Ok: return "ok";
    case ManageStatus::NoDevice: return "no device";
    case ManageStatus::NoMemory: return "out of memory";
    case ManageStatus::BadMessage: return "bad message";
    case ManageStatus::NoClient: return "no such client";
    case ManageStatus::NoPermission: return "not the owner";
    case ManageStatus::Cancelled: return "refused by the device";
    case ManageStatus::TooLarge: return "request too large";
    case ManageStatus::NoSpace: return "response too large";
    case ManageStatus::Timeout: return "timed out";
    case ManageStatus::Pipe: return "bad CRC";
    case ManageStatus::BadResponse: return "unexpected response";
    case ManageStatus::TryAgain: return "control channel busy";
    case ManageStatus::TooManyClients: return "too many clients";
    case ManageStatus::InvalidPartition: return "invalid partition";
  }
  return "?";
}

QcomAicManage::QcomAicManage(QcomAicControl& control, QcomAicDataPath& data, QcomAicMhi& mhi, driver::ITimeSource& time,
                             allocators::IAllocator& allocator, uint64_t install_timeout_us)
    : control_(control),
      data_(data),
      mhi_(mhi),
      time_(time),
      allocator_(allocator),
      install_timeout_us_(install_timeout_us),
      retired_copies_(allocator),
      retired_queues_(allocator),
      parked_(allocator) {
  for (int64_t& d : disabled_by_) d = -1;
}

void QcomAicManage::reclaim(uint32_t handle, uint32_t dbc_id) {
  if (dbc_id >= dbc::kCount) [[unlikely]] return;
  {
    kernel::ScopedMutex lock(mutex_);
    if (disabled_by_[dbc_id] != int64_t{handle}) [[unlikely]] return;
    disabled_by_[dbc_id] = -1;
  }
  data_.enable(dbc_id, handle);   // a no-op if the DBC was released or reassigned in the meantime
}

ManageStatus QcomAicManage::from_control(ControlStatus status) {
  switch (status) {
    case ControlStatus::Ok: return ManageStatus::Ok;
    case ControlStatus::NoDevice: return ManageStatus::NoDevice;
    case ControlStatus::NoMemory: return ManageStatus::NoMemory;
    case ControlStatus::Busy: return ManageStatus::TryAgain;
    case ControlStatus::NoSpace: return ManageStatus::TryAgain;
    case ControlStatus::Timeout: return ManageStatus::Timeout;
    case ControlStatus::Pipe: return ManageStatus::Pipe;
    case ControlStatus::TooLarge: return ManageStatus::TooLarge;
    case ControlStatus::TransportError: return ManageStatus::NoDevice;
    case ControlStatus::BadResponse:
    case ControlStatus::VersionMismatch:
    case ControlStatus::DeviceStatus: return ManageStatus::BadResponse;
  }
  return ManageStatus::BadResponse;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Clients

bool QcomAicManage::find_client(uint32_t handle, Client* out) {
  kernel::ScopedMutex lock(mutex_);
  for (const Client& c : clients_) {
    if (c.used && c.handle == handle) {
      *out = c;
      return true;
    }
  }
  return false;
}

bool QcomAicManage::client_open(uint32_t handle) {
  Client c;
  return find_client(handle, &c);
}

uint32_t QcomAicManage::clients() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Client& c : clients_) n += c.used;
  return n;
}

uint32_t QcomAicManage::next_chunk(uint32_t handle) {
  kernel::ScopedMutex lock(mutex_);
  for (Client& c : clients_) {
    if (c.used && c.handle == handle) {
      if (++c.next_chunk == 0) ++c.next_chunk;   // a per-client counter that skips 0 (10.2.5)
      return c.next_chunk;
    }
  }
  return 1;
}

ManageStatus QcomAicManage::open_client(int32_t partition, uint32_t* handle) {
  if (control_.state() != DeviceState::Online) [[unlikely]] return ManageStatus::NoDevice;
  uint32_t mine = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    Client* slot = nullptr;
    for (Client& c : clients_) slot = (!slot && !c.used) ? &c : slot;
    if (!slot) [[unlikely]] return ManageStatus::TooManyClients;
    // The next handle no open client carries (a counter from 0).
    for (;;) {
      bool taken = false;
      for (const Client& c : clients_) taken |= c.used && c.handle == next_handle_;
      if (!taken) break;
      ++next_handle_;
    }
    mine = next_handle_++;
    *slot = Client{true, mine, partition, 0};
  }
  if (partition != control::kNoPartition) {
    // 10.3.3: ask the QSM whether the partition exists; the reply (19) carries a status, 0 for valid.
    ByteBuffer message(allocator_), reply(allocator_);
    control::MessageWriter writer(message);
    ManageStatus status = ManageStatus::NoMemory;
    if (writer.begin(mine, control::kNoPartition) && writer.add_validate_partition(static_cast<uint32_t>(partition))) {
      status = from_control(control_.request(writer, message, reply));
      if (status == ManageStatus::Ok) {
        status = ManageStatus::BadResponse;
        control::TransactionReader reader(reply.view());
        control::Transaction t;
        uint32_t answer = 0;
        while (status == ManageStatus::BadResponse && reader.next(&t))
          if (control::decode_validate_partition(t, &answer)) status = answer == 0 ? ManageStatus::Ok : ManageStatus::InvalidPartition;
      }
    }
    if (status != ManageStatus::Ok) [[unlikely]] {
      kernel::ScopedMutex lock(mutex_);
      for (Client& c : clients_)
        if (c.used && c.handle == mine) c = Client{};
      return status;
    }
  }
  *handle = mine;
  return ManageStatus::Ok;
}

void QcomAicManage::close_client(uint32_t handle) {
  Client c;
  if (!find_client(handle, &c)) return;
  if (control_.state() == DeviceState::Online) {
    // 10.2.9: handle = the client, partition 0, one TERMINATE carrying the same handle. The answer is waited for and its contents ignored.
    ByteBuffer message(allocator_), reply(allocator_);
    control::MessageWriter writer(message);
    if (writer.begin(handle, 0) && writer.add_terminate(handle)) (void)control_.request(writer, message, reply);
  }
  data_.release_client(handle);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = parked_.count(); i-- > 0;) {
    if (parked_[i]->handle != handle) continue;
    retire_parked(*parked_[i]);   // work still in progress on the card for this client: its memory waits for the reset
    (void)parked_.remove_at(i);
  }
  for (Client& slot : clients_)
    if (slot.used && slot.handle == handle) slot = Client{};
}

void QcomAicManage::on_orphan_deactivate(uint32_t dbc_id) { data_.release(dbc_id, QcomAicDataPath::Reason::Released); }

bool QcomAicManage::reserve_retired(uint64_t copies, uint64_t queues) {
  // Calls in flight at once each have their promise: the lists keep room for all of them.
  kernel::ScopedMutex lock(mutex_);
  if (!retired_copies_.reserve(retired_copies_.count() + promised_copies_ + parked_copies_ + copies) ||
      !retired_queues_.reserve(retired_queues_.count() + promised_queues_ + parked_queues_ + queues)) [[unlikely]]
    return false;
  promised_copies_ += copies;
  promised_queues_ += queues;
  return true;
}

void QcomAicManage::unpromise(uint64_t copies, uint64_t queues) {
  kernel::ScopedMutex lock(mutex_);
  promised_copies_ -= copies;
  promised_queues_ -= queues;
}

void QcomAicManage::retire_queue(driver::DmaBuffer& queue) {
  if (!queue.valid()) return;
  kernel::ScopedMutex lock(mutex_);
  (void)retired_queues_.push_back(static_cast<driver::DmaBuffer&&>(queue));   // room reserved before the request was sent
}

void QcomAicManage::retire(List<Resource>& resources) {
  kernel::ScopedMutex lock(mutex_);
  for (Resource& r : resources) {
    // Room for every entry was reserved before the request was sent (reserve_retired), so these cannot fail.
    if (r.copy) (void)retired_copies_.push_back(static_cast<UniquePointer<QcomAicBufferObject>&&>(r.copy));
    if (r.queue.valid()) (void)retired_queues_.push_back(static_cast<driver::DmaBuffer&&>(r.queue));
  }
}

void QcomAicManage::drop_retired() {
  kernel::ScopedMutex lock(mutex_);
  parked_.clear();   // after a reset nothing is in progress any more
  parked_copies_ = 0;
  parked_queues_ = 0;
  retired_copies_.clear();
  retired_queues_.clear();
}

uint32_t QcomAicManage::retired() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(retired_copies_.count() + retired_queues_.count());
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// DMA pairs (10.2.5, 10.2.8)

bool QcomAicManage::build_pairs(const QcomAicBufferObject& copy, uint64_t from, uint64_t total, List<control::DmaPair>& out) {
  out.clear();
  uint64_t start = 0;
  for (const dbc::Segment& s : copy.segments()) {
    const uint64_t end = start + s.bytes;
    if (end > from && start < total) {
      const uint64_t first = from > start ? from : start;
      const uint64_t last = total < end ? total : end;
      if (!out.push_back(control::DmaPair{s.bus + (first - start), last - first})) [[unlikely]] return false;
    }
    start = end;
  }
  return true;
}

uint64_t QcomAicManage::pair_bytes(ArrayView<const control::DmaPair> pairs) {
  uint64_t total = 0;
  for (const control::DmaPair& p : pairs) total += p.bytes;
  return total;
}

void QcomAicManage::abort_dma(uint32_t handle, int32_t partition, uint32_t chunk) {
  // 10.2.8 step 5: count 0, tag 0, the same chunk ID.
  ByteBuffer message(allocator_), reply(allocator_);
  control::MessageWriter writer(message);
  if (writer.begin(handle, partition) && writer.add_dma(0, chunk, ArrayView<const control::DmaPair>())) (void)control_.request(writer, message, reply);
}

ManageStatus QcomAicManage::continue_dma(uint32_t handle, int32_t partition, uint32_t tag, const QcomAicBufferObject& copy, Continuation& c,
                                         ByteBuffer& message, ByteBuffer& reply) {
  List<control::DmaPair> pairs(allocator_);
  control::DmaContinuation cont{};
  while (continuation_of(reply.view(), &cont)) {
    if (cont.chunk_id != c.chunk || cont.transferred != c.described || c.described >= c.total) [[unlikely]] return ManageStatus::BadResponse;
    control::MessageWriter writer(message);
    bool encoded = writer.begin(handle, partition) && build_pairs(copy, c.described, c.total, pairs);
    uint64_t fit = encoded ? writer.dma_pairs_that_fit(control::kDmaReserveBytes) : 0;
    fit = fit < pairs.count() ? fit : pairs.count();
    encoded = encoded && fit > 0 && writer.add_dma(tag, c.chunk, pairs.view().first(fit));
    if (!encoded) [[unlikely]] {
      abort_dma(handle, partition, c.chunk);
      return ManageStatus::NoMemory;
    }
    c.described += pair_bytes(pairs.view().first(fit));
    const ManageStatus sent = from_control(control_.request(writer, message, reply));
    if (sent != ManageStatus::Ok) [[unlikely]] return sent;
  }
  return ManageStatus::Ok;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// MANAGE

ManageStatus QcomAicManage::install(uint32_t dbc_id, uint32_t handle, Resource& r) {
  // 10.2.5: wait until the DBC's previous owner has released it (its deactivate answer, possibly an orphan, frees it).
  const uint64_t start = time_.now_us();
  for (;;) {
    const DataStatus status = data_.install(dbc_id, handle, static_cast<driver::DmaBuffer&&>(r.queue), r.layout);
    if (status == DataStatus::Ok) return ManageStatus::Ok;
    if (status == DataStatus::NoMemory) [[unlikely]] return ManageStatus::NoMemory;
    if (status != DataStatus::Busy) [[unlikely]] return ManageStatus::BadResponse;
    if (time_.now_us() - start >= install_timeout_us_) [[unlikely]] return ManageStatus::Timeout;
    (void)mhi_.process_events();   // the orphaned deactivate arrives through the event pass
    time_.delay_us(kInstallPollUs);
  }
}

ManageStatus QcomAicManage::manage(uint32_t handle, ArrayView<const ManageTransaction> transactions, ByteBuffer& response, uint32_t* count,
                                   control::UserError* user_error) {
  response.clear();
  *count = 0;
  control::UserError rule = control::UserError::None;
  // 17 MANAGE rules, on the user layout the transactions stand for.
  uint64_t length = 0;
  if (transactions.empty() || transactions.size() > control::kUserMaxCount) [[unlikely]] rule = control::UserError::BadCount;
  for (const ManageTransaction& t : transactions) {
    if (rule != control::UserError::None) break;
    length += user_length(t);
    if (t.kind == ManageTransaction::Kind::Passthrough && t.bytes.size() % 8 != 0) [[unlikely]] rule = control::UserError::NotAligned;
    if ((t.kind == ManageTransaction::Kind::Dma && t.bytes.empty()) || (t.kind == ManageTransaction::Kind::Activate && t.queue_size == 0) ||
        (t.kind == ManageTransaction::Kind::Deactivate && t.dbc_id >= dbc::kCount)) [[unlikely]]
      rule = control::UserError::BadValue;
  }
  if (rule == control::UserError::None && length > control::kUserMaxBytes) [[unlikely]] rule = control::UserError::TooLong;
  if (user_error) *user_error = rule;
  if (rule != control::UserError::None) [[unlikely]] return ManageStatus::BadMessage;
  Client client;
  if (!find_client(handle, &client)) [[unlikely]] return ManageStatus::NoClient;
  if (control_.state() != DeviceState::Online) [[unlikely]] return ManageStatus::NoDevice;

  // What the transactions need: DMA copies, queue buffers, DBCs disabled for a deactivate.
  List<Resource> resources(allocator_);
  if (!resources.resize(transactions.size())) [[unlikely]] return ManageStatus::NoMemory;
  auto undo = [&] {
    for (uint64_t i = 0; i < transactions.size(); ++i)
      if (resources[i].disabled) data_.enable(transactions[i].dbc_id, handle);
  };
  ManageStatus status = ManageStatus::Ok;
  for (uint64_t i = 0; i < transactions.size() && status == ManageStatus::Ok; ++i) {
    const ManageTransaction& t = transactions[i];
    Resource& r = resources[i];
    if (t.kind == ManageTransaction::Kind::Dma) {
      r.copy = UniquePointer<QcomAicBufferObject>::make(allocator_, allocator_, handle);
      if (!r.copy || !r.copy->allocate(t.bytes.size()) || !r.copy->write(0, t.bytes)) [[unlikely]] status = ManageStatus::NoMemory;
      else r.copy->clean();
    } else if (t.kind == ManageTransaction::Kind::Activate) {
      const DataStatus d = data_.allocate_queue(t.queue_size, &r.queue, &r.layout);
      if (d == DataStatus::BadArgument) [[unlikely]] {
        if (user_error) *user_error = control::UserError::BadValue;   // a queue whose buffer would not fit 32 bits (9.3)
        status = ManageStatus::BadMessage;
      } else if (d != DataStatus::Ok) [[unlikely]] {
        status = ManageStatus::NoMemory;
      }
    } else if (t.kind == ManageTransaction::Kind::Deactivate) {
      // 10.2.5: not sent; the DBC is disabled here (no new submissions, the owner cleared).
      r.disabled = data_.disable(t.dbc_id, handle);
      if (!r.disabled) [[unlikely]] status = ManageStatus::NoPermission;
      else {
        kernel::ScopedMutex lock(mutex_);
        disabled_by_[t.dbc_id] = handle;
      }
    }
  }
  if (status != ManageStatus::Ok) [[unlikely]] {
    undo();
    return status;
  }

  // The wire message.
  ByteBuffer message(allocator_), reply(allocator_);
  control::MessageWriter writer(message);
  List<control::DmaPair> pairs(allocator_);
  Continuation cont;
  if (!writer.begin(handle, client.partition)) [[unlikely]] status = ManageStatus::NoMemory;
  for (uint64_t i = 0; i < transactions.size() && status == ManageStatus::Ok; ++i) {
    const ManageTransaction& t = transactions[i];
    Resource& r = resources[i];
    switch (t.kind) {
      case ManageTransaction::Kind::Passthrough:
        if (!writer.add_passthrough(t.bytes)) [[unlikely]] status = ManageStatus::TooLarge;
        break;
      case ManageTransaction::Kind::Dma: {
        if (!build_pairs(*r.copy, 0, t.bytes.size(), pairs)) [[unlikely]] {
          status = ManageStatus::NoMemory;
          break;
        }
        const uint64_t fit = writer.dma_pairs_that_fit(control::kDmaReserveBytes);
        if (pairs.count() <= fit) {
          if (!writer.add_dma(t.tag, 0, pairs.view())) [[unlikely]] status = ManageStatus::TooLarge;
          break;
        }
        // Not all pairs fit: send those that do under a chunk ID, the rest follows on the device's request (10.2.8). One per message.
        if (cont.index >= 0 || fit == 0) [[unlikely]] {
          status = ManageStatus::TooLarge;
          break;
        }
        cont.index = static_cast<int64_t>(i);
        cont.chunk = next_chunk(handle);
        cont.described = pair_bytes(pairs.view().first(fit));
        cont.total = t.bytes.size();
        if (!writer.add_dma(t.tag, cont.chunk, pairs.view().first(fit))) [[unlikely]] status = ManageStatus::TooLarge;
        break;
      }
      case ManageTransaction::Kind::Activate:
        if (!writer.add_activate(r.queue.bus(), r.queue.bus() + r.layout.response_offset, r.layout.elements, r.layout.elements,
                                 static_cast<uint32_t>(r.layout.bytes), t.options)) [[unlikely]]
          status = ManageStatus::TooLarge;
        break;
      case ManageTransaction::Kind::Deactivate: break;
      case ManageTransaction::Kind::Status:
        if (!writer.add_status()) [[unlikely]] status = ManageStatus::TooLarge;
        break;
    }
  }
  if (status != ManageStatus::Ok) [[unlikely]] {
    undo();
    return status;
  }

  // Room to keep this call's memory if the device may still use it afterwards: reserved now, so keeping it can never fail.
  uint64_t copies = 0, queues = 0;
  for (const ManageTransaction& tr : transactions) {
    copies += tr.kind == ManageTransaction::Kind::Dma;
    queues += tr.kind == ManageTransaction::Kind::Activate;
  }
  if (!reserve_retired(copies, queues)) [[unlikely]] {
    undo();
    return ManageStatus::NoMemory;
  }
  struct Promise {
    QcomAicManage& self;
    uint64_t copies, queues;
    ~Promise() { self.unpromise(copies, queues); }
  } promise{*this, copies, queues};

  ControlStatus sent = control_.request(writer, message, reply);
  if (sent == ControlStatus::Ok && cont.index >= 0) {
    status = continue_dma(handle, client.partition, transactions[static_cast<uint64_t>(cont.index)].tag, *resources[static_cast<uint64_t>(cont.index)].copy,
                          cont, message, reply);
    if (status != ManageStatus::Ok) [[unlikely]] {
      // The device may be in the middle of the transfer, and may still have assigned DBCs: keep what it could reach.
      retire(resources);
      return status;
    }
  }
  if (sent != ControlStatus::Ok) [[unlikely]] {
    if (sent == ControlStatus::Timeout || sent == ControlStatus::Pipe) {
      // The device has the request: the DBCs stay disabled (their answer may come as an orphan), and its memory is kept.
      retire(resources);
    } else {
      undo();   // nothing reached the device
    }
    return from_control(sent);
  }

  control::Header header;
  if (control::check_response(reply.view(), &header) != control::ResponseError::None) [[unlikely]] {
    retire(resources);
    return ManageStatus::BadResponse;
  }
  uint64_t next_activate = 0;
  bool in_progress = false;
  uint32_t transaction_id = 0;
  status = process_reply(handle, transactions, resources, &next_activate, reply.view(), response, count, &in_progress, &transaction_id);
  if (in_progress) {
    // 10.3.1: the device answered WORK_IN_PROGRESS. It may still read the DMA copies and use the queues: parked until the final answer.
    park(handle, transaction_id, transactions, resources, next_activate);
    return status;
  }
  settle(transactions, resources, next_activate);
  return status;
}

ManageStatus QcomAicManage::process_reply(uint32_t handle, ArrayView<const ManageTransaction> transactions, List<Resource>& resources,
                                          uint64_t* next_activate, ConstByteView reply, ByteBuffer& response, uint32_t* count,
                                          bool* in_progress, uint32_t* transaction_id) {
  // The response (10.2.5): passthrough and status answers copied in the user layout, activates installed, deactivates consumed.
  ManageStatus status = ManageStatus::Ok;
  control::Header header;
  if (control::check_response(reply, &header) != control::ResponseError::None) [[unlikely]] return ManageStatus::BadResponse;
  *count = header.count;
  control::TransactionReader reader(reply);
  control::Transaction t;
  auto keep = [&](ManageStatus s) { status = status == ManageStatus::Ok ? s : status; };
  auto copy_out = [&](const control::Transaction& tr) {
    if (response.size() + tr.whole.size() > control::kMaxResponseBytes) [[unlikely]] keep(ManageStatus::NoSpace);
    else if (!response.append(tr.whole)) [[unlikely]] keep(ManageStatus::NoMemory);
  };
  while (reader.next(&t)) {
    if (t.type == type_of(reg::Transaction::PassthroughFromDev)) {
      copy_out(t);
      // 10.3.1: WORK_IN_PROGRESS_RESP {type 63, transaction_id, 8 reserved bytes}.
      ByteReader in(t.whole);
      (void)in.skip(control::kTransactionHeaderBytes);
      const uint32_t command = in.le32(), id = in.le32();
      if (in.ok() && in.remaining() >= 8 && command == static_cast<uint32_t>(nnc::kNncCommandTypeWorkInProgressResp)) {
        *in_progress = true;
        *transaction_id = id;
      }
    } else if (t.type == type_of(reg::Transaction::ActivateFromDev)) {
      control::ActivateResponse a{};
      uint64_t& next = *next_activate;
      while (next < transactions.size() && transactions[next].kind != ManageTransaction::Kind::Activate) ++next;
      if (!control::decode_activate(t, &a) || next >= transactions.size()) [[unlikely]] {
        keep(ManageStatus::BadResponse);
        continue;
      }
      Resource& r = resources[next++];
      copy_out(t);
      if (a.dbc_id >= dbc::kCount) [[unlikely]] {
        keep(ManageStatus::NoDevice);
      } else if (a.status != 0) [[unlikely]] {
        keep(ManageStatus::Cancelled);
      } else {
        const ManageStatus installed = install(a.dbc_id, handle, r);
        if (installed != ManageStatus::Ok) [[unlikely]] {
          keep(installed);
          retire_queue(r.queue);   // the device has the DBC and this queue's address: never freed while it may use it
        }
      }
    } else if (t.type == type_of(reg::Transaction::DeactivateFromDev)) {
      control::DeactivateResponse d{};
      if (!control::decode_deactivate(t, &d) || d.dbc_id >= dbc::kCount) [[unlikely]] {
        keep(ManageStatus::BadResponse);
        continue;
      }
      if (d.status == 0) {
        data_.release(d.dbc_id, QcomAicDataPath::Reason::Released);
      } else {
        data_.enable(d.dbc_id, handle);   // refused: the DBC is the client's again
        keep(ManageStatus::Cancelled);
      }
      for (uint64_t i = 0; i < transactions.size(); ++i)
        if (transactions[i].kind == ManageTransaction::Kind::Deactivate && transactions[i].dbc_id == d.dbc_id) resources[i].disabled = false;
    } else if (t.type == type_of(reg::Transaction::StatusFromDev)) {
      control::StatusResponse st{};
      if (!control::decode_status(t, &st)) [[unlikely]] {
        keep(ManageStatus::BadResponse);
        continue;
      }
      copy_out(t);
      if (st.status != 0) [[unlikely]] keep(ManageStatus::Cancelled);
    } else {
      keep(ManageStatus::BadResponse);   // nothing else answers a MANAGE message
    }
  }
  return status;
}

void QcomAicManage::settle(ArrayView<const ManageTransaction> transactions, List<Resource>& resources, uint64_t next_activate) {
  // The final answer arrived: the DMA copies are no longer read and are freed with `resources`. A queue buffer the device was given but never
  // answered for may still be taken into use by it: retired, not freed. Queues the device refused are freed.
  for (uint64_t i = next_activate; i < transactions.size(); ++i)
    if (transactions[i].kind == ManageTransaction::Kind::Activate) retire_queue(resources[i].queue);
}

void QcomAicManage::park(uint32_t handle, uint32_t transaction_id, ArrayView<const ManageTransaction> transactions, List<Resource>& resources,
                         uint64_t next_activate) {
  uint64_t copies = 0, queues = 0;
  for (const Resource& r : resources) {
    copies += r.copy ? 1 : 0;
    queues += r.queue.valid() ? 1 : 0;
  }
  UniquePointer<Parked> parked = UniquePointer<Parked>::make(allocator_, allocator_);
  bool made = parked && parked->transactions.reserve(transactions.size()) && parked->resources.reserve(resources.count());
  if (made) {
    parked->handle = handle;
    parked->transaction = transaction_id;
    parked->next_activate = next_activate;
    parked->copies = copies;
    parked->queues = queues;
    for (const ManageTransaction& t : transactions) {
      ManageTransaction kept = t;
      kept.bytes = ConstByteView();   // the caller's bytes are not kept: only what the answer is matched against
      (void)parked->transactions.push_back(kept);
    }
    for (Resource& r : resources) (void)parked->resources.push_back(static_cast<Resource&&>(r));
  }
  kernel::ScopedMutex lock(mutex_);
  // The parked entry keeps the room this call reserved in the retired lists (its promise moves to parked_*), so retiring it later cannot fail.
  made = made && parked_.count() < kMaxParked && parked_.push_back(static_cast<UniquePointer<Parked>&&>(parked));
  if (!made) [[unlikely]] {
    for (Resource& r : resources) {
      if (r.copy) (void)retired_copies_.push_back(static_cast<UniquePointer<QcomAicBufferObject>&&>(r.copy));
      if (r.queue.valid()) (void)retired_queues_.push_back(static_cast<driver::DmaBuffer&&>(r.queue));
    }
    if (parked) {
      for (Resource& r : parked->resources) {
        if (r.copy) (void)retired_copies_.push_back(static_cast<UniquePointer<QcomAicBufferObject>&&>(r.copy));
        if (r.queue.valid()) (void)retired_queues_.push_back(static_cast<driver::DmaBuffer&&>(r.queue));
      }
    }
    return;
  }
  parked_copies_ += copies;
  parked_queues_ += queues;
}

UniquePointer<QcomAicManage::Parked> QcomAicManage::take_parked(uint32_t handle, uint32_t transaction_id) {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < parked_.count(); ++i) {
    if (parked_[i]->handle == handle && parked_[i]->transaction == transaction_id) {
      UniquePointer<Parked> taken = static_cast<UniquePointer<Parked>&&>(parked_[i]);
      (void)parked_.remove_at(i);
      return taken;
    }
  }
  return UniquePointer<Parked>();
}

void QcomAicManage::retire_parked(Parked& parked) {
  // Under mutex_. The room was kept for these since they were parked.
  for (Resource& r : parked.resources) {
    if (r.copy) (void)retired_copies_.push_back(static_cast<UniquePointer<QcomAicBufferObject>&&>(r.copy));
    if (r.queue.valid()) (void)retired_queues_.push_back(static_cast<driver::DmaBuffer&&>(r.queue));
  }
  parked_copies_ -= parked.copies;
  parked_queues_ -= parked.queues;
}

ManageStatus QcomAicManage::progress(uint32_t handle, uint32_t transaction_id, ByteBuffer& response, uint32_t* count) {
  response.clear();
  *count = 0;
  Client client;
  if (!find_client(handle, &client)) [[unlikely]] return ManageStatus::NoClient;
  if (control_.state() != DeviceState::Online) [[unlikely]] return ManageStatus::NoDevice;
  // 10.3.1 step 3: PROGRESS_CHECK_REQ {type 64, transaction_id}, a control message of its own.
  uint8_t command[nnc::NncCmdProgressCheckRequest::kStructBytes] = {};
  ByteWriter out(ByteView(command, sizeof(command)));
  out.le32(static_cast<uint32_t>(nnc::kNncCommandTypeProgressCheckReq));
  out.le32(transaction_id);
  ByteBuffer message(allocator_), reply(allocator_);
  control::MessageWriter writer(message);
  if (!writer.begin(handle, client.partition) || !writer.add_passthrough(ConstByteView(command, sizeof(command)))) [[unlikely]]
    return ManageStatus::NoMemory;
  UniquePointer<Parked> parked = take_parked(handle, transaction_id);
  auto put_back = [&] {
    if (!parked) return;
    kernel::ScopedMutex lock(mutex_);
    // remove_at kept the list's capacity, so this push only fails when another call parked in the meantime: then the memory is retired.
    if (parked_.count() >= kMaxParked || !parked_.push_back(static_cast<UniquePointer<Parked>&&>(parked))) [[unlikely]] {
      retire_parked(*parked);
      parked = UniquePointer<Parked>();
    }
  };
  const ControlStatus sent = control_.request(writer, message, reply);
  if (sent != ControlStatus::Ok) [[unlikely]] {
    put_back();   // still in progress as far as the host knows: the caller may check again or abandon it
    return from_control(sent);
  }
  List<ManageTransaction> none_t(allocator_);
  List<Resource> none_r(allocator_);
  List<ManageTransaction>& transactions = parked ? parked->transactions : none_t;
  List<Resource>& resources = parked ? parked->resources : none_r;
  uint64_t next_activate = parked ? parked->next_activate : 0;
  bool in_progress = false;
  uint32_t next_id = 0;
  const ManageStatus status =
      process_reply(handle, transactions.view(), resources, &next_activate, reply.view(), response, count, &in_progress, &next_id);
  if (status == ManageStatus::BadResponse && response.size() == 0) [[unlikely]] {
    put_back();
    return status;
  }
  if (in_progress) {
    if (parked) {
      parked->transaction = next_id;
      parked->next_activate = next_activate;
    }
    put_back();
    return status;
  }
  if (parked) {
    settle(transactions.view(), resources, next_activate);
    kernel::ScopedMutex lock(mutex_);
    parked_copies_ -= parked->copies;
    parked_queues_ -= parked->queues;
  }
  return status;
}

void QcomAicManage::abandon(uint32_t handle, uint32_t transaction_id) {
  UniquePointer<Parked> parked = take_parked(handle, transaction_id);
  if (!parked) return;
  kernel::ScopedMutex lock(mutex_);
  retire_parked(*parked);   // the device may still finish the work and use the memory
}

uint32_t QcomAicManage::parked() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(parked_.count());
}

}  // namespace hardware::qcom_aic
