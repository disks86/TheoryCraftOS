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

// MMU faults of 9.7 (docs/Hardware/Nvidia/TuringAndLater.md) as this unit handles them without GSP-RM:
//
// - The MMU engine ID of a fault decoded from the chip's own table (TuringAndLater.Registers.md: TU102 for TU10x/TU11x, GA100 for GA100,
//   GA10x and AD10x, GH100 for Hopper), with NVIDIA's values: 8 PERF and 9 IFB (nouveau swaps them; 9.7 and 19 say to follow NVIDIA).
//   Blackwell has no published table: every ID decodes as Unknown there.
// - The recovery each fault asks for: BAR1/BAR2 faults rebind that BAR, an IFB fault is cleared by reading 0x001718, any other fault
//   recovers the TSG of the channel whose instance block matches (10.9, the caller's channel table).
// - Buffer 0 (non-replayable) set up as 9.7's steps 1-5 give it, through MemoryAndFifo's fault-buffer code (SET_DEFAULT sizing, the
//   enable order, the TU102 vectors), and drained in the MMU interrupt with each VALID entry decoded, handed on and its VALID bit cleared
//   (NVIDIA's rule, which 9.7 adopts). Buffer 1 (replayable) belongs to the VOLTA_FAULT_BUFFER_A user object and is not enabled here,
//   as nouveau leaves it.
//
// process() runs in the MMU interrupt: no allocation, no sleeping; one handler per buffer.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFaultBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

enum class NvTuringFaultSource : uint8_t {
  Unknown,
  Display,
  Gsp,
  Ptp,
  Pmu,
  Fla,
  Sec,
  Fsp,
  Perf,
  Ifb,
  Physical,
  Graphics,
  CopyEngine,   // GRCOPY is CE0
  Nvdec,
  Nvenc,
  Nvjpg,
  Ofa,
  Host,         // HOSTn: the PBDMA of runlist/channel n
  Bar1,         // BAR1 (function 0) or BAR1_FNn
  Bar2,
};
[[nodiscard]] const char* nv_turing_fault_source_name(NvTuringFaultSource source);

struct NvTuringFaultEngine {
  NvTuringFaultSource source = NvTuringFaultSource::Unknown;
  uint8_t instance = 0;   // CEn, NVDECn, NVENCn, NVJPGn, OFAn, PERFn, HOSTn, BAR1_FNn / BAR2_FNn
};
// Decodes a 9-bit MMU engine ID with the chip's table.
[[nodiscard]] NvTuringFaultEngine nv_turing_fault_engine(const NvTuringChip& chip, uint32_t mmu_engine_id);

enum class NvTuringFaultAction : uint8_t { RebindBar1, RebindBar2, ReadIfb, RecoverChannel };
[[nodiscard]] NvTuringFaultAction nv_turing_fault_action(const NvTuringFaultEngine& engine);

// The IFB fault is cleared by reading this register (9.7).
inline constexpr uint32_t kNvTuringIfbFaultClear = 0x001718;

enum class NvTuringFaultStatus : uint8_t { Ok, Unsupported, BadArgument, Dead };

// One decoded fault with the recovery it asks for.
struct NvTuringFault {
  nv_memfifo::NvMemFifoMmuFault entry;
  NvTuringFaultEngine engine;
  NvTuringFaultAction action = NvTuringFaultAction::RecoverChannel;
};

// What the driver does with each fault: rebind a BAR, or find the channel by `entry.instance` and recover its TSG. The IFB read is
// done before the sink is called.
class INvTuringFaultSink {
 public:
  virtual void fault(const NvTuringFault& fault) = 0;

 protected:
  constexpr INvTuringFaultSink() = default;
  ~INvTuringFaultSink() = default;
};

// Buffer 0 of 9.7 on a chip without GSP-RM.
class NvTuringFaultBuffer {
 public:
  // Step 1: the entry count the hardware reports after SET_DEFAULT, and the bytes to allocate (entries x 32, 4 KiB aligned by the
  // caller). Unsupported on GSP-only chips (GSP-RM owns the buffers), Dead for an all-ones read.
  [[nodiscard]] NvTuringFaultStatus size(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t* entries, uint64_t* bytes);
  // Steps 2-5: `memory` is the CPU's view of the buffer, `bar2_address` where it is mapped in BAR2 (4 KiB aligned); reads the vector.
  [[nodiscard]] NvTuringFaultStatus enable(const NvTuringChip& chip, driver::IRegisterSpace& bar0, ByteView memory, uint32_t entries,
                                           uint64_t bar2_address);
  [[nodiscard]] NvTuringFaultStatus disable(driver::IRegisterSpace& bar0);
  // The MMU interrupt for this buffer: every VALID entry from GET to PUT, decoded and classified; IFB faults cleared by the 0x001718
  // read. `report` gets MemoryAndFifo's counts (overflow, corruption).
  [[nodiscard]] NvTuringFaultStatus process(driver::IRegisterSpace& bar0, INvTuringFaultSink& sink,
                                            nv_memfifo::NvMemFifoFaultBufferReport* report);
  bool enabled() const { return enabled_; }
  uint32_t vector() const { return vector_; }   // the interrupt-tree vector of buffer 0 (0x100ee4 >> 16)
  uint32_t info_vector() const { return info_vector_; }   // the register path's vector (0x100ee0 & 0xffff)

 private:
  NvTuringChip chip_{};
  nv_memfifo::NvMemFifoChip mchip_{};
  nv_memfifo::NvMemFifoFaultBuffer buffer_;
  uint32_t vector_ = 0, info_vector_ = 0;
  bool enabled_ = false;
};

}  // namespace hardware::nv_turing
