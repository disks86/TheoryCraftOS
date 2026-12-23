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

// Interrupts and events of GSP-RM (docs/Hardware/Nvidia/GspRm.md sections 14.1 and 14.2):
//
//   - nv_gsp_service_interrupt(): the GSP vector's routine. It runs in the interrupt handler: register accesses only, no lock, no
//     allocation. It reports whether the message queue must be drained; the drain itself (NvGspRpc::drain) belongs to the thread half.
//   - NvGspEventRouter: the NvGspRpc event sink. It runs the CPU sequencer (8.10), records INIT_DONE, decodes POST_EVENT, RC_TRIGGERED (both
//     layouts) and OS_ERROR_LOG and hands them to the family unit's INvGspEventHandler, forwards MMU_FAULT_QUEUED, counts UCODE_LIBOS_PRINT
//     and the events the drivers ignore, and records unknown ones. Every payload is untrusted: sizes are checked before any field is read.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspSequencer.hpp"

namespace hardware::nv_gsp {

// --- 14.1 the GSP vector

struct NvGspIrqResult {
  bool ours = false;          // a host-routed cause was set
  bool drain = false;         // SWGEN0: the thread half must drain the message queue
  uint32_t fault_bits = 0;    // any other cause: a GSP fault, now masked
};
// IRQSTAT & RISCV_IRQMASK & RISCV_IRQDEST (Turing/GA100 or GA102+ offsets); SWGEN0 cleared; other causes masked and cleared; GA100 and later
// re-trigger once the causes are clear. `retrigger` is true on GA100 and later (Turing has no INTR_RETRIGGER).
[[nodiscard]] NvGspIrqResult nv_gsp_service_interrupt(NvGspFalcon& gsp, bool retrigger);

// --- 14.2 decoded events

struct NvGspPostEvent {
  uint32_t client = 0, event = 0, notify_index = 0, data = 0;
  uint16_t info16 = 0;
  uint32_t status = 0;
  bool notify_list = false;
  ConstByteView event_data;   // eventDataSize bytes, a view into the payload
};
[[nodiscard]] bool nv_gsp_parse_post_event(ConstByteView payload, NvGspPostEvent* out);

struct NvGspRcTriggered {
  uint32_t engine_type = 0, chid = 0, except_type = 0, scope = 0;
  uint16_t partition = 0;
  // 570.144 only:
  uint32_t gfid = 0, except_level = 0, mmu_fault_type = 0;
  uint64_t mmu_fault_address = 0;
  bool callback_needed = false;
  ConstByteView journal;
};
[[nodiscard]] bool nv_gsp_parse_rc_triggered(NvGspVersion version, ConstByteView payload, NvGspRcTriggered* out);

struct NvGspOsErrorLog {
  uint32_t xid = 0, runlist = 0, chid = 0;
  uint32_t previous_xid = 0;   // 570.144
  char text[257] = {};         // errString, always terminated
};
[[nodiscard]] bool nv_gsp_parse_os_error_log(NvGspVersion version, ConstByteView payload, NvGspOsErrorLog* out);

// What the family unit does with the events (called from the dispatching thread).
class INvGspEventHandler {
 public:
  virtual void on_post_event(const NvGspPostEvent& event) = 0;
  virtual void on_rc_triggered(const NvGspRcTriggered& rc) = 0;
  virtual void on_mmu_fault_queued() = 0;
  virtual void on_os_error(const NvGspOsErrorLog& log) = 0;

 protected:
  ~INvGspEventHandler() = default;
};

class NvGspEventRouter final : public INvGspEventSink {
 public:
  NvGspEventRouter(NvGspVersion version, driver::IRegisterSpace& bar0, driver::ITimeSource& time) : version_(version), bar0_(bar0), time_(time) {}

  // The falcons and addresses the sequencer's CORE_* opcodes need (boot and resume).
  void set_sequencer_context(const NvGspSequencerContext& context) { sequencer_ = context; }
  void set_handler(INvGspEventHandler* handler) { handler_ = handler; }

  bool init_done() const { return __atomic_load_n(&init_done_, __ATOMIC_ACQUIRE); }
  void clear_init_done() { __atomic_store_n(&init_done_, false, __ATOMIC_RELEASE); }
  // The last sequencer run (its status stays failed until the next run).
  NvGspSequencerResult last_sequencer() const { return last_sequencer_; }
  bool sequencer_failed() const { return __atomic_load_n(&sequencer_failed_, __ATOMIC_ACQUIRE); }

  uint64_t sequencer_runs() const { return sequencer_runs_; }
  uint64_t libos_prints() const { return libos_prints_; }
  uint64_t ignored() const { return ignored_; }
  uint64_t unknown() const { return unknown_; }
  uint64_t malformed() const { return malformed_; }
  uint32_t last_unknown() const { return last_unknown_; }
  uint64_t unhandled() const { return unhandled_; }   // known events this router does not act on (RG_LINE_INTR, ...)

  void on_event(Event event, ConstByteView payload) override;
  void on_unknown_event(uint32_t number, ConstByteView payload) override;

 private:
  NvGspVersion version_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvGspSequencerContext sequencer_;
  INvGspEventHandler* handler_ = nullptr;
  bool init_done_ = false;
  bool sequencer_failed_ = false;
  NvGspSequencerResult last_sequencer_;
  // Counters: written only by the dispatching thread (one at a time, NvGspRpc's dispatch mutex).
  uint64_t sequencer_runs_ = 0, libos_prints_ = 0, ignored_ = 0, unknown_ = 0, malformed_ = 0, unhandled_ = 0;
  uint32_t last_unknown_ = 0;
};

}  // namespace hardware::nv_gsp
