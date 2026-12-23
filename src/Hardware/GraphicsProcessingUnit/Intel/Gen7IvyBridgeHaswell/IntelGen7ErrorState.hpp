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

// Error state after an engine error or a hang (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 14 "Error state"): the register
// capture of the kernel's Gen7 hang report (per engine and global, every fence as a 64-bit value, Bay Trail's FORCEWAKE_VLV in place
// of FORCEWAKE_MT), the four page-fault registers read by address (section 5: their engine assignment differs between sources, so each
// is reported by its address), and the clearing of the error registers (PGTBL_ER, RING_IPEIR, EIR with the stuck bits masked in EMR,
// the fault registers). Gen7ErrorLog keeps one capture until it is read and cleared (section 15 hang policy item 6).
//
// The memory copies of a hang report (the guilty batch, the ring contents, the context image) need the objects of the request and are
// made by the hang recovery (status file item K2), not here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kMaxFences = 32;
inline constexpr uint32_t kFaultRegisters = 4;
inline constexpr uint32_t kFaultValid = 1u << 0;
inline constexpr uint32_t kRingCcid = 0x180;           // engine-relative (render: 0x2180)
inline constexpr uint32_t kEmr = 0x20b4;
inline constexpr uint32_t kFenceRegGen6 = 0x100000;    // + 8n, 64 bits

// The registers of one engine, in the order of the section 14 table.
struct Gen7EngineError {
  bool present = false;
  uint32_t psmi_ctl = 0, fault = 0, esr = 0, dma_fadd = 0, ipeir = 0, ipehr = 0, instps = 0, bbaddr = 0, bbstate = 0;
  uint32_t instdone = 0;
  uint32_t sc_instdone = 0, sampler_instdone = 0, row_instdone = 0;   // render only
  uint32_t instpm = 0, acthd = 0, start = 0, head = 0, tail = 0, ctl = 0, mi_mode = 0, hws_pga = 0, mode = 0, pp_dir_base = 0;
  uint32_t ccid = 0;                                                  // render only (the only engine with a context image)
};

// One page-fault register, by address (section 5).
struct Gen7FaultRecord {
  uint32_t address = 0;
  uint32_t value = 0;
  bool valid() const { return (value & kFaultValid) != 0; }
  uint32_t page() const { return value & 0xfffff000u; }
  bool ggtt() const { return (value & (1u << 11)) != 0; }
  uint32_t source() const { return (value >> 3) & 0xffu; }
  uint32_t type() const { return (value >> 1) & 0x3u; }   // 0 PTE not valid, 1 invalid PDE, 2 directory not loaded, 3 both
};

struct Gen7ErrorState {
  Gen7EngineError engine[kEngineCount];
  uint32_t gtier = 0, eir = 0, pgtbl_er = 0, forcewake = 0, error_gen6 = 0, done_reg = 0, gam_ecochk = 0, gac_eco_bits = 0;
  uint64_t fence[kMaxFences] = {};
  uint32_t fence_count = 0;
  Gen7FaultRecord faults[kFaultRegisters];
  uint32_t fault_count = 0;
  uint32_t eir_stuck = 0;        // EIR bits still set after the clear (masked in EMR)
};

// The fault register addresses the chip has (render, video, blitter; Haswell's 0x4394 too), in address order.
uint32_t fault_register_count(const Gen7Variant& variant);
uint32_t fault_register(uint32_t index);

// Reads every register of the list. NoWake if one could not be reached (the capture is then incomplete and should not be kept); Dead if
// GTIER and EIR both read all-ones.
[[nodiscard]] intel_mem::MemStatus capture_error_state(IIntelGen7Mmio& mmio, const Gen7Variant& variant, Gen7ErrorState* out);
// The clearing of section 14: PGTBL_ER written back, each engine's RING_IPEIR written back, EIR written back and read again, the bits
// that stayed set added to EMR (no interrupt storm), each fault register written back with bit 0 cleared and read. `state` gives the
// values captured (and gets `eir_stuck`).
[[nodiscard]] intel_mem::MemStatus clear_error_registers(IIntelGen7Mmio& mmio, const Gen7Variant& variant, Gen7ErrorState* state);

// One kept capture (thread-safe).
class Gen7ErrorLog {
 public:
  // Keeps `state` unless one is already kept (false then: the first error of a burst is the useful one).
  bool store(const Gen7ErrorState& state);
  // A copy of the kept capture (false if none).
  [[nodiscard]] bool read(Gen7ErrorState* out) const;
  void clear();
  bool has() const;
  uint32_t dropped() const;   // captures refused since the last clear

 private:
  mutable kernel::Mutex mutex_;
  Gen7ErrorState state_;
  bool has_ = false;
  uint32_t dropped_ = 0;
};

}  // namespace hardware::intel_gen7
