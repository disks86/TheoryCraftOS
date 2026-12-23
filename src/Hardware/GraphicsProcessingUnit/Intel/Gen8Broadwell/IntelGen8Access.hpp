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

// The access patterns of docs/Hardware/Intel/Gen8Broadwell.md section 6 for the Gen8 unit:
//
//  - 6.2 register access start: every forcewake request cleared (masked 0xffff0000), the acknowledges read back, the uncore started
//    (Cherryview: the GTFIFOCTL stall bits; Gen8 has no GT FIFO otherwise). The wells themselves (the Broadwell single render domain
//    below 0x40000 with the GT_THREAD_STATUS wait, the Cherryview range table and the shadowed RING_TAIL / RPNSWREQ registers) are the
//    memory-and-submission unit's IntelMemForcewake and IntelMemUncore, checked by IntelGen8AccessTest against the tables of 6.2.
//  - 6.5 the Cherryview IOSF sideband for the GT (Punit, CCK, NC): IntelGen8Sideband is the memory-and-submission unit's
//    IIntelMemSideband over the DisplayLegacy unit's Sideband, so that the display and the GT share one doorbell lock (6.5: accesses
//    must be serialised).
//  - 9.2 the Cherryview GGTT update exclusion: IntelGen8Aperture is the only CPU path through BAR 2 in this unit; on Cherryview it takes
//    the GGTT's aperture lock, which IntelMemGgtt also takes around every entry update, so no aperture access overlaps an update.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// 6.2 at driver start and after resume: IntelMemForcewake::reset() (0xffff0000 to every request register), each acknowledge read back
// (all-ones: Dead), then IntelMemUncore::start(). Dead if the device does not answer; NoWake is never returned (nothing is woken).
[[nodiscard]] MemStatus gen8_start_register_access(intel_mem::IntelMemUncore& uncore);

// ---------------------------------------------------------------- 6.5
class IntelGen8Sideband final : public intel_mem::IIntelMemSideband {
 public:
  explicit IntelGen8Sideband(intel_display_legacy::Sideband& sideband) : sideband_(sideband) {}
  IntelGen8Sideband(const IntelGen8Sideband&) = delete;
  IntelGen8Sideband& operator=(const IntelGen8Sideband&) = delete;
  ~IntelGen8Sideband() = default;

  // One transaction with the unit's port and the register opcodes (0x06 read, 0x07 write: 6.5). False if the sideband failed; the status
  // of the last transaction tells why.
  [[nodiscard]] bool read(Unit unit, uint32_t reg, uint32_t* value) override;
  [[nodiscard]] bool write(Unit unit, uint32_t reg, uint32_t value) override;
  intel_display_legacy::SidebandStatus last_status() const {
    return static_cast<intel_display_legacy::SidebandStatus>(__atomic_load_n(&last_, __ATOMIC_RELAXED));
  }

  // The IOSF unit of a GT sideband target (6.5: Punit port 0x04, NC 0x11, CCK 0x14).
  static intel_display_legacy::IosfUnit unit_of(Unit unit);

 private:
  intel_display_legacy::Sideband& sideband_;
  uint8_t last_ = 0;   // a SidebandStatus (Ok)
};

// ---------------------------------------------------------------- 9.2
class IntelGen8Aperture {
 public:
  // `aperture` is the CPU mapping of BAR 2 (graphics address n at offset n). `ggtt` the device's GGTT.
  IntelGen8Aperture(driver::IRegisterSpace& aperture, intel_mem::IntelMemGgtt& ggtt) : aperture_(aperture), ggtt_(ggtt) {}
  IntelGen8Aperture(const IntelGen8Aperture&) = delete;
  IntelGen8Aperture& operator=(const IntelGen8Aperture&) = delete;

  // Copies through the aperture (dwords, then the bytes of an unaligned head or tail). BadArgument for a range outside the window or
  // wrapping. On Cherryview the whole copy holds the GGTT's aperture lock (9.2).
  [[nodiscard]] MemStatus write(uint64_t offset, ConstByteView data);
  [[nodiscard]] MemStatus read(uint64_t offset, ByteView data);
  bool serialized() const { return ggtt_.serialize_with_aperture(); }

 private:
  [[nodiscard]] bool in_window(uint64_t offset, uint64_t bytes) const;
  void copy_in(uint64_t offset, ConstByteView data);
  void copy_out(uint64_t offset, ByteView data);

  driver::IRegisterSpace& aperture_;
  intel_mem::IntelMemGgtt& ggtt_;
};

}  // namespace hardware::intel_gen8
