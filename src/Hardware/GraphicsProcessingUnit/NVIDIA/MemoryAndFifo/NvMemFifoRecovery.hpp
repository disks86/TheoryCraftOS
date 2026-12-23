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

// Channel recovery (docs/Hardware/Nvidia/MemoryAndFifo.md 14.6; registers 5.6, 5.7, 5.9): engine status decoding for GF100, GK104-TU10x
// and the GA100 runlist block; runlist block / unblock, runlist preempt, PBDMA idle waits and the fault clear; the whole recovery
// sequence of a runlist with the engine reset and the runlist commit left to the caller; and the context-switch timeout paths: forced
// MMU faults on GF100-GP10x, the TU102 timeout records and the GA100 per-runlist records.
//
// Recovery runs outside the interrupt handler (it waits up to 2 s per step), serialized by the caller per GPU.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// ---- Engine status ----

enum class NvMemFifoContextState : uint8_t { Invalid, Valid, Saving, Loading, Switching, Unknown };

struct NvMemFifoEngineStatus {
  bool busy = false;
  bool faulted = false;                 // GK104+ bit 30
  NvMemFifoContextState state = NvMemFifoContextState::Valid;
  uint32_t current = 0;                 // the loaded (previous) channel or TSG id
  bool current_tsg = false;
  uint32_t next = 0;                    // GK104+: the one being loaded
  bool next_tsg = false;
  uint32_t raw = 0;
};
// GF100: bit 28 busy, bit 20 saving, [6:0] channel. GK104-TU10x: bits 31/30/28/[27:16]/15/14/13/12/[11:0] of 5.7. GA100 block:
// [10:0] current TSG, [15:13] context status, [26:16] next TSG, bit 30 faulted, bit 31 busy (always TSGs).
NvMemFifoEngineStatus nvmf_decode_engine_status(const NvMemFifoChip& chip, uint32_t value);
// BAR0 offset of engine e's status: GF100 0x002640 + 4e, GK104-TU10x 0x002640 + 8e, GA100+ block + 0x200 + 0x40e (e < 3). Empty if
// the chip has none (before GF100, GSP-owned) or e is out of range.
[[nodiscard]] Optional<uint32_t> nvmf_engine_status_register(const NvMemFifoChip& chip, uint32_t block, uint32_t engine);
// Whether the engine holds `id` (a channel, or a TSG when `tsg`): as the loaded context, or as the next one while loading or switching.
bool nvmf_engine_holds(const NvMemFifoEngineStatus& status, uint32_t id, bool tsg);

// ---- Runlist control ----

// A runlist as recovery sees it.
struct NvMemFifoRecoveryTarget {
  uint32_t runlist = 0;            // GK104-TU10x runlist id
  uint32_t block = 0;              // GA100+: the runlist block
  uint32_t gf100_block_mask = 0;   // GF100: the 0x002630 bits of the runlist's engines
  uint32_t pbdma_mask = 0;         // PBDMAs serving the runlist (GK104+)
  ArrayView<const uint32_t> engines;   // PFIFO engine indices of the runlist (status registers); GA100: 0..2 within the block
};
// Stop scheduling: GF100 0x002630 |= mask, GK104-TU10x |= BIT(runlist), GA100+ +0x094 bit 0.
[[nodiscard]] NvMemFifoWait nvmf_runlist_block(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRecoveryTarget& target);
[[nodiscard]] NvMemFifoWait nvmf_runlist_unblock(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRecoveryTarget& target);
// GV100-TU10x: 0x002638 = BIT(runlist), polled until the bit clears (2000 ms); GA100+: +0x098 = 0 (nvmf_runlist_preempt). Unsupported
// before GV100.
[[nodiscard]] NvMemFifoWait nvmf_recovery_runlist_preempt(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                          const NvMemFifoRecoveryTarget& target);
// GK104-TU10x: 0x003080 + 4p & 0xe000 == 0 for every PBDMA in the mask; GA100+: 0x04015c + 0x800p. 2000 ms in all. Unsupported on GF100
// (no PBDMA status register is documented there).
[[nodiscard]] NvMemFifoWait nvmf_pbdmas_wait_idle(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                  uint32_t pbdma_mask);
// GK104+: 0x00262c = BIT(runlist). Unsupported on GF100 and GA100+ (no such register in the document for them).
[[nodiscard]] NvMemFifoWait nvmf_runlist_fault_clear(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRecoveryTarget& target);

// ---- The recovery sequence ----

// What only the caller can do.
class INvMemFifoRecoveryHooks {
 public:
  // Step 4: reset engine `engine` (PMC_ENABLE bit or PTOP reset id). True when done.
  virtual bool reset_engine(uint32_t engine) = 0;
  // Step 5: write and submit the runlist without the killed channels and groups, and wait for the update (nvmf_runlist_submit).
  virtual NvMemFifoWait commit_runlist() = 0;

 protected:
  constexpr INvMemFifoRecoveryHooks() = default;
  ~INvMemFifoRecoveryHooks() = default;
};

struct NvMemFifoRecoveryReport {
  NvMemFifoWait result = NvMemFifoWait::Ok;
  bool preempt_timed_out = false;
  bool pbdmas_timed_out = false;
  uint32_t engines_reset = 0;      // bit i: target.engines[i] was reset
  uint32_t engine_reset_failed = 0;
  uint32_t channels_disabled = 0;
};
// Steps 1-6 of 14.6 for one runlist: block, preempt (GV100+), disable the killed channels, wait for the PBDMAs, reset every engine
// holding a killed channel (by `killed_channels` id) or TSG (`killed_tsgs`), commit, clear the fault state (GK104-TU10x), unblock. A
// timed-out preempt or PBDMA wait is reported and recovery goes on, since the engine reset is what clears a hung engine. Step 7 (marking
// the channels dead for their owners) is the caller's. BadArgument for more than 32 engines or a channel that cannot be disabled.
[[nodiscard]] NvMemFifoWait nvmf_recover_runlist(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                 const NvMemFifoRecoveryTarget& target, ArrayView<const NvMemFifoChannelRef> killed_channels,
                                                 ArrayView<const uint32_t> killed_tsgs, INvMemFifoRecoveryHooks& hooks,
                                                 NvMemFifoRecoveryReport* report);

// ---- Context-switch timeouts ----

// GF100-GP10x: mask SCHED_ERROR (0x002140 bit 8), then force an MMU fault on each engine (0x002a30 + 4e = 0x100 | fault id). The
// resulting MMU fault interrupt names the engines; after they were reset, nvmf_gf100_forced_faults_end clears the triggers and unmasks
// SCHED_ERROR. Unsupported outside GF100-GP10x; BadArgument for a fault id above 0xff.
struct NvMemFifoForcedFault {
  uint32_t engine = 0;     // PFIFO engine index
  uint32_t fault_id = 0;   // its MMU fault id
};
[[nodiscard]] NvMemFifoWait nvmf_gf100_forced_faults_begin(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0,
                                                           ArrayView<const NvMemFifoForcedFault> faults);
// True when the MMU fault on `engine` was triggered by us (0x002a30 + 4e bit 8).
bool nvmf_gf100_fault_forced(driver::IRegisterSpace& bar0, uint32_t engine);
[[nodiscard]] NvMemFifoWait nvmf_gf100_forced_faults_end(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0,
                                                         ArrayView<const NvMemFifoForcedFault> faults);

enum class NvMemFifoCtxswState : uint8_t { Unknown, Load, Save, Switch };
enum class NvMemFifoCtxswStatus : uint8_t { AwaitingAck, EngineReset, AckReceived, Dropped };
struct NvMemFifoCtxswTimeout {
  uint32_t engine = 0;
  NvMemFifoCtxswState state = NvMemFifoCtxswState::Unknown;
  NvMemFifoCtxswStatus status = NvMemFifoCtxswStatus::AwaitingAck;
  uint32_t tsg = 0;            // the TSG involved: next for LOAD, previous for SAVE and SWITCH
  uint32_t previous_tsg = 0;   // [13:0]
  uint32_t next_tsg = 0;       // [29:16]
  bool recover = false;        // status 0: the TSG must be recovered; otherwise the record is ignored
};
NvMemFifoCtxswTimeout nvmf_decode_ctxsw_timeout(uint32_t engine, uint32_t info);
// TU102 (non-GSP, before GA100): reads the engine mask 0x002a30 and each engine's 0x003200 + 4e into `out` (as many as fit), then acknowledges
// (write 1) the engines it returned; the others stay pending. Returns the number of records; empty on another chip or a dead GPU.
[[nodiscard]] Optional<uint32_t> nvmf_tu102_ctxsw_timeouts(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0,
                                                          ArrayView<NvMemFifoCtxswTimeout> out);
// GA100+ (non-GSP): INTR_0 (+0x100) bits 0-2; for each, +0x224 + 0x40e, then acknowledges the bit.
[[nodiscard]] Optional<uint32_t> nvmf_ga100_ctxsw_timeouts(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t block,
                                                          ArrayView<NvMemFifoCtxswTimeout> out);

}  // namespace hardware::nv_memfifo
