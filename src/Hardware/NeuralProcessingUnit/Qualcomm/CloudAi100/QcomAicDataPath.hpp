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

// The data path of the card (docs/Hardware/Qualcomm/CloudAi100.md 5.5, 6.4, 9.2, 9.3, 10.4-10.7, 14.3, 14.4, 15.4 DBC states, 16.3-16.5, 17): the 16
// DMA Bridge Channels, their queue buffers and owners, buffer objects and their slices, submission (whole and partial), completion from the
// response queue, WAIT and the statistics. The calls are the in-kernel form of the accel ioctls of section 17 (CREATE_BO, ATTACH_SLICE_BO,
// EXECUTE_BO, PARTIAL_EXECUTE_BO, WAIT_BO, PERF_STATS_BO, DETACH_SLICE_BO); a client is the process handle of the control protocol (10.2.1).
//
// Interrupts. The card runs in single-vector mode (gap G-MSI17): vector 0 is shared by MHI and every DBC and is never masked here (16.4), so the
// 14.3 re-enable race of the 17-vector mode does not arise. interrupt() is the DBC half of the fast routine (register reads and atomics only);
// service() is the thread half. Without an interrupt, poll() is the 14.4 polled path, and every wait() also drains its DBC itself between delays,
// so completions are seen with and without an interrupt thread (the contract's "every unit must be able to poll").
//
// Locks, always in this order and never held while waiting:
//   Dbc::request_mutex   one DBC's REQHP/REQTP and request queue (6.4);
//   Dbc::response_mutex  one DBC's response consumer (RSPHP is written only by it, 6.4);
//   mutex_               every owner, state and buffer-object field.
// Releasing a DBC takes all three, so its queue memory is never freed under a submitter or the consumer.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBufferObject.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDbcFormat.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicPci.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::qcom_aic {

enum class DataStatus : uint8_t {
  Ok,
  NoDevice,       // not ONLINE, the link is down (a DBC register read all-ones), or the DBC's queue registers are out of range
  NoMemory,
  BadArgument,    // a bad DBC number, direction, count, handle, a BO not sliced / bound to another DBC / already queued / already sliced
  BadSlice,       // a slice broke 10.6 step 1 (slice_error() says which rule)
  NoPermission,   // the DBC is not the caller's, or it lost its owner (deactivate, reset) while the BO waited
  Pipe,           // the DBC is under subsystem restart (15.4)
  NoSpace,        // the BO's requests can never fit the queue (more than queue size - 1, 10.6)
  TryAgain,       // the queue has no room now (10.7 step 2)
  Busy,           // the BO is queued (detach, free); the DBC still has an owner or queue memory (install)
  Timeout,
  Failed,         // a response of the BO carried a nonzero status (16.3: reported, not ignored)
};
const char* data_status_name(DataStatus status);

// 15.4 per-DBC states (also what the status tools show).
enum class DbcState : uint8_t { Idle = 0, Assigned = 1, BeforeShutdown = 2, AfterShutdown = 3, BeforePowerUp = 4, AfterPowerUp = 5 };
const char* dbc_state_name(DbcState state);

struct ExecuteEntry {   // qaic_execute_entry / qaic_partial_execute_entry (17)
  QcomAicBufferObject* bo = nullptr;
  uint64_t resize = 0;   // partial submission only: bytes to send, 0 none
};
struct PerfEntry {      // qaic_perf_stats_entry (17)
  QcomAicBufferObject* bo = nullptr;   // in
  uint32_t queue_level_before = 0, elements = 0, submit_latency_us = 0, device_latency_us = 0;
};

class QcomAicDataPath {
 public:
  static constexpr uint32_t kMaxResponsesPerRound = 128;   // 14.3 thread step 3
  static constexpr uint32_t kLingerRounds = 10;            // 14.3 thread step 2: looks for more responses before going back to sleep
  static constexpr uint64_t kLingerUs = 100;
  static constexpr uint64_t kPollUs = kDatapathPollIntervalUs;     // 6.5: 100 us
  static constexpr uint32_t kDefaultWaitMs = 5000;         // 6.5

  struct Stats {
    uint32_t responses = 0;
    uint32_t unmatched_responses = 0;   // a req_id no in-flight BO of the DBC carries
    uint32_t failed_responses = 0;      // nonzero status (16.3)
    uint32_t bad_pointers = 0;          // RSPTP/REQHP outside the queue: the round stopped
    uint32_t link_down = 0;
  };

  // `dbc_bar` is the whole DBC BAR (the windows at 0x20000 + i * 0x1000, 5.5). `polled` is the datapath_polling mode (14.4).
  QcomAicDataPath(driver::IRegisterSpace& dbc_bar, driver::ITimeSource& time, allocators::IAllocator& allocator, bool polled = false);
  QcomAicDataPath(const QcomAicDataPath&) = delete;
  QcomAicDataPath& operator=(const QcomAicDataPath&) = delete;
  ~QcomAicDataPath();

  // ONLINE gate (17: every call needs the device ONLINE). Going offline does not release anything: release_all() does.
  void set_online(bool online) { __atomic_store_n(&online_, online, __ATOMIC_RELEASE); }
  bool online() const { return __atomic_load_n(&online_, __ATOMIC_ACQUIRE); }

  // --- DBC life cycle (driven by the control layer: activate, deactivate, terminate, SYS_ERR, SSR)
  // 9.3: allocates the queue buffer for `elements`. The caller hands it to the device in ACTIVATE_TO_DEV, then to install().
  [[nodiscard]] DataStatus allocate_queue(uint32_t elements, driver::DmaBuffer* queue, dbc::QueueLayout* layout);
  // 10.2.5 activate response: Busy while the DBC still has an owner or queue memory (the previous owner has not released it); otherwise it takes the
  // buffer, assigns the DBC to `client` and marks it ASSIGNED.
  [[nodiscard]] DataStatus install(uint32_t dbc_id, uint32_t client, driver::DmaBuffer&& queue, const dbc::QueueLayout& layout);
  // 10.2.5 deactivate: no new submissions, the owner cleared (the queue stays until the device answers). False if `client` does not own it.
  [[nodiscard]] bool disable(uint32_t dbc_id, uint32_t client);
  // A deactivate the device refused: the DBC is given back to `client`.
  void enable(uint32_t dbc_id, uint32_t client);
  // Frees the queue buffer, wakes the waiters of its BOs (they fail with the reason's status), clears the owner, detaches every BO bound to it,
  // and marks it IDLE (15.3 step 1, 10.2.7, 10.2.9).
  enum class Reason : uint8_t { Released, Ssr, Offline };
  void release(uint32_t dbc_id, Reason reason = Reason::Released);
  void release_all(Reason reason);
  // 10.2.9: releases every DBC still assigned to `client`, then frees its BOs.
  void release_client(uint32_t client);
  // 15.4: the SSR state of a DBC. BEFORE_SHUTDOWN marks it under SSR (calls on it fail with Pipe) and releases it; AFTER_POWER_UP leaves SSR and
  // sets it IDLE; the others only set the state.
  void set_ssr_state(uint32_t dbc_id, DbcState state);
  DbcState state(uint32_t dbc_id);
  bool owned_by(uint32_t dbc_id, uint32_t client);
  bool has_queue(uint32_t dbc_id);
  bool under_ssr(uint32_t dbc_id);
  bool busy();   // 15.5: an assigned DBC has submissions in flight

  // --- 17: buffer objects
  [[nodiscard]] DataStatus create_bo(uint32_t client, uint64_t bytes, QcomAicBufferObject** out);
  [[nodiscard]] DataStatus free_bo(uint32_t client, QcomAicBufferObject* bo);
  // ATTACH_SLICE_BO: `direction` ToDevice or FromDevice.
  [[nodiscard]] DataStatus attach_slices(uint32_t client, QcomAicBufferObject* bo, uint32_t dbc_id, dbc::Direction direction,
                                         ArrayView<const dbc::Slice> slices, dbc::SliceError* slice_error = nullptr);
  [[nodiscard]] DataStatus detach_slices(uint32_t client, QcomAicBufferObject* bo);
  // EXECUTE_BO (partial = false: `resize` ignored) and PARTIAL_EXECUTE_BO.
  [[nodiscard]] DataStatus execute(uint32_t client, uint32_t dbc_id, ArrayView<const ExecuteEntry> entries, bool partial = false);
  // WAIT_BO: `timeout_ms` 0 means 5000 ms.
  [[nodiscard]] DataStatus wait(uint32_t client, QcomAicBufferObject* bo, uint32_t dbc_id, uint32_t timeout_ms);
  // PERF_STATS_BO.
  [[nodiscard]] DataStatus perf_stats(uint32_t client, uint32_t dbc_id, ArrayView<PerfEntry> entries);

  // --- 14.3, 14.4
  // The DBC half of the shared fast routine: true if an owned DBC has responses waiting (they are noted for service()). Polled mode: false at once.
  bool interrupt();
  // The thread half: drains every DBC the fast routine noted, lingering for late responses (14.3 thread steps 1-3).
  void service();
  // 14.4: drains every owned DBC with submissions in flight whose RSPHP and RSPTP differ.
  void poll();
  // 14.3 thread part for one DBC; `linger` adds the 10 short looks for more responses (only from the interrupt thread: it delays while holding the
  // DBC's response lock, at most 1 ms). Returns the responses consumed.
  uint32_t drain(uint32_t dbc_id, bool linger);

  // --- debug (17: fifo_size, queued)
  uint32_t queue_size(uint32_t dbc_id);
  uint32_t in_flight(uint32_t dbc_id);
  Stats stats();

 private:
  struct InFlight {
    QcomAicBufferObject* bo = nullptr;
    uint16_t req_id = 0;
  };
  struct alignas(kCacheLineBytes) Dbc {
    kernel::Mutex request_mutex;
    kernel::Mutex response_mutex;
    driver::DmaBuffer queue;
    dbc::QueueLayout layout;
    Optional<List<InFlight>> in_flight;   // capacity reserved at install: submission never allocates
    uint32_t owner = 0;
    bool assigned = false;   // read by the fast routine: atomics
    bool enabled = false;
    bool ssr = false;
    uint8_t state = 0;
    uint16_t next_req_id = 0;
  };

  static constexpr uint64_t window(uint32_t dbc_id) { return kDbcWindowBase + uint64_t{dbc_id} * kDbcWindowStride; }
  // A queue index register: NoDevice for all-ones (6.1, counted) and for an index outside the queue (counted as a bad pointer).
  [[nodiscard]] DataStatus read_index(uint32_t dbc_id, uint32_t reg, uint32_t limit, uint32_t* out);
  QcomAicBufferObject* find_bo(uint32_t client, QcomAicBufferObject* bo);   // (mutex_)
  void release_locked(Dbc& d, uint32_t dbc_id, QcomAicBufferObject::Abort abort);   // (all three locks)
  [[nodiscard]] bool take_req_id(Dbc& d, uint16_t* id);                            // (mutex_) false: every ID is in flight
  void complete(Dbc& d, const dbc::Response& response);                            // (response_mutex, mutex_)
  void unqueue(Dbc& d, QcomAicBufferObject* bo);                                   // (mutex_)
  static DataStatus abort_status(QcomAicBufferObject::Abort abort);

  driver::IRegisterSpace& bar_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const bool polled_;
  bool online_ = false;
  uint32_t pending_ = 0;   // DBCs the fast routine saw with responses (atomic)
  kernel::Mutex mutex_;
  Hive<QcomAicBufferObject> bos_;
  Dbc dbcs_[dbc::kCount];
  Stats stats_;
};

}  // namespace hardware::qcom_aic
