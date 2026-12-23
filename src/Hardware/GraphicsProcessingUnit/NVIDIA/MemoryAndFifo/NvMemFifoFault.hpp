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

// MMU fault reports of every generation (docs/Hardware/Nvidia/MemoryAndFifo.md 14.3-14.5, 4.x register tables; names from the Tables
// companion section 2 through NvMemFifoFaultNames.hpp):
//
//   NV50 family   the PFB VM trap: six words read through 0x100c90/0x100c94 (nvmf_nv50_vm_trap), 4- or 8-bit fields by chipset.
//   GF100-GP10x   the PFIFO fault units: 0x002800 + 0x10u (instance, VA low/high, type), the type fields per generation.
//   GV100+        32-byte fault-buffer entries, and the "info fault" registers (GV100 0x100e4c-0x100e60, TU102+ 0xb83080-0xb83094)
//                 with the same fields; the TU102+ MMU fault status word 0xb83094.
//
// Decoding is pure; the read-out functions only read (and the NV50 trap acknowledges itself, as the sequence demands). Acknowledging a
// fault unit and the buffers' GET pointers is the interrupt handlers' (NvMemFifoInterrupt).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// ---- NV50 family (14.3) ----

inline constexpr uint32_t kNvmfNv50VmTrap = 0x100c90;
inline constexpr uint32_t kNvmfNv50VmTrapData = 0x100c94;

struct NvMemFifoNv50Trap {
  uint32_t words[6] = {};     // trap[0..5] as read
  uint32_t engine = 0;
  uint32_t reason = 0;
  uint32_t client = 0;
  uint32_t subclient = 0;
  uint64_t instance = 0;      // ((trap[2] << 16) | trap[1]) << 12
  uint64_t address = 0;       // (trap[5] & 0xff) << 32 | (trap[4] & 0xffff) << 16 | (trap[3] & 0xffff)
  bool read = false;          // trap[5] bit 8; else a write
  const char* engine_name = "UNKNOWN";
  const char* reason_name = "UNKNOWN";
  // The engine's sub-table (PFIFO, BAR) names the client field; else vm_client names it and its sub-table (DISPATCH, CCACHE, PROP)
  // names the subclient field. Null where there is no sub-table.
  const char* client_name = "UNKNOWN";
  const char* subclient_name = nullptr;
};
// Whether the chip packs the trap's first word as four 4-bit fields: chipsets below 0xa3, and 0xaa/0xac (14.3 step 4).
bool nvmf_nv50_trap_narrow(const NvMemFifoChip& chip);
// Decodes the six words. False outside the NV50 family.
[[nodiscard]] bool nvmf_nv50_decode_trap(const NvMemFifoChip& chip, const uint32_t (&words)[6], NvMemFifoNv50Trap* out);
// The read-out sequence: 0x100c90 bit 31 clear means no trap (false, nothing written); else the six words through the index register,
// the acknowledgement (idx | 0x80000000), and the decode. False outside the NV50 family too.
[[nodiscard]] bool nvmf_nv50_vm_trap(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoNv50Trap* out);

// ---- GF100 and later (14.4, 14.5) ----

// One MMU fault, from a GF100-GP10x fault unit, a GV100+ fault-buffer entry or the GV100+ info-fault registers.
struct NvMemFifoMmuFault {
  uint32_t engine = 0;              // the MMU engine (fault) id: the fault unit before GV100
  uint32_t client = 0;
  bool hub = false;                 // a hub client (else a GPC client, `gpc` valid)
  uint32_t gpc = 0;
  uint32_t access = 0;              // GF100-GM20x: 0 read, 1 write; GP100+: the access type of 14.5
  uint32_t reason = 0;              // the fault type
  uint64_t instance = 0;            // the faulting context's instance block
  uint8_t instance_aperture = 0;    // GV100+: 0 VRAM, 2 coherent, 3 non-coherent system memory; GF100-GP10x: 0 (not reported)
  uint64_t address = 0;             // the faulting address, 4 KiB granular on GV100+
  uint8_t address_aperture = 0;     // GV100+: the aperture of a physical access
  uint64_t timestamp = 0;           // fault-buffer entries only
  bool replayable = false;          // GV100+ entries: REPLAYABLE_FAULT
  bool replayable_enabled = false;  // GV100+: REPLAYABLE_FAULT_EN of the instance block
  bool valid = true;                // GV100+ entries: VALID
  const char* engine_name = "UNKNOWN";   // "UNKNOWN": look the id up in PTOP (the engine's "fault id")
  const char* reason_name = "UNKNOWN";
  const char* client_name = "UNKNOWN";
  const char* access_name = "UNKNOWN";
  bool write() const;               // the access wrote (or was an atomic)
  bool physical() const { return access >= 8; }   // GV100+ physical access types 8-0xb
};

// GF100-GP10x fault units (0x002800 + 0x10u).
inline constexpr uint32_t kNvmfFaultUnits = 0x002800;
inline constexpr uint32_t kNvmfFaultUnitPending = 0x00259c;
// Decodes a fault unit's four words (instance >> 12, VA low, VA high, type). False outside GF100-GP10x.
[[nodiscard]] bool nvmf_decode_fault_unit(const NvMemFifoChip& chip, uint32_t unit, uint32_t instance_word, uint32_t va_lo, uint32_t va_hi,
                                          uint32_t type, NvMemFifoMmuFault* out);
// Reads and decodes fault unit `unit` (0-31). False outside GF100-GP10x or for a unit past 31. Acknowledging (BIT(u) to 0x00259c) is
// the caller's.
[[nodiscard]] bool nvmf_read_fault_unit(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t unit, NvMemFifoMmuFault* out);

// GV100+ fault-buffer entries (32 bytes).
inline constexpr uint32_t kNvmfFaultEntryBytes = 32;
inline constexpr uint32_t kNvmfFaultEntryValid = 0x80000000u;   // info1 bit 31, at +0x1c
// Decodes the entry at the start of `entry` (GV100+, and the GP100-GP10x replayable buffer). False for a view shorter than 32 bytes or a
// chip without fault buffers.
[[nodiscard]] bool nvmf_decode_fault_entry(const NvMemFifoChip& chip, ConstByteView entry, NvMemFifoMmuFault* out);

// The GV100+ info-fault registers (one fault that went to neither buffer).
struct NvMemFifoInfoFaultRegisters {
  uint32_t address_lo = 0;
  uint32_t address_hi = 0;
  uint32_t info0 = 0;
  uint32_t instance_hi = 0;
  uint32_t info1 = 0;
  uint32_t clear = 0;        // where the clear (0x80000000) is written: GV100 0x100e60, TU102+ the status word 0xb83094
};
// GV100 or TU102+ (non-GSP); empty otherwise.
[[nodiscard]] Optional<NvMemFifoInfoFaultRegisters> nvmf_info_fault_registers(const NvMemFifoChip& chip);
// Decodes the five info-fault words (info0: [31:12] instance low, [11:10] aperture, [8:0] engine; info1 as the buffer entry's).
[[nodiscard]] bool nvmf_decode_info_fault(const NvMemFifoChip& chip, uint32_t address_lo, uint32_t address_hi, uint32_t info0,
                                          uint32_t instance_hi, uint32_t info1, NvMemFifoMmuFault* out);
// Reads the info fault. TU102+: false when the status word's VALID (bit 31) is clear. GV100 has no valid bit outside the interrupt
// status (0x100a20 bit 31), which the caller has checked. False on chips without the registers.
[[nodiscard]] bool nvmf_read_info_fault(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoMmuFault* out);
// Writes the clear (0x80000000). False on chips without the registers.
[[nodiscard]] bool nvmf_clear_info_fault(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

// TU102+ MMU fault status (0xb83094).
inline constexpr uint32_t kNvmfTu102FaultStatus = 0xb83094;
struct NvMemFifoFaultStatus {
  uint8_t dropped = 0;              // bits 0-7: 0 BAR1 phys, 1 BAR1 virt, 2 BAR2 phys, 3 BAR2 virt, 4 IFB phys, 5 IFB virt, 6/7 other
  bool replayable_pending = false;      // 8
  bool non_replayable_pending = false;  // 9
  bool replayable_error = false;        // 10
  bool non_replayable_error = false;    // 11
  bool replayable_overflow = false;     // 12
  bool non_replayable_overflow = false; // 13
  bool replayable_getptr_corrupted = false;      // 14
  bool non_replayable_getptr_corrupted = false;  // 15
  uint8_t busy_type = 0;                // [29:28]
  bool busy = false;                    // 30
  bool info_valid = false;              // 31
};
NvMemFifoFaultStatus nvmf_decode_fault_status(uint32_t value);
// The name of dropped-fault bit `bit` (0-7).
const char* nvmf_dropped_fault_name(uint32_t bit);

// GV100's fixed MMU engine ids that the generated gv100 table does not list (14.5: GSP, NVDEC, NVENC0-2, SEC, CE0-CE8, graphics).
const char* nvmf_gv100_fixed_engine_name(uint32_t engine);

}  // namespace hardware::nv_memfifo
