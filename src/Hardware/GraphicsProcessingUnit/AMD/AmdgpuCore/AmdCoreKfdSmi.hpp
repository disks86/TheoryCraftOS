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

// The KFD system-management events of one KFD node (docs/Hardware/AMD/AmdgpuCore.md 17.2.7, SMI_EVENTS; AmdgpuCore.Kfd.md
// `kfd_smi_event`). SMI_EVENTS opens a client and returns an anonymous file descriptor for it. Writing at least 8 bytes to that file
// sets the client's 64-bit event mask (bit `event - 1`; a new mask replaces the old one). Each event is one text line, at most
// KFD_SMI_EVENT_MSG_SIZE - 1 (95) bytes: the event number in hexadecimal, a space, then the event's fields in the layout of the
// KFD_EVENT_FMT_* lines of the Linux UAPI (see the status file's gaps). A line goes into every client that selected the event and may
// see the process: events of no process (GPU reset, thermal throttling) reach every client, a process's events reach the clients that
// process opened, and the clients of others only when they set the ALL_PROCESS bit (63) and were opened with CAP_SYS_ADMIN. A client
// keeps up to 8192 bytes; a line that does not fit whole is dropped. A read returns at most the bytes waiting (and at most 8192), or
// EAGAIN when there are none; poll reports readable while any are waiting.
//
// Locking: one kernel::Mutex guards the clients; events are posted from thread context (the KFD interrupt worker, the SVM and queue
// paths), never from an interrupt handler. The reader copies the bytes out under the lock into its own buffer.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kKfdSmiFifoBytes = 8192;   // KFD_MAX_KFIFO_SIZE: a client's buffer and the largest read
inline constexpr uint32_t kKfdSmiTaskNameChars = 15; // TASK_COMM_LEN - 1
inline constexpr uint32_t kKfdSmiResetCauseChars = 63;
// The mask bit of an event (KFD_SMI_EVENT_MASK_FROM_INDEX); 0 for event 0 and events above 64.
constexpr uint64_t kfd_smi_event_mask(uint32_t event) { return event - 1u < 64u ? 1ull << (event - 1u) : 0; }

// One event line, at most kKfdSmiEventMsgSize - 1 bytes (longer text is cut there, as the reference's scnprintf cuts it).
struct KfdSmiLine {
  char text[uapi::kfd::kKfdSmiEventMsgSize];
  uint32_t length = 0;
  StringView view() const { return StringView(text, length); }
};

// The lines of every event (the number and a space included). `ns` is a CLOCK_BOOTTIME time in nanoseconds (the page-fault start
// its fault's timestamp); `pid` the process ID in its own namespace; `node` the KFD node's index.
KfdSmiLine kfd_smi_line_gpu_reset(bool post_reset, uint32_t reset_seq_num, StringView cause);
KfdSmiLine kfd_smi_line_thermal_throttle(uint64_t bitmask, uint64_t counter);
KfdSmiLine kfd_smi_line_vm_fault(uint32_t pid, StringView task_name);
KfdSmiLine kfd_smi_line_page_fault_start(int64_t ns, int32_t pid, uint64_t address, uint32_t node, bool write_fault);
KfdSmiLine kfd_smi_line_page_fault_end(int64_t ns, int32_t pid, uint64_t address, uint32_t node, bool migrated);
KfdSmiLine kfd_smi_line_migrate_start(int64_t ns, int32_t pid, uint64_t start, uint64_t end, uint32_t from, uint32_t to,
                                      uint32_t prefetch_loc, uint32_t preferred_loc, uint32_t trigger);
KfdSmiLine kfd_smi_line_migrate_end(int64_t ns, int32_t pid, uint64_t start, uint64_t end, uint32_t from, uint32_t to,
                                    uint32_t trigger, int32_t error_code);
KfdSmiLine kfd_smi_line_queue_eviction(int64_t ns, int32_t pid, uint32_t node, uint32_t trigger);
KfdSmiLine kfd_smi_line_queue_restore(int64_t ns, int32_t pid, uint32_t node, bool rescheduled);
// `last`: the last byte of the range (the size printed is last - address + 1).
KfdSmiLine kfd_smi_line_unmap_from_gpu(int64_t ns, int32_t pid, uint64_t address, uint64_t last, uint32_t node, uint32_t trigger);
KfdSmiLine kfd_smi_line_process(bool start, uint32_t pid, StringView task_name);

// The task an event is about: `tgid` is its global thread-group ID (0: no process; every client sees the event), `pid` the ID it
// is printed with.
struct KfdSmiTask {
  uint32_t tgid = 0;
  int32_t pid = 0;
};

class AmdCoreKfdSmi {
 public:
  // `node`: the KFD node's index, printed in the events that name it.
  AmdCoreKfdSmi(allocators::IAllocator& allocator, uint32_t node);
  AmdCoreKfdSmi(const AmdCoreKfdSmi&) = delete;
  AmdCoreKfdSmi& operator=(const AmdCoreKfdSmi&) = delete;

  // A new client of the process `tgid`, its mask 0. `privileged`: the opener has CAP_SYS_ADMIN. Empty when out of memory.
  [[nodiscard]] Optional<uint64_t> open(uint32_t tgid, bool privileged);
  // Closing the file. False for an unknown client.
  [[nodiscard]] bool release(uint64_t client);
  // write(): kEfault for fewer than 8 bytes, kEbadf for an unknown client, otherwise 8 (the mask is the first 8 bytes, little-endian).
  [[nodiscard]] int64_t write(uint64_t client, ConstByteView bytes);
  // read(): the bytes copied into `out` (at most kKfdSmiFifoBytes), kEagain when none are waiting, kEbadf for an unknown client.
  [[nodiscard]] int64_t read(uint64_t client, ByteView out);
  // poll(): bytes are waiting.
  bool readable(uint64_t client) const;
  [[nodiscard]] Optional<uint64_t> mask(uint64_t client) const;
  uint32_t client_count() const;

  // The events (17.2.7). GPU pre-reset counts the reset (the number both lines print).
  void gpu_reset(bool post_reset, StringView cause);
  void thermal_throttle(uint64_t bitmask, uint64_t counter);
  // A VM fault of a user process (`task.pid` 0: a kernel retry fault, not reported).
  void vm_fault(KfdSmiTask task, StringView task_name);
  void page_fault_start(KfdSmiTask task, int64_t fault_ns, uint64_t address, bool write_fault);
  void page_fault_end(KfdSmiTask task, int64_t ns, uint64_t address, bool migrated);
  void migrate_start(KfdSmiTask task, int64_t ns, uint64_t start, uint64_t end, uint32_t from, uint32_t to, uint32_t prefetch_loc,
                     uint32_t preferred_loc, uint32_t trigger);
  void migrate_end(KfdSmiTask task, int64_t ns, uint64_t start, uint64_t end, uint32_t from, uint32_t to, uint32_t trigger,
                   int32_t error_code);
  void queue_eviction(KfdSmiTask task, int64_t ns, uint32_t trigger);
  void queue_restore(KfdSmiTask task, int64_t ns, bool rescheduled);
  void unmap_from_gpu(KfdSmiTask task, int64_t ns, uint64_t address, uint64_t last, uint32_t trigger);
  void process(KfdSmiTask task, bool start, StringView task_name);
  uint32_t reset_seq_num() const;

 private:
  struct Client {
    explicit Client(allocators::IAllocator& allocator) : fifo(allocator) {}
    ByteBuffer fifo;    // kKfdSmiFifoBytes, used as a ring
    uint64_t id = 0;
    uint64_t events = 0;
    uint32_t head = 0;  // first waiting byte
    uint32_t used = 0;  // waiting bytes
    uint32_t tgid = 0;
    bool privileged = false;
  };
  Client* find(uint64_t id);
  const Client* find(uint64_t id) const;
  static bool sees(const Client& client, uint32_t tgid, uint32_t event);
  void post(uint32_t tgid, uint32_t event, const KfdSmiLine& line);

  allocators::IAllocator& allocator_;
  uint32_t node_;
  uint32_t reset_seq_num_ = 0;
  uint64_t next_id_ = 1;
  mutable kernel::Mutex lock_;
  Hive<Client> clients_;
};

// SMI_EVENTS (kfd_ioctl_smi_events_args): the process's node of `gpuid` (kEinval when the process has none), a client for the
// calling process, and its anonymous file; `anon_fd` written back. The client is closed again when no descriptor could be had.
class IKfdSmiFiles {
 public:
  // The node of a GPU of the calling process; nullptr when the process has no such GPU.
  virtual AmdCoreKfdSmi* node(uint32_t gpu_id) = 0;
  // A new descriptor for the client's file (read, write, poll, release go to the node); the descriptor or a negative errno.
  [[nodiscard]] virtual int install(AmdCoreKfdSmi& node, uint64_t client) = 0;

 protected:
  constexpr IKfdSmiFiles() = default;
  ~IKfdSmiFiles() = default;
};
[[nodiscard]] int kfd_ioctl_smi_events(ByteView args, IKfdSmiFiles& files, uint32_t tgid, bool privileged);

}  // namespace hardware::amd_core
