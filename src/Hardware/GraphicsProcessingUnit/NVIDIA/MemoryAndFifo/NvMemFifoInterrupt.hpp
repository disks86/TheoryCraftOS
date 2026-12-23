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

// PFIFO interrupt handling of the NV04-NV4x and NV50 families (docs/Hardware/Nvidia/MemoryAndFifo.md 14.1-14.3, register tables 5.4 and
// 5.5): the dispatch (INTR & INTR_EN, acknowledge each bit, mask what is not understood), CACHE_ERROR with software methods and the
// CACHE1 recovery, DMA_PUSHER with the skip to PUT (NV50: HO and IB pointers too), SEMAPHORE, the G84+ non-stall bit, the NV50 BAR fault
// with the VM trap read-out; PFIFO pause and resume around RAMHT edits, and the NV40 engine-context switch.
//
// The handlers run in the interrupt handler of the family unit that owns BAR0: no allocation, no sleeping. The pause polls with a
// time source and may sleep, so it is not for interrupt context.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRecovery.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfPfifoIntr = 0x002100;
inline constexpr uint32_t kNvmfPfifoIntrEnable = 0x002140;
inline constexpr uint32_t kNvmfPfifoCaches = 0x002500;
inline constexpr uint32_t kNvmfCache1Push0 = 0x003200;
inline constexpr uint32_t kNvmfCache1Push1 = 0x003204;
inline constexpr uint32_t kNvmfCache1DmaPush = 0x003220;
inline constexpr uint32_t kNvmfCache1DmaState = 0x003228;
inline constexpr uint32_t kNvmfCache1DmaPut = 0x003240;
inline constexpr uint32_t kNvmfCache1DmaGet = 0x003244;
inline constexpr uint32_t kNvmfCache1Pull0 = 0x003250;
inline constexpr uint32_t kNvmfCache1Hash = 0x003258;
inline constexpr uint32_t kNvmfCache1Semaphore = 0x00326c;
inline constexpr uint32_t kNvmfCache1Get = 0x003270;
inline constexpr uint32_t kNvmfCache1Engine = 0x003280;

inline constexpr uint32_t kNvmfIntrCacheError = 1u << 0;
inline constexpr uint32_t kNvmfIntrBarFault = 1u << 4;       // NV50 family
inline constexpr uint32_t kNvmfIntrDmaPusher = 1u << 12;
inline constexpr uint32_t kNvmfIntrSemaphore = 1u << 20;
inline constexpr uint32_t kNvmfIntrNonStall = 1u << 30;      // G84+

// The driver's software objects (the family unit): what CACHE_ERROR hands over.
class INvMemFifoSoftwareObjects {
 public:
  // SET_OBJECT (method 0) reached the driver: true when `handle` is a software object of the channel (the subchannel's engine nibble is
  // then set to software, so its later methods come here too).
  virtual bool bind_object(uint32_t channel, uint32_t subchannel, uint32_t handle) = 0;
  // Any other method on a software subchannel (0x0180-0x01fc are object-handle arguments the driver translates through RAMHT itself).
  // True when handled.
  virtual bool method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) = 0;

 protected:
  constexpr INvMemFifoSoftwareObjects() = default;
  ~INvMemFifoSoftwareObjects() = default;
};

enum class NvMemFifoDmaPusherError : uint8_t {
  None = 0, CallSubrActive = 1, InvalidMethod = 2, RetSubrInactive = 3, InvalidCommand = 4, IbEmpty = 5, MemFault = 6, Unknown7 = 7,
};
const char* nvmf_dma_pusher_error_name(NvMemFifoDmaPusherError error);
// The name of NV04-NV4x (or NV50-family) INTR bit `bit`, or null for a bit the document does not name.
const char* nvmf_pfifo_intr_name(const NvMemFifoChip& chip, uint32_t bit);

struct NvMemFifoCacheError {
  uint32_t channel = 0;
  uint32_t subchannel = 0;
  uint32_t method = 0;          // byte offset
  uint32_t data = 0;
  uint32_t get = 0;             // CACHE1_GET before the recovery
  bool handled = false;         // a software object took it; else reported and discarded
};
struct NvMemFifoDmaPusherFault {
  uint32_t channel = 0;
  NvMemFifoDmaPusherError error = NvMemFifoDmaPusherError::None;
  uint32_t state = 0;           // CACHE1_DMA_STATE as read
  uint32_t get = 0;
  uint32_t put = 0;
  uint32_t ho_get = 0;          // NV50 family
  uint32_t ho_put = 0;
  uint32_t ib_get = 0;
  uint32_t ib_put = 0;
  bool skipped_ib = false;      // NV50: only the GPFIFO pointer was moved
};

// What one pass of the handler did.
struct NvMemFifoPfifoReport {
  bool device_gone = false;     // INTR read all-ones: nothing was written
  uint32_t status = 0;          // INTR & INTR_EN
  uint32_t handled = 0;         // bits handled and acknowledged
  uint32_t masked = 0;          // bits not understood: acknowledged and taken out of INTR_EN
  bool cache_error = false;
  NvMemFifoCacheError cache;
  bool dma_pusher = false;
  NvMemFifoDmaPusherFault pusher;
  bool semaphore = false;
  uint32_t semaphore_channel = 0;
  bool non_stall = false;       // G84+ bit 30: wake fence waiters
  bool bar_fault = false;       // NV50 bit 4
  bool vm_trap = false;         // the VM trap read with it
  NvMemFifoNv50Trap trap;
};

// One pass over INTR & INTR_EN for an NV04-NV4x or NV50-family chip. `objects` may be null (no software objects: every CACHE_ERROR is
// reported and discarded). False (nothing done) for other chips.
[[nodiscard]] bool nvmf_nv04_pfifo_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoSoftwareObjects* objects,
                                        NvMemFifoPfifoReport* report);

// GT215+: the non-stall bit routed to 0x002104/0x002144 (INTR_NRHOST). True when it was pending (and is now acknowledged).
[[nodiscard]] bool nvmf_gt215_nonstall_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

// Pauses NV04-NV4x PFIFO (14.2): CACHES = 0, PULL0 bit 0 cleared, wait for HASH_BUSY to clear (2000 ms), acknowledge a pending
// CACHE_ERROR when HASH_FAILED is set, CACHE1_HASH = 0. Timeout leaves PFIFO paused (resume it).
[[nodiscard]] NvMemFifoWait nvmf_nv04_fifo_pause(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
// PULL0 bit 0 set, CACHES = 1.
[[nodiscard]] bool nvmf_nv04_fifo_resume(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

// NV40 (14.2): sets a channel's GR or MPEG context (address >> 4) under CACHES = 0, in the live register when the channel is the loaded one
// and in its RAMFC (+0x38 GR, +0x54 MPEG). `ramfc` is the channel's 128-byte RAMFC. False outside the NV40 family or for an address that
// is not 16-byte aligned or above 4 GiB.
enum class NvMemFifoNv40Context : uint8_t { Graphics, Mpeg };
[[nodiscard]] bool nvmf_nv40_set_engine_context(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ByteView ramfc, uint32_t channel,
                                                NvMemFifoNv40Context engine, uint64_t address);

// ---- GF100 to TU10x (14.4) ----

inline constexpr uint32_t kNvmfGf100IntrBindError = 1u << 0;
inline constexpr uint32_t kNvmfTu102IntrCtxswTimeout = 1u << 1;
inline constexpr uint32_t kNvmfGf100IntrSchedError = 1u << 8;
inline constexpr uint32_t kNvmfGf100IntrChswError = 1u << 16;
inline constexpr uint32_t kNvmfGk104IntrDroppedMmuFault = 1u << 27;
inline constexpr uint32_t kNvmfGf100IntrMmuFault = 1u << 28;          // GF100-GP10x (TU102: TSG_PREEMPT_COMPLETE)
inline constexpr uint32_t kNvmfGf100IntrPbdma = 1u << 29;
inline constexpr uint32_t kNvmfGf100IntrRunlist = 1u << 30;
inline constexpr uint32_t kNvmfGf100IntrEngine = 1u << 31;            // GF100: ENGINE; GK104+: the non-stall interrupt
inline constexpr uint32_t kNvmfPbdmaMethod0Nop = 0x80400008u;        // VALID | FIRST | the NOP method (5.8)
inline constexpr uint32_t kNvmfPbdmaSoftwareMethod = 1u << 23;
inline constexpr uint32_t kNvmfSchedCtxswTimeout = 0x0a;

// What the GF100+ handler hands to the family unit while it runs.
class INvMemFifoPfifoEvents {
 public:
  // A fault from a fault unit (GF100-GP10x). The faulting channel is the one whose instance block is `fault.instance`; recovery (14.6)
  // is the receiver's, outside the interrupt handler.
  virtual void mmu_fault(const NvMemFifoMmuFault& fault) = 0;
  // A fault on BAR1 (bar = 1) or BAR2/instance memory (bar = 2): re-bind that BAR (nvmf_gf100_bar_bind) before relying on it again.
  virtual void rebind_bar(uint32_t bar) = 0;
  // PBDMA INTR_0 bit 23: a method for software. True when handled.
  virtual bool software_method(uint32_t pbdma, uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) = 0;
  // A PBDMA error that is not a handled software method. `fatal`: one of the channel-killing bits (0xc67fe000) is set, and the channel
  // must be recovered (14.6).
  virtual void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) = 0;
  // SCHED_ERROR CTXSW_TIMEOUT (GF100-GP10x) or the TU102 CTXSW_TIMEOUT bit: recover the engines involved (14.6).
  virtual void ctxsw_timeout() = 0;
  // The non-stall interrupt: wake fence waiters.
  virtual void non_stall() = 0;

 protected:
  constexpr INvMemFifoPfifoEvents() = default;
  ~INvMemFifoPfifoEvents() = default;
};

struct NvMemFifoGf100Report {
  bool device_gone = false;
  uint32_t status = 0;               // INTR & INTR_EN
  uint32_t handled = 0;
  uint32_t masked = 0;               // not understood: acknowledged and disabled
  uint32_t fault_units = 0;          // 0x00259c units handled
  uint32_t dropped_units = 0;        // DROPPED_MMU_FAULT: 0x00259c as read
  uint32_t pbdmas = 0;               // 0x0025a0 PBDMAs handled
  uint32_t software_methods = 0;
  uint32_t fatal_pbdmas = 0;         // PBDMAs whose channel must be recovered
  bool bind_error = false;
  uint32_t bind_code = 0;            // 0x00252c [7:0]
  bool sched_error = false;
  uint32_t sched_code = 0;           // 0x00254c [7:0]
  bool ctxsw_timeout = false;
  bool chsw_error = false;
  uint32_t chsw_status = 0;
  uint32_t runlist_events = 0;       // 0x002a00 as read
  uint32_t runlist_errors = 0;       // GF100: bits other than the update event
  uint32_t engine_errors = 0;        // GF100 ENGINE: sub-unit bits other than the non-stall bit (masked off in 0x002628)
  bool non_stall = false;
};
// The name of INTR bit `bit` for the chip (GF100, GK104-GV100, TU102 lists of 5.6 and 5.7), or null.
const char* nvmf_gf100_pfifo_intr_name(const NvMemFifoChip& chip, uint32_t bit);

// One pass over INTR & INTR_EN on GF100 to TU10x (not GA100+, whose PFIFO is per runlist, nor GSP-owned chips). False (nothing done)
// for other chips.
[[nodiscard]] bool nvmf_gf100_pfifo_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoPfifoEvents& events,
                                         NvMemFifoGf100Report* report);

// ---- GA100 and later, non-GSP: the per-runlist interrupt (5.9, 7.9 step 4, 14.4, 14.6) ----

inline constexpr uint32_t kNvmfGa100RlIntrCtxswTimeout = 0x7u;            // bits 0-2: CTXSW timeout of runlist engine 0-2
inline constexpr uint32_t kNvmfGa100RlIntrTsgPreemptComplete = 1u << 8;
inline constexpr uint32_t kNvmfGa100RlIntrRunlistPreemptComplete = 1u << 9;
inline constexpr uint32_t kNvmfGa100RlIntrBadTsg = 1u << 12;
inline constexpr uint32_t kNvmfGa100RlIntrPbdmaTree0 = 0x3u << 16;        // PBDMA 0/1 on tree 0
inline constexpr uint32_t kNvmfGa100RlIntrPbdmaTree1 = 0x3u << 18;        // PBDMA 0/1 on tree 1

struct NvMemFifoGa100Report {
  bool device_gone = false;
  uint32_t status = 0;               // runlist INTR_0 (+0x100) as read
  uint32_t handled = 0;
  uint32_t masked = 0;               // not understood: acknowledged and disabled on the tree (+0x140 + 8t)
  uint32_t ctxsw_count = 0;          // records in `ctxsw` (bits 0-2, read from +0x224 + 0x40e and acknowledged)
  NvMemFifoCtxswTimeout ctxsw[3] = {};
  bool tsg_preempt_complete = false;
  bool runlist_preempt_complete = false;
  bool bad_tsg = false;
  uint32_t bad_tsg_code = 0;         // +0x174 [3:0] (5.9: 1 zero-length TSG ... 6 invalid runqueue)
  uint32_t pbdmas = 0;               // bit i: the block's PBDMA i (pbdma[i]) was handled
  uint32_t software_methods = 0;
  uint32_t fatal_pbdmas = 0;         // bit i: PBDMA i hit a bit of the GA100+ fatal mask 0xc6afe000; its channel must be recovered
};
// The name of runlist INTR_0 bit `bit` (5.9), or null.
const char* nvmf_ga100_runlist_intr_name(uint32_t bit);
// BAD_TSG code name (5.9 +0x174), or null.
const char* nvmf_ga100_bad_tsg_name(uint32_t code);

// One pass over a runlist block's INTR_0 on GA100+ (non-GSP), for interrupt tree `tree` (0 or 1; nouveau routes everything to 0):
// CTXSW timeouts (records decoded and acknowledged, events.ctxsw_timeout() once), TSG / runlist preempt complete, BAD_TSG with its code,
// and the PBDMA bits (each PBDMA of `block` handled as 14.4 with the GA100+ fatal mask: software method, CTXNOTVALID, error report,
// METHOD0 NOP, acknowledgement). Every handled bit is written back to INTR_0 (write 1 to clear); bits that are not understood are
// acknowledged and disabled on the tree. Ends with INTR_RETRIGGER(tree) = 1 (+0x180 + 4t) so a still-pending source raises the interrupt
// again. False (nothing done) on other chips, a bad block or tree.
[[nodiscard]] bool nvmf_ga100_runlist_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRunlistBlock& block,
                                           uint32_t tree, INvMemFifoPfifoEvents& events, NvMemFifoGa100Report* report);

}  // namespace hardware::nv_memfifo
