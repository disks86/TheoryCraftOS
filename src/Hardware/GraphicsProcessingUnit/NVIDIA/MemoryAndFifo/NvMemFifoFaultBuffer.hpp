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

// MMU fault buffers (docs/Hardware/Nvidia/MemoryAndFifo.md 14.5, register table of section 5): the GV100+ non-replayable (0) and
// replayable (1) buffers at 0x100e24 + 0x14b (TU102+: 0xb83000 + 0x20b) with their sizing through SET_DEFAULT, the enable order,
// disable, the GV100 interrupt bits and TU102 vectors, the processing loop from GET to PUT with overflow and GETPTR_CORRUPTED; the
// GP100 single replayable buffer at 0x002a70; and the replay and cancel invalidates for replayable faults.
//
// The buffer memory is the caller's (4 KiB aligned, entries x 32 bytes, mapped into BAR2 for the virtual address mode). process() runs
// in the MMU interrupt handler: no allocation, no sleeping. Not synchronized: one handler per buffer.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfFaultBufferNonReplayable = 0;
inline constexpr uint32_t kNvmfFaultBufferReplayable = 1;
inline constexpr uint32_t kNvmfFaultBufferEnable = 0x80000000u;      // SIZE bit 31
inline constexpr uint32_t kNvmfFaultBufferSetDefault = 0x40000000u;  // SIZE bit 30
inline constexpr uint32_t kNvmfFaultBufferOverflowIntr = 0x20000000u;  // SIZE bit 29
inline constexpr uint32_t kNvmfFaultBufferOverflow = 0x80000000u;    // GET/PUT bit 31
inline constexpr uint32_t kNvmfFaultBufferCorrupted = 0x40000000u;   // GET/PUT bit 30
inline constexpr uint32_t kNvmfFaultBufferIndexMask = 0x000fffffu;   // [19:0]

// The five registers of one buffer.
struct NvMemFifoFaultBufferRegisters {
  uint32_t lo = 0;
  uint32_t hi = 0;
  uint32_t get = 0;
  uint32_t put = 0;
  uint32_t size = 0;
};
// GV100 (0x100e24 + 0x14b) and TU102+ without GSP (0xb83000 + 0x20b), b = 0 or 1. Empty elsewhere.
[[nodiscard]] Optional<NvMemFifoFaultBufferRegisters> nvmf_fault_buffer_registers(const NvMemFifoChip& chip, uint32_t buffer);
// Buffers the chip has for the host: 2 on GV100+ (non-GSP), 1 on GP100-GP10x (the replayable one, below), 0 otherwise.
uint32_t nvmf_fault_buffer_count(const NvMemFifoChip& chip);

// Sizing: SIZE bit 30 SET_DEFAULT loads the hardware's default count into [19:0], which is read back. Empty on a chip without the
// buffer, a dead GPU or a count of 0.
[[nodiscard]] Optional<uint32_t> nvmf_fault_buffer_default_entries(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t buffer);
// entries x 32, the size to allocate (4 KiB aligned). Empty for 0 or more than [19:0] holds.
[[nodiscard]] Optional<uint64_t> nvmf_fault_buffer_bytes(uint32_t entries);

// Where the buffer is: its BAR2 virtual address (ADDR_MODE 0, what nouveau uses), or a physical address with aperture and VOL.
struct NvMemFifoFaultBufferPlacement {
  uint64_t address = 0;                         // 4 KiB aligned
  bool physical = false;
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;   // physical only: VRAM, coherent or non-coherent system memory
  bool volatile_ = false;                       // physical only
};
// The enable sequence of 14.5: SIZE from ENABLE to SET_DEFAULT (mask 0xc0000000 -> 0x40000000), HI, LO, then SIZE bit 31. False for a
// chip or buffer without registers, a misaligned address, or a peer aperture.
[[nodiscard]] bool nvmf_fault_buffer_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t buffer,
                                            const NvMemFifoFaultBufferPlacement& placement);
// Clears SIZE bit 31.
[[nodiscard]] bool nvmf_fault_buffer_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t buffer);

// GV100 MMU interrupt bits (0x100a20 status, 0x100a2c enable set, 0x100a34 enable clear).
inline constexpr uint32_t kNvmfGv100MmuIntr = 0x100a20;
inline constexpr uint32_t kNvmfGv100MmuIntrEnableSet = 0x100a2c;
inline constexpr uint32_t kNvmfGv100MmuIntrEnableClear = 0x100a34;
inline constexpr uint32_t kNvmfGv100MmuIntrInfoFault = 1u << 31;
inline constexpr uint32_t kNvmfGv100MmuIntrBuffer0 = 1u << 29;
inline constexpr uint32_t kNvmfGv100MmuIntrBuffer1 = 1u << 27;
// TU102+: the interrupt-tree vectors of the info fault (0x100ee0 [15:0]) and of fault buffer i (0x100ee4 + 4i, [31:16]).
struct NvMemFifoFaultVectors {
  uint32_t info = 0;
  uint32_t buffer[2] = {};
};
[[nodiscard]] Optional<NvMemFifoFaultVectors> nvmf_tu102_fault_vectors(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

// What process() hands over, one fault at a time.
class INvMemFifoFaultSink {
 public:
  virtual void fault(uint32_t buffer, const NvMemFifoMmuFault& fault) = 0;

 protected:
  constexpr INvMemFifoFaultSink() = default;
  ~INvMemFifoFaultSink() = default;
};

struct NvMemFifoFaultBufferReport {
  uint32_t processed = 0;        // valid entries handed to the sink
  uint32_t skipped = 0;          // entries between GET and PUT whose VALID bit was clear
  bool overflow = false;         // entries were dropped (cleared after consuming)
  bool corrupted = false;        // GETPTR_CORRUPTED (cleared; GET restarted at PUT)
  bool bad_put = false;          // PUT outside the buffer: nothing processed
  bool device_gone = false;
};

// One fault buffer as the host consumes it (GV100+ buffer 0 or 1, or the GP100 replayable buffer).
class NvMemFifoFaultBuffer {
 public:
  // `memory` is the CPU's view of the buffer (entries x 32 bytes). False for a chip or buffer without one, or a view shorter than that.
  [[nodiscard]] bool initialize(const NvMemFifoChip& chip, uint32_t buffer, ByteView memory, uint32_t entries);
  // Reads GET and PUT; hands every valid entry from GET to PUT to `sink`, clears its VALID bit and writes the advanced GET back after
  // each entry (wrapping at `entries`); then clears OVERFLOW and GETPTR_CORRUPTED (write 1 to GET). False when not initialized.
  [[nodiscard]] bool process(driver::IRegisterSpace& bar0, INvMemFifoFaultSink& sink, NvMemFifoFaultBufferReport* report);
  uint32_t entries() const { return entries_; }

 private:
  NvMemFifoChip chip_;
  uint32_t buffer_ = 0;
  ByteView memory_;
  uint32_t entries_ = 0;
  uint32_t get_register_ = 0;
  uint32_t put_register_ = 0;
  bool gp100_ = false;
  bool ready_ = false;
};

// ---- GP100-GP10x: the single replayable buffer ----

inline constexpr uint32_t kNvmfGp100FaultBufferLo = 0x002a70;       // address low | 1 = enable
inline constexpr uint32_t kNvmfGp100FaultBufferHi = 0x002a74;
inline constexpr uint32_t kNvmfGp100FaultBufferEntries = 0x002a78;
inline constexpr uint32_t kNvmfGp100FaultBufferGet = 0x002a7c;
inline constexpr uint32_t kNvmfGp100FaultBufferPut = 0x002a80;
// HI, the entry count, then LO | 1 (enable last). Physical or BAR2 address as the caller has it (GP10B: physical). False outside
// GP100-GP10x, for a misaligned address or no entries.
[[nodiscard]] bool nvmf_gp100_fault_buffer_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t address, uint32_t entries);
[[nodiscard]] bool nvmf_gp100_fault_buffer_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

// ---- Replayable faults ----

// After the faulting pages were made valid: the invalidate that makes the GPU retry every faulted access (type 0x0b: ALL_VA | ALL_PDB
// | REPLAY START). For nvmf_tlb_invalidate.
NvMemFifoInvalidate nvmf_fault_replay_invalidate();
// For a fault that cannot be resolved: CANCEL_TARGETED (0x1b | hub << 20 | GPC << 15 | client << 9). Empty when the client does not fit
// the 6-bit cancel field.
[[nodiscard]] Optional<NvMemFifoInvalidate> nvmf_fault_cancel_invalidate(const NvMemFifoMmuFault& fault);
// GP100: the cancel is only sent when the faulting context is the one loaded in GR; FECS's current context must equal this value
// ((instance >> 12) | (aperture << 28) | 0x80000000).
uint32_t nvmf_gp100_fecs_context(uint64_t instance, uint8_t aperture);

}  // namespace hardware::nv_memfifo
