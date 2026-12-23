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


// Instance memory and the BAR address spaces of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 4, 5.2, 6, 7.4 step 5, 9.2-9.5), on
// the MemoryAndFifo unit's address-space walker, BAR binding and TLB invalidate.
//
// Layout. The instance heap is one VRAM range (1 MiB aligned) that BAR2 maps linearly from BAR2 offset 0: heap byte i is BAR2 aperture
// byte i. Its first MiB is the bootstrap area: 0x001700 points the PRAMIN window (BAR0 0x700000) at it for the life of the driver, and
// the BAR2 instance block and every BAR2 page table come from there, written through PRAMIN before BAR2 exists (section 6: "instance
// memory before BAR2 exists"). Everything allocated after BAR2 is up (the BAR1 block and tables, channel instance blocks, USERD, GPFIFO
// rings, runlists, context buffers, channel page tables) comes from the rest of the heap first and is written through BAR2.
//
// Bring-up (start): 0x001700, the BAR2 block, the BAR2 space with all tables for the heap allocated up front (BAR2 must never allocate
// while in use, since its tables are reached through it), the heap mapped with 4 KiB VRAM pages of kind 0, the binding 0x001714 with the
// two flushes (nvk_bar_bind), the BAR TLB invalidate (9.5 type 0x5: all pages of the PDB, hub only); then the BAR1 block and space and its
// binding 0x001704 and invalidate. BAR1 mappings (bar1_map) are made on demand with the same invalidate.
//
// The CPU reaches VRAM only through the windows the owner lends (INvKeplerVramWindows): in the kernel, the mapped BAR0 range at 0x700000
// and the mapped BAR2 aperture; in a host test, views of a model's VRAM. Not synchronized: the device that owns the instance serializes
// (the PRAMIN window base is global, section 6, and this object keeps it).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerPraminBase = 0x001700;
inline constexpr uint64_t kNvKeplerPraminBytes = 0x100000;

// The CPU's windows onto VRAM. Both views stay valid until the owner of the instance memory stops it.
class INvKeplerVramWindows {
 public:
  // BAR0 0x700000-0x7fffff: 1 MiB of VRAM from the base last written to 0x001700 (<< 16). Empty if BAR0 is not mapped that far.
  virtual ByteView pramin() = 0;
  // The BAR2 aperture (at least the heap). Empty if it is not mapped.
  virtual ByteView bar2() = 0;
  // The BAR1 aperture (the user-visible window; USERD is reached through it, 7.8 step 4). Empty if it is not mapped.
  virtual ByteView bar1() = 0;

 protected:
  constexpr INvKeplerVramWindows() = default;
  ~INvKeplerVramWindows() = default;
};

struct NvKeplerInstmemConfig {
  uint64_t heap_address = 0;   // VRAM offset of the instance heap, 1 MiB aligned, below 2^40
  uint64_t heap_bytes = 0;     // a multiple of 64 KiB, at least 2 MiB, at most the BAR2 space
  uint64_t bar1_bytes = 0;     // PCI sizes of BAR1 and BAR2 (section 4), multiples of 4 KiB
  uint64_t bar2_bytes = 0;
  bool halve_bar2 = false;     // the debug option of 7.4 step 5: BAR2 maps half its size, binding bit 30
  bool big_page_64k = false;   // the big-page size the FB was set up with (0x100c80 bit 0, 7.4 step 3.4)
};

// One object in instance memory: where the GPU finds it and the CPU's view of it.
struct NvKeplerObject {
  uint64_t address = 0;   // VRAM offset
  uint64_t bytes = 0;
  ByteView view;
  bool valid() const { return bytes != 0; }
};

class NvKeplerInstmem final : public nv_memfifo::INvMemFifoTableMemory {
 public:
  static constexpr uint64_t kBootBytes = kNvKeplerPraminBytes;
  static constexpr uint32_t kRecords = 1024;

  NvKeplerInstmem(allocators::IAllocator& allocator, const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                  INvKeplerVramWindows& windows);
  ~NvKeplerInstmem() { stop(); }
  NvKeplerInstmem(const NvKeplerInstmem&) = delete;
  NvKeplerInstmem& operator=(const NvKeplerInstmem&) = delete;

  // 7.4 step 5 with the heap set-up above. BadArgument for a configuration that breaks a rule of NvKeplerInstmemConfig or a chip the
  // MemoryAndFifo unit does not describe as Kepler; Unsupported when a window is missing or too small; OutOfMemory when the bootstrap
  // area or the heap runs out; Timeout when a flush or invalidate does not finish; DeviceLost for an all-ones answer. On failure
  // everything is undone (bindings cleared again if they were written).
  [[nodiscard]] NvKeplerStatus start(const NvKeplerInstmemConfig& config);
  // Unbinds BAR1 and BAR2 and frees every table. Objects still allocated become invalid.
  void stop();
  bool ready() const { return ready_; }

  // `bytes` of zeroed instance memory aligned to `align` (a power of two, 16 to 64 KiB). Empty when the heap is full (an ordinary
  // outcome) or the request is malformed. Before start() has finished, only the bootstrap area is used.
  [[nodiscard]] Optional<NvKeplerObject> allocate(uint64_t bytes, uint64_t align);
  [[nodiscard]] bool release(const NvKeplerObject& object);
  uint32_t allocation_count() const { return allocations_; }

  // The BAR write-path flush (0x070000, section 6) after CPU writes the GPU is about to read.
  [[nodiscard]] NvKeplerStatus flush();
  // 14.3 MMU-fault recovery step 2 for fault unit 0x04 (bar 1) or 0x05 (bar 2): the binding of 7.4 step 5 written again (with its TLB
  // invalidate), then two flushes. BadState before start() has bound the BAR, BadArgument for another bar.
  [[nodiscard]] NvKeplerStatus rebind(uint32_t bar);

  // BAR1: maps [vram, vram + bytes) with `kind` (9.6; a compressed kind falls back to its uncompressed form, 9.3: BAR1 has no tags) and
  // 4 KiB pages into the BAR1 space and returns the BAR1 aperture offset, after the BAR TLB invalidate. Empty when BAR1 is full or the
  // mapping is refused. BAR1 takes 4 KiB pages only: with no tags a big page gains nothing here, and keeping one page size keeps every
  // BAR1 PDE free of the mixed big/small case (status file, decisions: the LPT 0x2 marker).
  [[nodiscard]] Optional<uint64_t> bar1_map(uint64_t vram, uint64_t bytes, uint8_t kind);
  [[nodiscard]] bool bar1_unmap(uint64_t offset);
  // The CPU's view of [offset, offset + bytes) of the BAR1 aperture. Empty before start() or outside the window.
  [[nodiscard]] Optional<ByteView> bar1_view(uint64_t offset, uint64_t bytes);

  const NvKeplerObject& bar1_block() const { return bar1_block_; }
  const NvKeplerObject& bar2_block() const { return bar2_block_; }
  const NvKeplerInstmemConfig& config() const { return config_; }
  const nv_memfifo::NvMemFifoChip& memfifo() const { return memfifo_; }
  const NvKeplerChip& chip() const { return chip_; }
  uint32_t big_page_bytes() const { return config_.big_page_64k ? 0x10000u : 0x20000u; }
  nv_memfifo::NvMemFifoAddressSpace& bar1_space() { return bar1_; }
  nv_memfifo::NvMemFifoAddressSpace& bar2_space() { return bar2_; }
  driver::IRegisterSpace& bar0() { return bar0_; }
  driver::ITimeSource& time() { return time_; }

  // INvMemFifoTableMemory: the page tables of every address space of the device (BAR1, BAR2, the channel VMs) live here.
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  void tables_written() override;

 private:
  [[nodiscard]] NvKeplerStatus bring_up();
  [[nodiscard]] NvKeplerStatus bind(uint32_t bar, const NvKeplerObject& block, nv_memfifo::NvMemFifoAddressSpace& space, uint64_t bytes,
                                    bool halve);
  [[nodiscard]] Optional<ByteView> view_of(uint64_t address, uint64_t bytes) const;
  void undo();

  NvKeplerChip chip_;
  nv_memfifo::NvMemFifoChip memfifo_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  INvKeplerVramWindows& windows_;
  NvKeplerInstmemConfig config_;
  ByteView pramin_;
  ByteView bar2_view_;
  RangeAllocator<kRecords> boot_;     // [heap, heap + 1 MiB): reachable through PRAMIN
  RangeAllocator<kRecords> heap_;     // the rest: reachable through BAR2 once it is up
  RangeAllocator<256> bar1_va_;
  NvKeplerObject bar1_block_;
  NvKeplerObject bar2_block_;
  uint32_t allocations_ = 0;
  bool bar1_bound_ = false;
  bool bar2_bound_ = false;
  bool started_ = false;
  bool ready_ = false;   // BAR2 is up
  nv_memfifo::NvMemFifoAddressSpace bar1_;
  nv_memfifo::NvMemFifoAddressSpace bar2_;
};

// The MemoryAndFifo wait result as this unit's status.
NvKeplerStatus nvk_status_from_wait(nv_memfifo::NvMemFifoWait wait);
// The map result as this unit's status (OutOfMemory, BadArgument for every refusal).
NvKeplerStatus nvk_status_from_map(nv_memfifo::NvMemFifoMapResult result);

}  // namespace hardware::nv_kepler
