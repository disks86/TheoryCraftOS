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

// The interrupt hierarchy of docs/Hardware/Intel/Gen12XeLP.md section 14 on top of the wave 1 IntelMemInterrupts (which owns the GT part:
// the per-class enables, the per-instance masks, the DW banks with the selector/identity handshake, RING_IMR):
//
//  - the top level: GFX_MSTR_IRQ (0x190010) on the integrated parts, the master tile register (0x190008) in front of it on DG1;
//  - the GuC's events (0x190038 / 0x1900e8, bit 15 of the GuC field) when the GuC is loaded;
//  - GU misc (0x444f0...: bit 27, the GSE / OpRegion event), set up before the master enable and acknowledged by the handler;
//  - the display (bit 16) and PCU (bit 30) bits of the master value, reported to the caller, which owns those handlers.
//
// The handler is split as the wave 1 class is: fast_check() is the interrupt routine (register accesses only, no lock, no wait) and leaves
// the master disabled when something is pending; service() is the thread half (the identity poll waits up to 100 us) and enables the
// master again at the end (14.2 handler step 4).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

struct XeLpInterruptConfig {
  bool guc_loaded = false;        // the GuC runs (HuC authentication or submission): its events are enabled
  bool guc_submission = false;    // engines raise only the user interrupt (14.2); otherwise execlist events
};

// What fast_check() found.
struct XeLpPending {
  uint32_t tile = 0;     // DG1: the master tile register as read (bit 0: tile 0); 0 on integrated parts
  uint32_t master = 0;   // GFX_MSTR_IRQ as read
};

struct XeLpInterruptReport {
  intel_mem::InterruptReport gt;   // engine, GuC ("other" class) and power-management events
  bool display = false;            // master bit 16: the display handler must run
  bool pcu = false;                // master bit 30
  uint32_t gu_misc = 0;            // GU_MISC_IIR as read and acknowledged (bit 27: GSE)
};

class IntelXeLpInterrupts {
 public:
  static constexpr uint32_t kMasterEnable = 1u << 31;
  static constexpr uint32_t kMasterDisplay = 1u << 16, kMasterGuMisc = 1u << 29, kMasterPcu = 1u << 30;
  static constexpr uint32_t kTile0 = 1u << 0;
  static constexpr uint32_t kGuMiscGse = 1u << 27;
  static constexpr uint32_t kGucToHost = 1u << 15;   // in the GuC field (bits 31:16 of 0x190038 / 0x1900e8)
  static constexpr uint16_t kExeclistEvents = 0x0909;   // user, CS error, context switch, semaphore wait

  IntelXeLpInterrupts(intel_mem::IntelMemUncore& uncore, const XeLpIdentity& identity, const XeLpTopology& topology,
                      const XeLpInterruptConfig& config);
  IntelXeLpInterrupts(const IntelXeLpInterrupts&) = delete;
  IntelXeLpInterrupts& operator=(const IntelXeLpInterrupts&) = delete;

  // 14.2 "disable everything": the master (and DG1's tile register) 0, every enable 0, every mask all-ones (the wave 1 reset), GU misc
  // disabled and masked with anything pending cleared. Dead if the device does not answer.
  [[nodiscard]] intel_mem::MemStatus disable();
  // 14.2 "enable": the GuC events when it is loaded, GU misc bit 27 unmasked and enabled, then the engine events and masks and the master
  // enable (wave 1), on DG1 the tile register's enable as well, and a read to post it.
  [[nodiscard]] intel_mem::MemStatus enable();

  // The interrupt routine (14.2 handler step 1). True if the GT has something pending: the master stays disabled until service().
  // False if not ours (the master is enabled again at once) or the device reads all-ones (`pending->master` all-ones then).
  [[nodiscard]] bool fast_check(XeLpPending* pending);
  // The thread half: steps 2 to 4. Dead if the device stopped answering (the master is left disabled).
  [[nodiscard]] intel_mem::MemStatus service(const XeLpPending& pending, XeLpInterruptReport* report);

  intel_mem::IntelMemInterrupts& gt() { return gt_; }
  bool dg1() const { return dg1_; }

 private:
  void enable_master();

  intel_mem::IntelMemUncore& uncore_;
  bool dg1_;
  XeLpInterruptConfig config_;
  intel_mem::IntelMemInterrupts gt_;
};

// The wave 1 configuration for this part: the present engines, execlist events unless the GuC submits, no power-management events
// until RPS enables them (14.2).
intel_mem::InterruptConfig interrupt_config(const XeLpTopology& topology, const XeLpInterruptConfig& config);

}  // namespace hardware::intel_xelp
