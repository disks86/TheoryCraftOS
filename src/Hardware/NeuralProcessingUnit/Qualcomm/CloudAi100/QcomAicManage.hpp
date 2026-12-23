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

// The MANAGE path and the clients of the control protocol (docs/Hardware/Qualcomm/CloudAi100.md 10.2.4, 10.2.5, 10.2.7, 10.2.8, 10.2.9, 10.3.3,
// 17): a client's transactions (passthrough, DMA transfer, activate, deactivate, status) turned into one wire message and its response back in the
// user layout; DMA data described as {bus address, length} pairs with 1 KiB of the message kept free, and continued over several messages when the
// pairs do not fit (or aborted); the DBC handed to the client on an activate response, released on a deactivate response (or an orphaned one);
// TERMINATE when a client closes; partitions validated with VALIDATE_PARTITION and carried in every message of their client.
//
// In-kernel clients have no user virtual addresses: a DMA transaction names the bytes to send as a view, and they are copied into device memory
// built like a buffer object (largest blocks first, one pair per block) for the duration of the call; that copy stands in for the pages Linux pins.
//
// Memory the device may still use is never freed early: when a request times out or its response fails its CRC, the DMA copies and the queue
// buffers of that call are kept (retired) until drop_retired(), which the device object calls once the card was reset.
//
// Long-running commands (10.3.1): when a passthrough answer is WORK_IN_PROGRESS_RESP, the call's DMA copies and queue buffers are parked under
// (client, transaction ID) instead of being freed, because the card may still read them; progress() sends PROGRESS_CHECK as a control message of
// its own and matches the answer against the parked call (an ACTIVATE_FROM_DEV in the final answer installs the parked queue). The final answer
// frees the copies; abandon() and close_client() retire them until drop_retired().
//
// Threads: any number of manage() calls at once (the control channel takes up to 8 in flight). mutex_ guards the client table and the retired
// lists; it is never held while a request is in flight.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBufferObject.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControl.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNnc.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::qcom_aic {

enum class ManageStatus : uint8_t {
  Ok,
  NoDevice,          // not ONLINE; an activate response with a DBC number of 16 or more
  NoMemory,
  BadMessage,        // the transactions break a rule of 17 (user_error says which)
  NoClient,          // the handle is not an open client
  NoPermission,      // a deactivate of a DBC the client does not own
  Cancelled,         // the device refused: a nonzero activate, deactivate or status status (the response is still returned)
  TooLarge,          // the request does not fit 64 KiB (two DMA transfers that need continuing, or what follows one does not fit the reserve)
  NoSpace,           // the response transactions exceed 4 KiB
  Timeout,
  Pipe,              // a response failed its CRC (10.2.3)
  BadResponse,       // a transaction the host did not ask for, a continuation that does not match (10.2.8), a validation without an answer
  TryAgain,          // the control channel is busy (every request slot in use, or the transmit ring stayed full)
  TooManyClients,
  InvalidPartition,  // VALIDATE_PARTITION answered with a nonzero status (10.3.3)
};
const char* manage_status_name(ManageStatus status);

struct ManageTransaction {
  enum class Kind : uint8_t { Passthrough, Dma, Activate, Deactivate, Status };
  Kind kind = Kind::Status;
  ConstByteView bytes;        // Passthrough: the NNC command (a multiple of 8 bytes); Dma: the data to transfer (not empty)
  uint32_t tag = 0;           // Dma
  uint32_t queue_size = 0;    // Activate: elements of each queue (not 0)
  uint32_t options = 0;       // Activate: passed through (bit 16's meaning is not documented, 19)
  uint32_t dbc_id = 0;        // Deactivate

  static ManageTransaction passthrough(ConstByteView command) { return ManageTransaction{Kind::Passthrough, command}; }
  static ManageTransaction dma(uint32_t tag, ConstByteView data) { return ManageTransaction{Kind::Dma, data, tag}; }
  static ManageTransaction activate(uint32_t queue_size, uint32_t options = 0) { return ManageTransaction{Kind::Activate, {}, 0, queue_size, options}; }
  static ManageTransaction deactivate(uint32_t dbc_id) { return ManageTransaction{Kind::Deactivate, {}, 0, 0, 0, dbc_id}; }
  static ManageTransaction status() { return ManageTransaction{}; }
};

class QcomAicManage final : public IQcomAicControlEvents {
 public:
  static constexpr uint32_t kMaxClients = 64;
  static constexpr uint64_t kInstallPollUs = 1'000;
  static constexpr uint32_t kMaxParked = 32;   // long-running calls waiting for their final answer, over all clients

  QcomAicManage(QcomAicControl& control, QcomAicDataPath& data, QcomAicMhi& mhi, driver::ITimeSource& time, allocators::IAllocator& allocator,
                uint64_t install_timeout_us = kControlResponseTimeoutUs);
  QcomAicManage(const QcomAicManage&) = delete;
  QcomAicManage& operator=(const QcomAicManage&) = delete;

  // 17: opening needs ONLINE; the handle comes from a counter that starts at 0. A partition other than -1 is validated first (10.3.3) and then
  // carried in every message of the client.
  [[nodiscard]] ManageStatus open_client(int32_t partition, uint32_t* handle);
  // 10.2.9: TERMINATE (while ONLINE; its answer is waited for and ignored), then every DBC still assigned to the client and its BOs released.
  void close_client(uint32_t handle);
  // 10.2.4 / 17 MANAGE. On return `response` holds the response transactions in the user layout (types 3, 8, 14; DEACTIVATE_FROM_DEV consumed),
  // `count` the device's transaction count (which includes the consumed deactivates). Cancelled still returns the response.
  [[nodiscard]] ManageStatus manage(uint32_t handle, ArrayView<const ManageTransaction> transactions, ByteBuffer& response, uint32_t* count,
                                    control::UserError* user_error = nullptr);

  // 10.3.1: one PROGRESS_CHECK for the parked call (or for a transaction ID the host knows of no call for). The answer comes back as from
  // manage(); while it is WORK_IN_PROGRESS again (possibly under a new transaction ID, taken over) the call stays parked. A failed request leaves
  // it parked.
  [[nodiscard]] ManageStatus progress(uint32_t handle, uint32_t transaction_id, ByteBuffer& response, uint32_t* count);
  // Gives the client back a DBC that one of its deactivate transactions disabled when the firmware refused the deactivate command (so no
  // DEACTIVATE_FROM_DEV will release it). Nothing happens if the DBC was released or given to another client since.
  void reclaim(uint32_t handle, uint32_t dbc_id);
  // Gives up waiting for a parked call: its memory is retired (the card may still finish the work).
  void abandon(uint32_t handle, uint32_t transaction_id);
  uint32_t parked();

  // 10.2.7: an orphaned DEACTIVATE_FROM_DEV with status 0 frees its DBC.
  void on_orphan_deactivate(uint32_t dbc_id) override;
  // After a SoC reset or SYS_ERR (the card no longer reads or writes host memory): frees what timed-out calls left behind.
  void drop_retired();
  uint32_t retired();
  uint32_t clients();
  bool client_open(uint32_t handle);

 private:
  struct Client {
    bool used = false;
    uint32_t handle = 0;
    int32_t partition = control::kNoPartition;
    uint32_t next_chunk = 0;
  };
  struct Resource {
    UniquePointer<QcomAicBufferObject> copy;   // Dma
    driver::DmaBuffer queue;                   // Activate
    dbc::QueueLayout layout;
    bool disabled = false;                     // Deactivate: the DBC was disabled for this call
  };
  struct Continuation {
    int64_t index = -1;        // the DMA transaction being continued
    uint32_t chunk = 0;
    uint64_t described = 0;    // bytes described so far
    uint64_t total = 0;
  };

  struct Parked {
    uint32_t handle = 0, transaction = 0;
    uint64_t next_activate = 0;     // the first activate transaction not answered yet
    uint64_t copies = 0, queues = 0;
    List<ManageTransaction> transactions;   // without their bytes
    List<Resource> resources;
    explicit Parked(allocators::IAllocator& a) : transactions(a), resources(a) {}
  };

  [[nodiscard]] bool find_client(uint32_t handle, Client* out);
  // Walks a checked reply against `transactions` (activates from `*next_activate` on): copies answers out, installs DBCs, consumes deactivates.
  // `*in_progress` / `*transaction_id` report a WORK_IN_PROGRESS answer.
  ManageStatus process_reply(uint32_t handle, ArrayView<const ManageTransaction> transactions, List<Resource>& resources, uint64_t* next_activate,
                             ConstByteView reply, ByteBuffer& response, uint32_t* count, bool* in_progress, uint32_t* transaction_id);
  void settle(ArrayView<const ManageTransaction> transactions, List<Resource>& resources, uint64_t next_activate);
  void park(uint32_t handle, uint32_t transaction_id, ArrayView<const ManageTransaction> transactions, List<Resource>& resources,
            uint64_t next_activate);
  UniquePointer<Parked> take_parked(uint32_t handle, uint32_t transaction_id);
  void retire_parked(Parked& parked);
  uint32_t next_chunk(uint32_t handle);
  // The {bus address, length} pairs of bytes [from, total) of `copy`, one per block.
  [[nodiscard]] static bool build_pairs(const QcomAicBufferObject& copy, uint64_t from, uint64_t total, List<control::DmaPair>& out);
  static uint64_t pair_bytes(ArrayView<const control::DmaPair> pairs);
  // 10.2.8 steps 2-5: while the reply is a DMA_XFER_CONT for `c`, the next pairs; `reply` ends as the real response.
  [[nodiscard]] ManageStatus continue_dma(uint32_t handle, int32_t partition, uint32_t tag, const QcomAicBufferObject& copy, Continuation& c,
                                          ByteBuffer& message, ByteBuffer& reply);
  void abort_dma(uint32_t handle, int32_t partition, uint32_t chunk);
  [[nodiscard]] ManageStatus install(uint32_t dbc_id, uint32_t handle, Resource& r);
  [[nodiscard]] bool reserve_retired(uint64_t copies, uint64_t queues);
  void unpromise(uint64_t copies, uint64_t queues);
  void retire(List<Resource>& resources);
  void retire_queue(driver::DmaBuffer& queue);
  static ManageStatus from_control(ControlStatus status);

  QcomAicControl& control_;
  QcomAicDataPath& data_;
  QcomAicMhi& mhi_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const uint64_t install_timeout_us_;
  kernel::Mutex mutex_;
  Client clients_[kMaxClients];
  uint32_t next_handle_ = 0;
  List<UniquePointer<QcomAicBufferObject>> retired_copies_;
  List<driver::DmaBuffer> retired_queues_;
  uint64_t promised_copies_ = 0, promised_queues_ = 0;
  List<UniquePointer<Parked>> parked_;
  int64_t disabled_by_[dbc::kCount];   // the client whose deactivate transaction disabled the DBC last (-1: none)
  uint64_t parked_copies_ = 0, parked_queues_ = 0;   // room the parked calls keep in the retired lists   // room the calls in flight may still need in the retired lists
};

}  // namespace hardware::qcom_aic
