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
// The GFX8 interrupt handler ring (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 14, 7.8 "Iceland IH"): the 16-byte entry, the two
// bring-up forms (Tonga / Fiji / Polaris / VegaM with the IH doorbell; Carrizo / Stoney / Topaz with IH_CNTL and the ring in the GART),
// the handling loop with the overflow rule, the dispatch by source ID (14.2) and the decoders of the source data: the CP and SDMA ring
// IDs, the SQ interrupt word (14.4) and the EDC source read.
//
// Threads: process() runs in one thread at a time (the deferred work, or a wait loop when there is no line); pending() is lock-free and is
// what the fast interrupt routine asks. Handlers run inside process(), in thread context.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_polaris {

inline constexpr uint64_t kIhRingBytes = 64 * 1024;
inline constexpr uint32_t kIhEntryBytes = 16;
inline constexpr uint32_t kIhDoorbellIndex = 0x1E8;   // IH_DOORBELL_RPTR.OFFSET (14.1 step 8)

// The Carrizo-form fields 14.1 names that the KernelRegisters companion does not list (oss_3_0_1; see the status file).
namespace ihcz {
inline constexpr reg::Field kIhCntl_EnableIntr{0, 1};
inline constexpr reg::Field kIhCntl_RptrRearm{4, 1};
inline constexpr reg::Field kIhCntl_McVmid{25, 4};
inline constexpr reg::Field kIhRbCntl_WptrOverflowEnable{16, 1};
}  // namespace ihcz

// 14.1: four little-endian dwords.
struct IhEntry {
  uint32_t source = 0;   // dword 0 bits 7:0
  uint32_t data = 0;     // dword 1 bits 27:0
  uint32_t ring = 0;     // dword 2 bits 7:0
  uint32_t vmid = 0;     // dword 2 bits 15:8
  uint32_t pasid = 0;    // dword 2 bits 31:16
};
inline constexpr IhEntry decode_ih_entry(uint32_t word0, uint32_t word1, uint32_t word2) {
  IhEntry entry;
  entry.source = word0 & 0xFF;
  entry.data = word1 & 0x0FFFFFFF;
  entry.ring = word2 & 0xFF;
  entry.vmid = (word2 >> 8) & 0xFF;
  entry.pasid = word2 >> 16;
  return entry;
}

// Where the ring and the write-pointer shadow are, for the CPU and for the IH.
struct IhRingConfig {
  ByteView ring;                // CPU view of the ring (a power of two of at least 256 bytes)
  uint64_t ring_address = 0;    // the IH's address of it: bus address (Tonga form) or GART address (Carrizo form), 256-byte aligned
  ByteView wptr_shadow;         // the dword the IH writes its write pointer to
  uint64_t wptr_address = 0;    // its IH address (4-byte aligned, 40 bits)
  uint64_t dummy_page = 0;      // INTERRUPT_CNTL2 (256-byte aligned)
  bool msi = false;             // RPTR_REARM
  bool doorbell = true;         // Tonga form: publish the read pointer through doorbell 0x1E8 (false: IH_RB_RPTR)
};

// The memory of 14.1 "Memory placement". Tonga form: one block of ring + 8 bytes, the write-pointer shadow at ring end and the read-pointer
// shadow after it. Carrizo form: the ring and a write-back page in one block mapped into the GART, the two shadows being the first two
// dwords of that page.
class AmdPolarisIhMemory {
 public:
  [[nodiscard]] bool allocate_tonga(allocators::IAllocator& allocator, uint64_t dummy_page);
  [[nodiscard]] VmResult allocate_carrizo(allocators::IAllocator& allocator, AmdPolarisGart& gart, uint64_t dummy_page);
  // Unmaps from the GART (Carrizo form) and frees.
  void release();
  ~AmdPolarisIhMemory() { release(); }
  const IhRingConfig& config() const { return config_; }
  IhRingConfig& config() { return config_; }

 private:
  driver::DmaBuffer block_;
  AmdPolarisGart* gart_ = nullptr;
  uint64_t gart_address_ = 0, gart_bytes_ = 0;
  IhRingConfig config_;
};

// Per-source handlers (14.2). A handler lives as long as it is registered; registration and removal happen while the ring is disabled.
struct IhHandler {
  void (*routine)(void* context, const IhEntry& entry) = nullptr;
  void* context = nullptr;
};

class AmdPolarisIhSources {
 public:
  // False when `source` already has a handler.
  [[nodiscard]] bool add(uint32_t source, const IhHandler* handler);
  void remove(uint32_t source);
  // Calls the source's handler; an entry without one is counted.
  void dispatch(const IhEntry& entry);
  uint64_t unhandled() const { return __atomic_load_n(&unhandled_, __ATOMIC_RELAXED); }

 private:
  const IhHandler* handlers_[256] = {};
  uint64_t unhandled_ = 0;
};

class AmdPolarisIh {
 public:
  // `doorbells`: the doorbell BAR (null: no doorbell, the register form is used).
  AmdPolarisIh(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells) : access_(access), doorbells_(doorbells) {}
  AmdPolarisIh(const AmdPolarisIh&) = delete;
  AmdPolarisIh& operator=(const AmdPolarisIh&) = delete;

  // Whether the chip uses the Carrizo form (Carrizo, Stoney, Topaz).
  bool carrizo_form() const { return access_.info().ih != IhKind::Tonga; }
  // 14.1 steps 1 to 8 in the chip's form. False for a ring that is not a power of two of 256 bytes or more, an unaligned address, or
  // a shadow shorter than a dword: nothing is written.
  [[nodiscard]] bool program(const IhRingConfig& config);
  // Step 9 (after the device was made bus master): RB_ENABLE and the interrupt enable.
  void enable();
  // Step 1: ring and interrupts off, both pointers 0.
  void disable();

  // Lock-free: the IH wrote past the read pointer. For the fast interrupt routine.
  bool pending() const;
  // Handling steps 1 to 3: every entry up to the write pointer to `sources`, then the read pointer, repeated while the write pointer
  // moves. Returns the number of entries.
  uint32_t process(AmdPolarisIhSources& sources);
  uint32_t read_pointer() const { return __atomic_load_n(&rptr_, __ATOMIC_ACQUIRE); }
  uint64_t overflows() const { return __atomic_load_n(&overflows_, __ATOMIC_RELAXED); }

 private:
  uint32_t ring_word(uint32_t offset) const;
  uint32_t write_pointer();
  void publish_read_pointer(uint32_t rptr);

  AmdPolarisAccess& access_;
  driver::IRegisterSpace* doorbells_;
  IhRingConfig config_;
  uint32_t mask_ = 0;
  bool use_doorbell_ = false;
  bool programmed_ = false;
  uint32_t rptr_ = 0;
  uint64_t overflows_ = 0;
  kernel::Mutex mutex_;
};

// ------------------------------------------------------------------------------------------------------------------- source data

// 14.2, sources 181, 184, 185: bits 1:0 pipe, 3:2 ME (0 graphics, 1 MEC1, 2 MEC2), 6:4 queue.
struct CpRingId {
  uint32_t me = 0, pipe = 0, queue = 0;
};
inline constexpr CpRingId decode_cp_ring_id(uint32_t ring) { return CpRingId{(ring >> 2) & 3, ring & 3, (ring >> 4) & 7}; }
// Source 224 (and 247: engine only): bits 1:0 engine, 3:2 queue (0 the kernel ring).
struct SdmaRingId {
  uint32_t engine = 0, queue = 0;
};
inline constexpr SdmaRingId decode_sdma_ring_id(uint32_t ring) { return SdmaRingId{ring & 3, (ring >> 2) & 3}; }

// 14.4: the source data of source 239.
enum class SqEncoding : uint8_t { Auto = 0, Wave = 1, Error = 2, Reserved = 3 };
struct SqInterrupt {
  SqEncoding encoding = SqEncoding::Auto;
  uint32_t se = 0;
  // Auto: the condition bits (thread trace, WLT, thread-trace buffer full, register and command timestamps, host command, host register
  // and immediate overflow) as bits 0..7.
  uint32_t conditions = 0;
  // Wave and Error.
  uint32_t data = 0, sh = 0, vmid = 0, wave = 0, simd = 0, cu = 0;
  bool privileged = false;
};
SqInterrupt decode_sq_interrupt(uint32_t data);

// 14.4 encoding 2: SQ_EDC_INFO.SOURCE of the wave's CU (GRBM selection with instance = CU; thread context only).
enum class SqEdcSource : uint8_t { Invalid = 0, Instruction = 1, Sgpr = 2, Vgpr = 3, Lds = 4, Gds = 5, Ta = 6, Unknown = 7 };
SqEdcSource read_sq_edc_source(AmdPolarisAccess& access, uint32_t se, uint32_t sh, uint32_t cu);
const char* sq_edc_source_name(SqEdcSource source);

// The 14.2 sources this unit names, for the log; null for the others.
const char* ih_source_name(uint32_t source);

}  // namespace hardware::amd_polaris
