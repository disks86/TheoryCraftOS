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

// PFIFO of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 5.4, 7.8, 14.3):
//
//   - The bring-up of 7.8 through the MemoryAndFifo unit's GK104 sequence (nvmf_gk104_fifo_init: PBDMA mask, PBDMA interrupt enables,
//     GK208's PBDMA TIMEOUT, runlist interrupt enables, USERD base, PFIFO interrupt enables), with the PTOP engines it reads turned into
//     the Kepler engine slots.
//   - The PFIFO interrupt of 14.3, written here from the Kepler table: every named bit with its handling, the MMU fault units (decoded by
//     MemoryAndFifo, 0x002800 + unit * 16), the PBDMA walk with the software-method hand-over, the channel-killing mask, METHOD0 =
//     0x80600008 and the acknowledgement of the PBDMA bit in 0x0025a0, and the runlist and non-stall events. Bits the table does not
//     name are masked off in 0x002140 and acknowledged.
//   - ENGINE_STATUS (table 5.4a) with the rule for which channel owns a busy engine.
//
// The interrupt handler runs in the interrupt routine: register accesses and calls into the events receiver only. Anything that waits
// (a BAR re-bind with its flushes, channel recovery) is the receiver's, from its deferred work (3.11).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// The MemoryAndFifo description of a Kepler chip, checked against this unit's: same generation, same channel count. BadState when the
// two documents disagree on the channel count; UnknownChip when MemoryAndFifo does not know the chipset as a Kepler.
[[nodiscard]] NvKeplerStatus nvk_memfifo_chip(const NvKeplerChip& chip, nv_memfifo::NvMemFifoChip* out);

// 7.8 step 4: the USERD area, channels x 0x200 bytes (2 MiB on GK104/GK110, 512 KiB on GK208).
constexpr uint64_t nvk_userd_bytes(const NvKeplerChip& chip) { return uint64_t{chip.channels} * 0x200; }

struct NvKeplerFifoState {
  nv_memfifo::NvMemFifoChip memfifo;
  nv_memfifo::NvMemFifoPbdmas pbdmas;
  NvKeplerEngines engines;
};

// 7.8 steps 1-5. `userd_bar1` is the BAR1 offset of the USERD area (4 KiB aligned, below 2^40). BadArgument for a misplaced area,
// DeviceLost when the PBDMA probe reads nothing or all-ones, BadState for a PTOP table nvk_engines_from_topology refuses.
[[nodiscard]] NvKeplerStatus nvk_fifo_init(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, uint64_t userd_bar1, NvKeplerFifoState* out);

// ---- PFIFO interrupt (14.3) ----

inline constexpr uint32_t kNvKeplerFifoBindError = 0x00000001;
inline constexpr uint32_t kNvKeplerFifoPioError = 0x00000010;
inline constexpr uint32_t kNvKeplerFifoSchedError = 0x00000100;
inline constexpr uint32_t kNvKeplerFifoChswError = 0x00010000;
inline constexpr uint32_t kNvKeplerFifoFbFlushTimeout = 0x00800000;
inline constexpr uint32_t kNvKeplerFifoLbError = 0x01000000;
inline constexpr uint32_t kNvKeplerFifoDroppedMmuFault = 0x08000000;
inline constexpr uint32_t kNvKeplerFifoMmuFault = 0x10000000;
inline constexpr uint32_t kNvKeplerFifoPbdma = 0x20000000;
inline constexpr uint32_t kNvKeplerFifoRunlist = 0x40000000;
inline constexpr uint32_t kNvKeplerFifoNonStall = 0x80000000;
inline constexpr uint32_t kNvKeplerFifoNamed = 0xf9810111u;

inline constexpr uint32_t kNvKeplerSchedCtxswTimeout = 0x0a;
inline constexpr uint32_t kNvKeplerPbdmaDevice = 0x00800000;      // INTR_0 bit 23: a method for a software object
inline constexpr uint32_t kNvKeplerPbdmaFatal = 0xc67fe000u;      // INTR_0 bits that break the channel
inline constexpr uint32_t kNvKeplerPbdmaMethodReset = 0x80600008u;

const char* nvk_fifo_intr_name(uint32_t bit);              // bit number 0-31; null for a bit 14.3 does not name
const char* nvk_fifo_bind_error_name(uint32_t code);       // 0x00252c bits 7:0; null for an unnamed code
const char* nvk_pbdma_intr0_name(uint32_t bit);            // INTR_0 bit number
const char* nvk_pbdma_intr1_name(uint32_t bit);            // INTR_1 (HCE) bit number

// What the handler hands over while it runs.
class INvKeplerFifoEvents {
 public:
  // An MMU fault of fault unit `fault.engine`, decoded. Called after the BAR and IFB handling of recovery step 2; steps 1 and 3 (the
  // engine whose fault the context-switch-timeout recovery raised on purpose; the channel group owning `fault.instance`) are the
  // receiver's, outside the interrupt routine.
  virtual void mmu_fault(const nv_memfifo::NvMemFifoMmuFault& fault) = 0;
  // Fault unit 0x04 (bar = 1) or 0x05 (bar = 2): rewrite 0x001704 / 0x001714 with the binding of 7.4 step 5 and flush twice. The flush
  // waits, so it is not done in the interrupt routine.
  virtual void rebind_bar(uint32_t bar) = 0;
  // PBDMA INTR_0 DEVICE: a method for a software object. True when handled (it is then not reported).
  virtual bool software_method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) = 0;
  // A PBDMA interrupt that is not a handled software method. `fatal`: a bit of 0xc67fe000 is set and the channel must be stopped and
  // its work killed (15.7).
  virtual void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) = 0;
  // SCHED_ERROR CTXSW_TIMEOUT: recovery of 15.7.
  virtual void ctxsw_timeout() = 0;
  // RUNLIST: the runlists of `runlists` (0x002a00 bits) completed an update; wake their waiters.
  virtual void runlist_event(uint32_t runlists) = 0;
  // The non-stall bit: signal the non-stall event (semaphore NON_STALL_INTERRUPT).
  virtual void non_stall() = 0;

 protected:
  constexpr INvKeplerFifoEvents() = default;
  ~INvKeplerFifoEvents() = default;
};

struct NvKeplerFifoIntr {
  uint32_t status = 0;          // 0x002100 & 0x002140
  uint32_t handled = 0;         // bits handled and acknowledged
  uint32_t masked = 0;          // bits 14.3 does not name: acknowledged and disabled in 0x002140
  uint32_t bind_code = 0;       // BIND_ERROR: 0x00252c bits 7:0
  uint32_t sched_code = 0;      // SCHED_ERROR: 0x00254c bits 7:0
  uint32_t chsw_status = 0;     // CHSW_ERROR: 0x00256c as read (written back)
  uint32_t dropped_units = 0;   // DROPPED_MMU_FAULT: 0x00259c as read
  uint32_t fault_units = 0;     // MMU_FAULT: the units read and acknowledged
  uint32_t pbdmas = 0;          // PBDMA_INTR: 0x0025a0 as read
  uint32_t fatal_pbdmas = 0;
  uint32_t software_methods = 0;
  uint32_t runlists = 0;        // RUNLIST: 0x002a00 as read (written back)
  bool pio_error = false, fb_flush_timeout = false, lb_error = false, ctxsw_timeout = false, non_stall = false;
};

// One pass over 0x002100 & 0x002140 (14.3). DeviceLost (nothing written) for an all-ones status. `chip` gives the PBDMA count limit
// and the fault-unit decode.
[[nodiscard]] NvKeplerStatus nvk_fifo_intr(driver::IRegisterSpace& bar0, const NvKeplerFifoState& fifo, INvKeplerFifoEvents& events,
                                           NvKeplerFifoIntr* out);

// ---- ENGINE_STATUS (table 5.4a) ----

struct NvKeplerEngineStatus {
  bool busy = false, faulted = false, ctxsw = false, save = false, load = false;
  bool next_is_tsg = false, prev_is_tsg = false;
  uint32_t next_id = 0, prev_id = 0;
  uint32_t owner = 0;           // the channel or TSG that owns the engine (5.4a's rule)
  bool owner_is_tsg = false;
};
// Decodes ENGINE_STATUS. `gr_loading`: whether PGRAPH is loading a context (0x409808 bit 19 with NVIDIA's firmware, 0x40981c bit 6 with
// nouveau's; nvk_gr_ctxsw_loading), used only when both LOAD and SAVE are set. The owner is NEXT when BUSY and CTXSW are set and either
// only LOAD is set or both are set while PGRAPH loads; PREV in every other case.
NvKeplerEngineStatus nvk_engine_status_decode(uint32_t value, bool gr_loading);
// Reads ENGINE_STATUS of engine id `engine_id` (0x002640 + id * 8). Empty for an all-ones read or an id past 31.
[[nodiscard]] Optional<uint32_t> nvk_engine_status_read(driver::IRegisterSpace& bar0, uint32_t engine_id);
// 5.4a: whether PGRAPH's context switch is loading.
bool nvk_gr_ctxsw_loading(driver::IRegisterSpace& bar0, bool nvidia_firmware);

}  // namespace hardware::nv_kepler
