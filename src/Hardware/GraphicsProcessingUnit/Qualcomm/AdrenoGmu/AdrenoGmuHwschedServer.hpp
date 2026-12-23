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
// The host side of the messages the GMU sends in KGSL's hardware-scheduling mode (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 4 and 9):
//
// - while the host waits for an acknowledgement during the start (Hfi.md 9.1 step 7) it serves MEM_ALLOC (section 9.2), GMU_CNTR_REGISTER
//   (section 9.4), PROCESS_TRACE and PLATFORM_LA; any other message is an error (HfiResult::Unexpected), ERR a fatal fault;
// - after start (Running) it also dispatches TS_RETIRE (9.6), CONTEXT_BAD (9.7, answered with a reply), GMU_CNTR_RELEASE,
//   CONTEXT_PRI_UPDATE_DONE and SYNCOBJ_QUERY to the family unit, counts DEBUG and LOG_BLOCK (logged only), and still treats ERR as fatal.
//
// The server is the channel's IAdrenoGmuRequestHandler, so the same code runs for messages that arrive during a send() and for those that
// process_messages() drains from the interrupt thread. Both read the one response queue: the GMU instance serializes them (one thread at a time
// on the channel, as for send()). Not locked; never called from an interrupt routine itself (it waits through the channel).
//
// Memory for MEM_ALLOC: a buffer the GPU and the GMU both see must be one piece of memory mapped twice, which neither IAdrenoGmuMemory (GMU-only)
// nor IAdrenoGmuGpuMemory (GPU-only) can give, so requests go through IAdrenoGmuRequestMemory. The server chooses every GMU address itself, in
// the windows the instance hands it (KGSL's extended non-cached window 0xc0000000 on A7xx/A8xx by default, so that the buffers of
// AdrenoGmuBuffers in 0x60000000 are never touched), and keeps every allocation until release_all(): a request repeated with the same GMU
// handle (warm boot, a firmware restart) is answered with the same buffer ("allocates or finds", 9.2).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::adreno_gmu {

// The memory and register blocks MEM_ALLOC asks for. Implemented by the family unit, which owns the GPU's page tables and the GMU's SMMU stream.
class IAdrenoGmuRequestMemory {
 public:
  struct Buffer {
    ByteView host;              // the CPU view (with kMemHostAccess; may be empty otherwise)
    uint64_t gpu_address = 0;   // with kMemGpuAccess
    uint64_t cookie = 0;        // the implementation's own handle, given back to release()
  };
  // Allocates `bytes` (a non-zero multiple of 4 KiB) for a request of `kind` with the descriptor `flags` (MemAllocFlag): mapped for the GPU with
  // kMemGpuAccess (privileged, writable and secure as the flags say), and at exactly `gmu_address` in the GMU's stream when it is non-zero
  // (privileged and writable as the flags say, cacheable for kMemGmuCachedWindow). False: nothing is left allocated or mapped.
  [[nodiscard]] virtual bool allocate(uint32_t kind, uint32_t flags, uint32_t bytes, uint32_t gmu_address, Buffer* out) = 0;
  // Maps the register block of an MMIO kind (display, TCSR, QDSS STM, IPC core, IPCC AOSS; is_mmio_kind()) at `gmu_address`, `bytes` long, for
  // the GMU. False when the SoC has no such block, or it is smaller than `bytes`.
  [[nodiscard]] virtual bool map_registers(uint32_t kind, uint32_t bytes, uint32_t gmu_address, Buffer* out) = 0;
  // Undoes allocate() or map_registers().
  virtual void release(const Buffer& buffer) = 0;

 protected:
  IAdrenoGmuRequestMemory() = default;
  ~IAdrenoGmuRequestMemory() = default;
};

// The GPU's performance counters, for GMU_CNTR_REGISTER / RELEASE (Hfi.md 9.4). Implemented by the family unit's counter allocator.
class IAdrenoGmuCounters {
 public:
  // Reserves countable `countable` in group `group`; `*low_register` and `*high_register` get the dword offsets of the counter's registers.
  // False when no counter is free (answered with 0 and 0, which the firmware accepts).
  [[nodiscard]] virtual bool reserve(uint32_t group, uint32_t countable, uint32_t* low_register, uint32_t* high_register) = 0;
  virtual void release(uint32_t group, uint32_t countable) = 0;

 protected:
  IAdrenoGmuCounters() = default;
  ~IAdrenoGmuCounters() = default;
};

// CONTEXT_PRI_UPDATE_DONE (F2H 157): context id, current priority, new priority.
struct PriorityUpdateDone {
  uint32_t context = 0, current = 0, requested = 0;
};
// SYNCOBJ_QUERY (F2H 153): version, GMU context id, sync-object timestamp, four 32-bit query bitmasks.
struct SyncobjQuery {
  uint32_t version = 0, context = 0, timestamp = 0;
  uint32_t mask[4] = {};
};
[[nodiscard]] HwschedParse parse_priority_update_done(ArrayView<const uint32_t> message, PriorityUpdateDone* out);
[[nodiscard]] HwschedParse parse_syncobj_query(ArrayView<const uint32_t> message, SyncobjQuery* out);

// What the GMU reports, for the family unit's scheduler.
class IAdrenoGmuHwschedEvents {
 public:
  virtual void retired(const TsRetire& retire) = 0;
  // A context fault; returns the error word of the reply (0: the host took note).
  [[nodiscard]] virtual uint32_t context_bad(const ContextBad& bad) = 0;
  // ERR: a fatal GMU fault. The caller of send() / process_messages() gets HfiResult::FirmwareError and must recover the GMU.
  virtual void fault(const GmuErrorReport& report) = 0;
  // PROCESS_TRACE: the GMU trace buffer needs draining.
  virtual void drain_trace() = 0;
  // PLATFORM_LA "scale GMU": switch the GMU clock to `gmu_level`. False when the level does not exist or the switch failed.
  [[nodiscard]] virtual bool scale_gmu(uint32_t gmu_level) = 0;
  virtual void priority_updated(const PriorityUpdateDone& done) = 0;
  virtual void syncobj_query(const SyncobjQuery& query) = 0;

 protected:
  IAdrenoGmuHwschedEvents() = default;
  ~IAdrenoGmuHwschedEvents() = default;
};

// The GMU address ranges MEM_ALLOC buffers are placed in. A window of 0 bytes refuses requests for it.
struct HwschedWindow {
  uint32_t start = 0, bytes = 0;
};
struct HwschedWindows {
  HwschedWindow uncached;   // kMemGmuUncachedWindow, and GMU requests that name no window
  HwschedWindow cached;     // kMemGmuCachedWindow
};
// KGSL's extended non-cached window (0xc0000000, 512 MiB, A7xx and A8xx; Hfi.md section 2) for uncached requests and no cached window (its
// whole range is the icache buffer of AdrenoGmuBuffers on these chips). False on A6xx, which has no free window: the caller passes its own.
[[nodiscard]] bool default_hwsched_windows(const ChipInfo& chip, HwschedWindows* out);

class AdrenoGmuHwschedServer final : public IAdrenoGmuRequestHandler {
 public:
  static constexpr uint32_t kMaxAllocations = 128;
  static constexpr uint32_t kPage = 4096;
  enum class Phase : uint8_t {
    Stopped,    // nothing is accepted (before bind(), after stop())
    Starting,   // Hfi.md 9.1 step 7: only MEM_ALLOC, GMU_CNTR_REGISTER, PROCESS_TRACE and PLATFORM_LA (and ERR, fatal)
    Running,    // after start: everything the GMU reports
  };
  // Why the last request was not served (diagnostics, tests).
  enum class Refusal : uint8_t { None, Malformed, NoWindow, NoSpace, TooMany, AllocationFailed, HandleMismatch, EventRefused, ReplyFailed };

  AdrenoGmuHwschedServer() = default;
  AdrenoGmuHwschedServer(const AdrenoGmuHwschedServer&) = delete;
  AdrenoGmuHwschedServer& operator=(const AdrenoGmuHwschedServer&) = delete;
  ~AdrenoGmuHwschedServer() { release_all(); }

  // Binds the server and makes it the channel's request handler. `legacy_forms`: the firmware uses the pre-HFI-2 MEM_ALLOC and CONTEXT_BAD forms.
  // False when a window wraps the 32-bit space or is not page aligned. Allocations of an earlier bind are released first.
  [[nodiscard]] bool bind(AdrenoGmuHfiChannel& channel, AdrenoGmuHfiQueues& queues, AdrenoGmuRegisterMap& map, IAdrenoGmuRequestMemory& memory,
                          IAdrenoGmuHwschedEvents& events, IAdrenoGmuCounters* counters, const HwschedWindows& windows, bool legacy_forms);
  // Starting or Running also (re)installs the server as the channel's request handler; Stopped is stop().
  void set_phase(Phase phase);
  Phase phase() const { return phase_; }
  // Stopped, and the channel's handler removed (the GMU is off). Allocations stay for the next start.
  void stop();
  // Releases every allocation (the GMU instance is going away, or a cold boot must not find old buffers: a warm boot is then impossible).
  void release_all();

  [[nodiscard]] HfiResult serve(ArrayView<const uint32_t> message) override;
  // The interrupt-driven path (Hfi.md 9.1 step 9): clears MSGQ, then serves every message in the response queue. Stale acknowledgements are
  // counted and skipped. Stops at the first message that is not Ok and returns its result.
  [[nodiscard]] HfiResult process_messages();

  // The allocation a GMU handle got, for tests and the snapshot.
  struct Allocation {
    IAdrenoGmuRequestMemory::Buffer buffer;
    uint32_t gmu_handle = 0, kind = 0, flags = 0, bytes = 0, gmu_address = 0;
    bool registers = false;
  };
  uint32_t allocation_count() const { return allocation_count_; }
  const Allocation* find(uint32_t gmu_handle) const;
  // Diagnostics.
  Refusal last_refusal() const { return refusal_; }
  uint32_t last_unexpected_id() const { return unexpected_id_; }
  uint32_t served() const { return served_; }
  uint32_t log_messages() const { return log_messages_; }
  uint32_t stale_acknowledgements() const { return stale_; }

 private:
  [[nodiscard]] HfiResult serve_mem_alloc(ArrayView<const uint32_t> message);
  [[nodiscard]] HfiResult serve_counter(ArrayView<const uint32_t> message);
  [[nodiscard]] HfiResult serve_context_bad(ArrayView<const uint32_t> message);
  [[nodiscard]] HfiResult refuse(Refusal why);
  [[nodiscard]] HfiResult reply(uint32_t id, const HfiPayload& payload);

  AdrenoGmuHfiChannel* channel_ = nullptr;
  AdrenoGmuHfiQueues* queues_ = nullptr;
  AdrenoGmuRegisterMap* map_ = nullptr;
  IAdrenoGmuRequestMemory* memory_ = nullptr;
  IAdrenoGmuHwschedEvents* events_ = nullptr;
  IAdrenoGmuCounters* counters_ = nullptr;
  bool legacy_ = false;
  Phase phase_ = Phase::Stopped;
  Refusal refusal_ = Refusal::None;
  uint32_t unexpected_id_ = 0, served_ = 0, log_messages_ = 0, stale_ = 0;

  Allocation allocation_[kMaxAllocations];
  uint32_t allocation_count_ = 0;
  RangeAllocator<kMaxAllocations + 1> uncached_, cached_;
  bool has_uncached_ = false, has_cached_ = false;
};

}  // namespace hardware::adreno_gmu
