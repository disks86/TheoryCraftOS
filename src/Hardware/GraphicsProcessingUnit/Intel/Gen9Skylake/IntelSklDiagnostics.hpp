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

// What a Gen9 driver reads after an error interrupt or a hang (docs/Hardware/Intel/Gen9Skylake.md 5.2 and 6.3):
//
//  - the page-fault report: RING_FAULT (0x4094, one register for every engine) and FAULT_TLB_DATA0/1 (0x4B10, 0x4B14), decoded, and
//    cleared by a read-modify-write of bit 0 followed by a posting read;
//  - steered registers of one slice/subslice: the selector (0xFDC bits 27:26 slice, 25:24 subslice) is changed under the steering lock,
//    the register is read, and the selector is put back (IntelMemMcr does the sequence under its mutex). A fused-off or powered-down
//    instance reads zero, so the unit refuses to read one that the topology says is absent.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

// Section 5.2.
inline constexpr uint32_t kRingFault = 0x4094;
inline constexpr uint32_t kFaultTlbData0 = 0x4B10, kFaultTlbData1 = 0x4B14;
inline constexpr uint32_t kRingFaultValid = 1u << 0;

// RING_FAULT bits 2:1 (Registers companion, FAULT_REG).
enum class FaultType : uint8_t { InvalidPte = 0, InvalidPde = 1, InvalidPdpe = 2, InvalidPml4e = 3 };
const char* fault_type_name(FaultType type);

struct IntelSklFault {
  bool valid = false;        // bit 0
  FaultType type = FaultType::InvalidPte;   // bits 2:1
  uint32_t source = 0;       // bits 10:3: the unit that faulted
  uint32_t engine_id = 0;    // bits 16:12
  uint64_t address = 0;      // DATA0 bits 31:0 = address bits 43:12, DATA1 bits 3:0 = bits 47:44
  bool ggtt = false;         // DATA1 bit 4 (bit 11 of RING_FAULT is the pre-Gen8 meaning and is not used)
};
IntelSklFault decode_fault(uint32_t ring_fault, uint32_t tlb_data0, uint32_t tlb_data1);

// Reads the three registers (they are in the GT well). Dead when RING_FAULT reads all-ones.
[[nodiscard]] intel_mem::MemStatus read_fault(intel_mem::IntelMemUncore& uncore, IntelSklFault* out);
// Clears the report: read 0x4094, write it back with bit 0 cleared, posting read. Nothing is written when no fault is pending.
[[nodiscard]] intel_mem::MemStatus clear_fault(intel_mem::IntelMemUncore& uncore);

// Section 6.3: the offset ranges whose registers exist once per slice or subslice.
bool steered_register(uint32_t offset);

// The steering of a Gen9 GT: the memory-and-submission unit's MCR object made for the topology. The selector default (first enabled
// slice and subslice) is part of the GT workaround list (16.1, IntelSklWorkarounds); this class does the explicit reads.
class IntelSklSteering {
 public:
  IntelSklSteering(intel_mem::IntelMemUncore& uncore, const IntelSklTopology& topology);
  IntelSklSteering(const IntelSklSteering&) = delete;
  IntelSklSteering& operator=(const IntelSklSteering&) = delete;

  // The DSS mask the MCR object is given: bit (slice * 4 + subslice) for each enabled subslice of an enabled slice.
  static uint64_t dss_mask(const IntelSklTopology& topology);
  // Whether the instance exists (an enabled slice, an enabled subslice in it).
  bool present(uint32_t slice, uint32_t subslice) const;

  // One instance of a steered register. BadArgument for an offset outside the steered ranges, Invalid for an absent instance.
  [[nodiscard]] intel_mem::MemStatus read_instance(uint32_t offset, uint32_t slice, uint32_t subslice, uint32_t* value);
  // Every present instance into `values[slice][subslice]` (0 where absent), as hang diagnosis wants for INSTDONE and the row/sampler
  // state. Stops at the first failure.
  [[nodiscard]] intel_mem::MemStatus read_all(uint32_t offset, uint32_t (&values)[kMaxSlices][kMaxSubslices]);
  // A write to every copy (a plain write reaches all of them, 6.3).
  [[nodiscard]] intel_mem::MemStatus write_all(uint32_t offset, uint32_t value);

  intel_mem::IntelMemMcr& mcr() { return mcr_; }

 private:
  IntelSklTopology topology_;
  intel_mem::IntelMemMcr mcr_;
};

}  // namespace hardware::intel_skl
