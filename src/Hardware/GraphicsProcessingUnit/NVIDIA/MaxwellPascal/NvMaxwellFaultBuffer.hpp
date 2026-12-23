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

// The replayable fault buffer of Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 5.7; GP100, the GP102 family and GP10B): its sizing
// from 0x002a78, the enable with the BAR2 virtual address (dGPUs) or the physical address (GP10B), the PMC interrupt bit 9, the decoder of
// the 32-byte Pascal entry (the UVM class header layout the document gives, which differs from Volta's), and the consumer loop from GET
// to PUT. MemoryAndFifo's fault buffer decodes the Volta layout (as nouveau does), so the entry decoder is this unit's own.
//
// The client names of 14.3 (hub and GPC lists) are shared with the PFIFO fault units.
//
// process() may run in the interrupt routine: it only reads the buffer and BAR0 and writes GET; no allocation, no sleeping. The buffer's CPU
// view must see the GPU's writes without a cache operation (coherent system memory, or VRAM through BAR1/BAR2). One consumer at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kFaultBufferLo = 0x002a70, kFaultBufferHi = 0x002a74, kFaultBufferEntries = 0x002a78;
inline constexpr uint32_t kFaultBufferGet = 0x002a7c, kFaultBufferPut = 0x002a80;
inline constexpr uint32_t kFaultBufferEnable = 1u << 0;
inline constexpr uint32_t kFaultEntryBytes = 32;
inline constexpr uint32_t kFaultEntryValid = 1u << 31;   // dword 7
inline constexpr uint32_t kFaultBufferMaxEntries = 1u << 20;   // a sanity bound on the count register (32 MiB of entries)

// One entry of 5.7.
struct NvMaxwellReplayableFault {
  uint8_t instance_aperture = 0;   // 0 VRAM, 2 coherent, 3 non-coherent system memory
  uint64_t instance = 0;           // the faulting context's instance block (bits 63:12)
  uint64_t address = 0;            // the faulting virtual address
  uint64_t timestamp = 0;
  uint8_t type = 0;                // dword 7 bits 4:0
  uint8_t client = 0;              // bits 14:8
  uint8_t access = 0;              // bits 18:16
  bool hub = false;                // bit 20: a hub client (else GPC)
  uint8_t gpc = 0;                 // bits 28:24
  bool valid = false;              // bit 31
};
// Decodes the eight dwords of an entry. BadArgument for a view shorter than 32 bytes or a null output. Every field is taken as the
// hardware wrote it; undefined values show up through the name functions (nullptr).
[[nodiscard]] NvMaxwellStatus nvmaxwell_decode_fault_entry(ConstByteView entry, NvMaxwellReplayableFault* out);

// Names (nullptr for a value the document does not define).
const char* nvmaxwell_fault_type_name(uint32_t type);       // 5.7 dword 7 bits 4:0
const char* nvmaxwell_fault_access_name(uint32_t access);   // 0 read, 1 write, 2 atomic, 3 prefetch
const char* nvmaxwell_hub_client_name(uint32_t client);     // 14.3, 0x00..0x1f
const char* nvmaxwell_gpc_client_name(uint32_t client);     // 14.3, 0x00..0x24
inline const char* nvmaxwell_fault_client_name(const NvMaxwellReplayableFault& f) {
  return f.hub ? nvmaxwell_hub_client_name(f.client) : nvmaxwell_gpc_client_name(f.client);
}

// What process() hands over.
class INvMaxwellFaultSink {
 public:
  virtual void fault(const NvMaxwellReplayableFault& fault) = 0;

 protected:
  constexpr INvMaxwellFaultSink() = default;
  ~INvMaxwellFaultSink() = default;
};

struct NvMaxwellFaultBufferReport {
  uint32_t processed = 0;        // valid entries handed to the sink (and their valid bit cleared)
  bool waiting = false;          // stopped at an entry between GET and PUT whose valid bit is still clear (not written yet)
  bool bad_put = false;          // PUT outside the buffer: nothing consumed
  bool bad_get = false;          // GET outside the buffer: restarted at PUT
};

// Sizing (5.7): the entry count register and the bytes to allocate (entries x 32, rounded up to 4 KiB). Unsupported before Pascal;
// DeviceLost / PrivError for a dead read; BadArgument for a count of 0 or above kFaultBufferMaxEntries.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fault_buffer_size(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t* entries,
                                                          uint64_t* bytes);

class NvMaxwellReplayableFaultBuffer {
 public:
  // `memory` is the CPU's view of the buffer, `address` where the GPU writes it: a BAR2 virtual address on the dGPUs, the physical (IOMMU)
  // address on GP10B; 4 KiB aligned. Writes 0x002a74 = address bits 63:32, then 0x002a70 = bits 31:12 | 1, then allows PMC bit 9
  // (REPLAYABLE_FAULT) on leaf 0. BadArgument for a misaligned address, a view shorter than entries x 32 or a count of 0; Unsupported
  // before Pascal. GET is started at the hardware's PUT.
  [[nodiscard]] NvMaxwellStatus enable(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellInterrupts& interrupts, ByteView memory,
                                       uint64_t address, uint32_t entries);
  // Blocks PMC bit 9, then clears the enable bit of 0x002a70.
  [[nodiscard]] NvMaxwellStatus disable(driver::IRegisterSpace& bar0, NvMaxwellInterrupts& interrupts);
  // The consumer: every valid entry from GET to PUT goes to `sink`, its valid bit is cleared, and GET is written once at the end.
  // DeviceLost / PrivError for a dead GET or PUT; BadArgument when not enabled.
  [[nodiscard]] NvMaxwellStatus process(driver::IRegisterSpace& bar0, INvMaxwellFaultSink& sink, NvMaxwellFaultBufferReport* report);
  bool enabled() const { return enabled_; }
  uint32_t entries() const { return entries_; }

 private:
  ByteView memory_;
  uint32_t entries_ = 0;
  bool enabled_ = false;
};

}  // namespace hardware::nv_maxwell
