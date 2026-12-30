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

// The memory a GFX9 GPU's driver places (Vega.md 4.1, 7.2 steps 3-4, 9.1, 9.9; AmdgpuCore.md 9.2 step 4):
//   - the size of the frame-buffer BAR from the PCI Express Resizable BAR capability (bar_bytes_from_rebar), the only size the PCI
//     interface lets a unit read without turning memory decoding off (integration request R3);
//   - the VBIOS frame-buffer reservation of 9.9 (vbios_reservation): 9 MiB when the pre-OS display is in VGA mode, else its viewport
//     times 4 bytes, with AmdgpuCore's rule that Vega 10, Raven and Renoir keep at least 9 MiB, from VRAM offset 0;
//   - AmdGfx9VramHeap: the VRAM ranges the driver hands out (GART table, firmware reservations, rings), with the pre-OS reservation
//     and the PSP's firmware reservation kept out;
//   - AmdGfx9Gtt: system memory made visible to the GPU through the GART (kernel buffers the PSP, the SMU and the rings use), each buffer a
//     DMA block bound page by page, the HDP and the VMID 0 TLB flushed through IGartFlush after every change.
//
// Locking: the heap and the GTT each take their own mutex; neither calls out while holding it except the GTT, which calls the flush hook
// (the hub's own lock is below it). Thread context only.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint8_t kVramBar = 0;       // 4.1: BAR 0/1 (64-bit), the frame-buffer aperture
inline constexpr uint8_t kDoorbellBar = 2;   // 4.1: BAR 2/3 (64-bit), the doorbell aperture
// 4.3: the highest doorbell index of either layout is 0x1F7 (64-bit units), which the first 4 KiB page covers; 10.12 puts the SDMA 4.0.x /
// 4.1.x page queues in the second page ((sdma_engine << 1) + 0x400 dwords). 8 KiB covers every doorbell this unit rings, and 4.1
// guarantees at least 2 MiB.
inline constexpr uint64_t kDoorbellMapBytes = 0x2000;
// 4.1: the doorbell BAR is at least 2 MiB (the size 10.6 step 3.5 checks for the enlarged MEC doorbell range).
inline constexpr uint64_t kMinDoorbellApertureBytes = 2ull << 20;
inline constexpr uint64_t kVgaReservationBytes = 9ull << 20;   // 9.9: 8 MiB VGA emulator + 1 MiB frame buffer

// The current size of a memory BAR from the Resizable BAR extended capability (ID 0x15; PCI Express base specification): the capability
// lists up to six BARs, each with a control register whose bits 2:0 name the BAR and bits 13:8 hold the size as log2(bytes) - 20. 0 when
// the function has no such capability or it does not cover `bar`.
uint64_t bar_bytes_from_rebar(const IPciBus& pci, PciAddress address, uint8_t bar);

// What the pre-OS display left running (9.9): read by the display side (AmdGfx9PreOs).
struct PreOsDisplay {
  bool known = false;      // the registers could be read
  bool vga_mode = false;   // D1VGA_CONTROL.D1VGA_MODE_ENABLE
  uint32_t width = 0, height = 0;
};

enum class ReservationError : uint8_t {
  kNone,
  kUnknownDisplay,   // a chip with display whose pre-OS state could not be read: the size cannot be known
};
// 9.9 with AmdgpuCore.md 9.2 step 4: nothing on a VF or a chip without display; else 9 MiB in VGA mode or width x height x 4, at least
// 9 MiB on the chips that keep it (Vega 10, Raven, Raven2, Renoir: their GC versions), split at 9 MiB, and nothing when less than 8 MiB
// of VRAM would be left.
[[nodiscard]] ReservationError vbios_reservation(Chip chip, const PreOsDisplay& display, uint64_t vram_bytes, bool virtual_function,
                                                 amd_core::StolenVram* out);

// --- VRAM heap ---------------------------------------------------------------------------------------------------------------------

class AmdGfx9VramHeap {
 public:
  // Every byte of VRAM is free except the pre-OS reservation (from offset 0). False for an empty VRAM or a reservation larger than it.
  [[nodiscard]] bool init(uint64_t vram_bytes, const amd_core::StolenVram& stolen);
  // A range of `bytes` aligned to `alignment` (a power of two of at least 4 KiB). Empty when nothing fits (an ordinary outcome).
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment);
  // Gives a range back; false for an offset that was not handed out.
  [[nodiscard]] bool release(uint64_t offset);
  // Keeps a range out (the PSP's firmware reservation); false when it overlaps a range in use or leaves VRAM.
  [[nodiscard]] bool reserve(uint64_t offset, uint64_t bytes);
  uint64_t vram_bytes() const { return vram_bytes_; }
  uint64_t reserved_bytes() const { return reserved_bytes_; }

 private:
  kernel::Mutex mutex_;
  RangeAllocator<128> ranges_;
  uint64_t vram_bytes_ = 0;
  uint64_t reserved_bytes_ = 0;
};

// --- GTT ---------------------------------------------------------------------------------------------------------------------------

// What the GTT asks the memory controller for after the GART table changed: an HDP flush (a table in VRAM written through the BAR or
// MM_INDEX, 10.4), then a VMID 0 TLB flush on every hub (9.6). False: the flush did not complete.
class IGartFlush {
 public:
  [[nodiscard]] virtual bool gart_changed() = 0;

 protected:
  constexpr IGartFlush() = default;
  ~IGartFlush() = default;
};

struct GttBuffer {
  ByteView cpu;                // the CPU's view of all of it
  uint64_t gpu_address = 0;    // the GART MC address
  uint64_t bus_address = 0;    // the bus address of the DMA block
  uint32_t slot = 0;           // 1-based handle for release(); 0: not a GTT buffer
  bool valid() const { return slot != 0; }
};

enum class GttStatus : uint8_t {
  kOk,
  kNotReady,      // no GART table attached
  kBadArgument,   // 0 bytes, an alignment that is not a power of two
  kNoMemory,      // no DMA memory, no free slot
  kNoSpace,       // no GART range of that size and alignment
  kGartFailed,    // the table could not be written or the flush failed (the buffer is given back)
};

class AmdGfx9Gtt {
 public:
  static constexpr uint32_t kSlots = 48;

  AmdGfx9Gtt(allocators::IAllocator& allocator, AmdGfx9Gart& gart, IGartFlush& flush) : allocator_(allocator), gart_(gart), flush_(flush) {}
  AmdGfx9Gtt(const AmdGfx9Gtt&) = delete;
  AmdGfx9Gtt& operator=(const AmdGfx9Gtt&) = delete;
  ~AmdGfx9Gtt();

  // Takes the whole GART aperture (the GART must be attached). Calling it again drops nothing: it fails while buffers are live.
  [[nodiscard]] GttStatus init();
  // A zeroed buffer of `bytes` (rounded up to 4 KiB) whose GPU address is aligned to `alignment` (power of two; 4 KiB at least).
  [[nodiscard]] GttStatus allocate(uint64_t bytes, uint64_t alignment, GttBuffer* out);
  // Unbinds and frees; a buffer that is not valid is ignored. `buffer` is cleared.
  void release(GttBuffer& buffer);
  // After the GART table was cleared again (a resume that lost VRAM): binds every live buffer once more, then flushes.
  [[nodiscard]] GttStatus restore();
  uint32_t live() const { return live_; }
  // Buffers whose release could not unbind or flush and that are therefore kept.
  uint32_t quarantined() const { return quarantined_; }

 private:
  struct Slot {
    driver::DmaBuffer memory;
    uint64_t gart_offset = 0;   // bytes from gart_start
    uint64_t pages = 0;
    bool used = false;
  };

  allocators::IAllocator& allocator_;
  AmdGfx9Gart& gart_;
  IGartFlush& flush_;
  kernel::Mutex mutex_;
  RangeAllocator<kSlots + 2> ranges_;
  Slot slots_[kSlots];
  uint32_t live_ = 0;
  uint32_t quarantined_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::amd_gfx9
