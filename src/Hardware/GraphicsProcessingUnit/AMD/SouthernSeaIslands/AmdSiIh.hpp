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

// The interrupt handler block of the GFX6 / GFX7 chips (docs/Hardware/AMD/SouthernSeaIslands.md section 14):
//   - the IH ring (14.1): a ring of 16-byte entries in system memory reached through the GART (IH_CNTL.MC_VMID 0), with or without the
//     write-pointer mirror, set-up and teardown in the document's order, and the handling loop with overflow recovery;
//   - the decode of an entry into what raised it (14.2);
//   - the source enables of 14.3 and the "disable all sources" sequence.
// Starting the RLC (14.1 step 2) and enabling bus mastering (step 8) are the device's: the RLC is section 7.7, bus mastering the PCI function's.
//
// process() is safe in an interrupt routine: it reads the ring, writes the read pointer and calls the handler, with no allocation and no lock;
// one atomic flag lets one CPU in at a time (14.1 step 5), a second caller returns at once (the first one re-reads the write pointer).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

// --- 14.1 entries and 14.2 sources -----------------------------------------------------------------------------------------------------
inline constexpr uint32_t kIhEntryBytes = 16;
struct IhEntry {
  uint32_t source_id = 0;     // word 0 bits 7:0
  uint32_t source_data = 0;   // word 1 bits 27:0
  uint32_t ring_id = 0;       // word 2 bits 7:0
  uint32_t vmid = 0;          // word 2 bits 15:8 (amdgpu)
  uint32_t pasid = 0;         // word 2 bits 31:16 (GFX7, amdgpu)
};
IhEntry decode_ih_entry(uint32_t w0, uint32_t w1, uint32_t w2);

enum class IhSource : uint8_t {
  Unknown,
  VerticalBlank,       // crtc
  VerticalLine,        // crtc
  PageFlip,            // crtc
  Hotplug,             // pad
  HotplugRx,           // pad (DisplayPort short pulse)
  SrbmReadError,
  Uvd,
  VmFault,
  Vce,                 // queue = source data (0 or 1)
  CpRing,              // GFX6: ring 0-2 CP_INT; GFX7: the graphics ring (ring 0)
  EndOfPipe,           // GFX6: ring; GFX7: engine, pipe, queue (engine 0 = graphics, 1 and 2 the MECs)
  PrivilegedRegister,  // engine (GFX7)
  PrivilegedInstruction,
  DmaTrap,             // engine, queue (GFX7 SDMA)
  ThermalLowToHigh,
  ThermalHighToLow,
  GuiIdle,
  SdmaIllegal,         // GFX7 241 and 247: engine, queue
};
const char* ih_source_name(IhSource source);
struct IhEvent {
  IhSource source = IhSource::Unknown;
  uint8_t crtc = 0;     // 0-5
  uint8_t pad = 0;      // 0-5
  uint8_t ring = 0;     // GFX6 CP / DMA ring
  uint8_t engine = 0;
  uint8_t pipe = 0;
  uint8_t queue = 0;
  IhEntry entry;
};
IhEvent decode_ih_event(Generation generation, const IhEntry& entry);

// --- 14.1 the ring -----------------------------------------------------------------------------------------------------------------
using IhHandler = void (*)(void* context, const IhEvent& event);

class AmdSiIh {
 public:
  static constexpr uint32_t kDefaultRingBytes = 64 * 1024;
  static constexpr uint32_t kMinRingBytes = 4096, kMaxRingBytes = 256 * 1024;   // IH_RB_WPTR.WPTR_OFFSET_MASK 0x3FFFC

  AmdSiIh(AmdSiRegisterAccess& access, const ChipInfo& info) : access_(access), info_(info) {}
  ~AmdSiIh() { destroy(); }
  AmdSiIh(const AmdSiIh&) = delete;
  AmdSiIh& operator=(const AmdSiIh&) = delete;

  // The ring (a power of two from 4 KiB to 256 KiB) and, with `writeback`, a page for the write-pointer mirror, in system memory mapped through
  // `gart`; `dummy_bus` is the bus address of the system page INTERRUPT_CNTL2 points at. False (nothing kept) when memory runs out, the bus
  // addresses do not fit 40 bits, or the GART is full.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t ring_bytes, bool writeback, uint64_t dummy_bus);
  // disable(), the GART mappings and the memory given back.
  void destroy();

  // 14.1 step 1 (without the source masks: disable_all_sources()).
  void disable();
  // Steps 3 to 7, then ENABLE_INTR and the ring enable (step 8; bus mastering is the caller's, before this). `msi` sets RPTR_REARM.
  [[nodiscard]] bool enable(bool msi);
  bool enabled() const { return enabled_; }

  // 14.1 handling: entries from the read pointer to the write pointer, each decoded and passed to `handler`, the read pointer written back,
  // repeated while the write pointer moves. Returns the number of entries handled (0 when another CPU is in, or nothing was pending).
  uint32_t process(IhHandler handler, void* context);
  // Entries lost to ring overflows so far.
  uint64_t overflows() const { return __atomic_load_n(&overflows_, __ATOMIC_RELAXED); }

  uint64_t ring_gpu() const { return ring_gpu_; }
  uint64_t writeback_gpu() const { return wptr_gpu_; }
  ByteView ring_memory() const { return ring_.view(); }   // for the test models: where the IH writes
  ByteView writeback_memory() const { return wptr_.view(); }

  // --- 14.3 enables
  // Before set-up and at teardown: CP registers with only the context busy/empty bits kept, DMA / SDMA traps off, GRBM_INT_CNTL and
  // SRBM_INT_CNTL 0, each HPD pad's DC_HPDn_INT_CONTROL with only its polarity bit, and through `display` the CRTC masks and page flips.
  void disable_all_sources(IAmdSiDisplayStop* display);
  // The fence (TIME_STAMP) interrupt of CP ring `ring` (GFX6 0-2; GFX7 0, the graphics ring). False for a ring the generation lacks.
  [[nodiscard]] bool set_ring_fence_interrupt(uint32_t ring, bool on);
  // GFX7: PRIV_REG and PRIV_INSTR of the graphics ring (sources 184 / 185).
  [[nodiscard]] bool set_privileged_interrupts(bool on);
  // GFX7: TIME_STAMP of MEC `me` (1 or 2) pipe `pipe` (0-3). False on GFX6, or beyond the chip's MECs.
  [[nodiscard]] bool set_compute_fence_interrupt(uint32_t me, uint32_t pipe, bool on);
  // TRAP_ENABLE of DMA (GFX6) or SDMA (GFX7) engine 0 or 1.
  [[nodiscard]] bool set_dma_trap(uint32_t engine, bool on);
  // The thermal directions (sources 230 / 231): the masks of CG_THERMAL_INT (GFX6 direct, GFX7 discrete in the SMC space) or CG_THERMAL_INT_CTRL
  // (APUs), 1 = masked.
  void set_thermal_interrupts(bool low_to_high, bool high_to_low);
  // SRBM_INT_CNTL bit 0, the register read-error interrupt (source 96), and its acknowledgement (SRBM_INT_ACK bit 0).
  void set_srbm_read_error(bool on);
  void acknowledge_srbm_read_error();

 private:
  uint32_t read_wptr();
  uint32_t ring_word(uint32_t offset) const;

  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  AmdSiGart* gart_ = nullptr;
  driver::DmaBuffer ring_, wptr_;
  uint64_t ring_gpu_ = 0, wptr_gpu_ = 0, dummy_bus_ = 0;
  uint32_t ring_bytes_ = 0;
  uint32_t rptr_ = 0;
  bool enabled_ = false;
  bool busy_ = false;          // one CPU in process() (atomic flag)
  uint64_t overflows_ = 0;
};

}  // namespace hardware::amd_si
