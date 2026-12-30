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

// Instance memory and the BAR address spaces of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 6, 7.1 steps 9-10, 9.2 and 9.4).
//
// Layout. The instance heap is one VRAM range (1 MiB aligned) that the whole of BAR3 maps linearly: heap byte i is BAR3 aperture byte i,
// at BAR3 VM address 0x0100000000 + i. Its first MiB is the bootstrap area: 0x1700 points the PRAMIN window (BAR0 0x700000) at it for the
// life of the driver, and the BAR instance block and every BAR3 page table come from there, written through PRAMIN before BAR3 exists
// (section 6: "use it before BAR3 exists"). Everything allocated after the BARs are up (channel instance blocks, context images, BAR1
// page tables, runlists) comes from the rest of the heap first and is written through BAR3.
//
// Bring-up (start): 0x1700, the 0x20000-byte BAR block with its page directory set to "unused", the BAR3 space at 0x0100000000 with
// all of its 4 KiB tables allocated up front and the heap mapped into it, the BAR1 space at 0, the two DMA objects after the page
// directory, the BAR registers (MemoryAndFifo's nvmf_nv50_bar_setup: remap words, 0x1704 twice, 0x170c, 0x1708, the write-path flush)
// and the BAR TLB flush of 9.4 step 8 (client 6).
//
// The CPU reaches VRAM only through the two windows the owner lends (INv50VramWindows): in the kernel, the mapped BAR0 range at 0x700000
// and the mapped BAR3 aperture; in a host test, views of a model's VRAM. Not synchronized: the device that owns the instance serializes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kPraminBase = 0x001700;
inline constexpr uint32_t kPraminWindow = 0x700000;
inline constexpr uint64_t kPraminWindowBytes = 0x100000;

// The CPU's windows onto VRAM. Both views stay valid until the owner of the instance memory stops it.
class INv50VramWindows {
 public:
  // BAR0 0x700000-0x7fffff: 1 MiB of VRAM from the base last written to 0x1700 (<< 16). Empty if BAR0 is not mapped that far.
  virtual ByteView pramin() = 0;
  // The whole BAR3 aperture. Empty if it is not mapped.
  virtual ByteView bar3() = 0;
  // The BAR1 aperture (the framebuffer window, 9.4) from its first byte, as far as the owner can map it; the display draws its scanout
  // through it (12). Empty when there is none (the default: an owner without a display).
  virtual ByteView bar1() { return ByteView(); }

 protected:
  constexpr INv50VramWindows() = default;
  ~INv50VramWindows() = default;
};

struct Nv50InstmemConfig {
  uint64_t heap_address = 0;   // VRAM offset of the instance heap, 1 MiB aligned (on the IGPs an offset in stolen memory)
  uint64_t heap_bytes = 0;     // a multiple of 64 KiB, at least 1 MiB, at most the BAR3 size
  uint64_t bar1_bytes = 0;     // PCI sizes of BAR1 and BAR3 (section 4)
  uint64_t bar3_bytes = 0;
  uint64_t stolen_base = 0;    // MCP77/79/89: 0x100e10 << 12, added to every "VRAM" PTE (9.1, 9.2)
};

enum class Nv50InstmemStatus : uint8_t {
  Ok,
  BadArgument,   // a configuration that breaks a rule above, or a chip outside the family
  NoWindow,      // a window the owner lends is missing or too small
  OutOfMemory,   // the bootstrap area or the heap ran out, or a page-table record could not be allocated
  MapFailed,     // the BAR3 space refused the heap mapping
  Timeout,       // the BAR write-path flush or the BAR TLB flush did not finish (2 s)
  NoDevice,      // the GPU answered all-ones
  NotReady,      // used before start() succeeded
};
const char* nv50_instmem_status_name(Nv50InstmemStatus status);

// One object in instance memory: where the GPU finds it and the CPU's view of it.
struct Nv50Object {
  uint64_t address = 0;   // VRAM offset
  uint64_t bytes = 0;
  ByteView view;
  bool valid() const { return bytes != 0; }
};

// The rule of 7.1 step 9 for the heap size when the caller has no other wish: all of BAR3, at most 32 MiB, rounded down to 64 KiB.
uint64_t nv50_instmem_default_bytes(uint64_t bar3_bytes);

class Nv50Instmem final : public nv_memfifo::INvMemFifoTableMemory {
 public:
  static constexpr uint64_t kBootBytes = kPraminWindowBytes;
  static constexpr uint32_t kRecords = 1024;

  Nv50Instmem(allocators::IAllocator& allocator, const nv_memfifo::NvMemFifoChip& chip, driver::IRegisterSpace& bar0,
              driver::ITimeSource& time, INv50VramWindows& windows);
  ~Nv50Instmem() { stop(); }
  Nv50Instmem(const Nv50Instmem&) = delete;
  Nv50Instmem& operator=(const Nv50Instmem&) = delete;

  // 7.1 steps 9-10 and 9.4. On failure everything is undone (the BAR registers disabled again if they were written).
  [[nodiscard]] Nv50InstmemStatus start(const Nv50InstmemConfig& config);
  // Disables the BAR DMA objects (0x170c = 0, 0x1708 = 0) and frees every table. Objects still allocated become invalid.
  void stop();
  bool ready() const { return ready_; }

  // 15.5 suspend step 4: every byte of the heap (page tables, RAMFC, RAMHT, context images, objects) copied into system memory, then
  // the BAR DMA objects disabled. Every allocation, address space and CPU view stays as it is; nothing may be allocated or written
  // until resume(). OutOfMemory when the copy cannot be allocated (nothing changed), Timeout when the write path did not flush first.
  [[nodiscard]] Nv50InstmemStatus suspend();
  // 15.5 resume: PRAMIN onto the heap again, the bootstrap area (the BAR block and every BAR page table) written back through PRAMIN, the
  // BAR registers and the BAR TLB flush of 9.4 as at start, then the rest of the heap back through BAR3 and the write path flushed. The
  // copy is freed. On failure the copy is kept and the instance memory stays suspended (stop() frees everything).
  [[nodiscard]] Nv50InstmemStatus resume();
  bool suspended() const { return suspended_; }

  // `bytes` of zeroed instance memory aligned to `align` (a power of two, 16 to 64 KiB). Empty when the heap is full (an ordinary
  // outcome) or the request is malformed. Before start() has finished, only the bootstrap area is used.
  [[nodiscard]] Optional<Nv50Object> allocate(uint64_t bytes, uint64_t align);
  [[nodiscard]] bool release(const Nv50Object& object);
  uint32_t allocation_count() const { return allocations_; }

  // The BAR write-path flush (section 6): after CPU writes to objects the GPU is about to read.
  [[nodiscard]] nv_memfifo::NvMemFifoWait flush();

  // BAR1 (9.4): maps [vram, vram + bytes) with `kind` (9.5) and 4 KiB or 64 KiB pages into the BAR1 space and returns the BAR1 aperture
  // offset; flushes the BAR TLB. Empty when the BAR1 space is full or the mapping is refused (a PDE holds one page size, 9.2: while a
  // 512 MiB slot of BAR1 has pages of one size, a mapping with the other size that falls in it is refused).
  [[nodiscard]] Optional<uint64_t> bar1_map(uint64_t vram, uint64_t bytes, uint8_t kind, uint8_t page_shift);
  [[nodiscard]] bool bar1_unmap(uint64_t offset);

  const Nv50Object& bar_block() const { return block_; }
  uint32_t bar1_dma_offset() const { return bar1_dma_; }
  uint32_t bar3_dma_offset() const { return bar3_dma_; }
  const Nv50InstmemConfig& config() const { return config_; }
  const nv_memfifo::NvMemFifoChip& chip() const { return chip_; }
  nv_memfifo::NvMemFifoAddressSpace& bar1_space() { return bar1_; }
  nv_memfifo::NvMemFifoAddressSpace& bar3_space() { return bar3_; }

  // INvMemFifoTableMemory: page tables of every address space of the device (BAR1, BAR3, the channel VMs) live here.
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  void tables_written() override;

 private:
  [[nodiscard]] Nv50InstmemStatus bring_up();
  [[nodiscard]] Nv50InstmemStatus write_bar_registers();
  [[nodiscard]] Optional<ByteView> view_of(uint64_t address, uint64_t bytes) const;
  void undo();

  allocators::IAllocator& allocator_;
  nv_memfifo::NvMemFifoChip chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  INv50VramWindows& windows_;
  Nv50InstmemConfig config_;
  ByteView pramin_;
  ByteView bar3_view_;
  RangeAllocator<kRecords> boot_;     // [heap, heap + 1 MiB): reachable through PRAMIN
  RangeAllocator<kRecords> heap_;     // the rest: reachable through BAR3 once it is up
  RangeAllocator<256> bar1_va_;
  Nv50Object block_;
  uint32_t bar1_dma_ = 0;
  uint32_t bar3_dma_ = 0;
  uint32_t allocations_ = 0;
  bool registers_written_ = false;
  bool started_ = false;   // between a successful configuration check and stop()
  bool ready_ = false;     // BAR3 is up
  bool suspended_ = false; // between suspend() and a successful resume()
  Optional<ByteBuffer> saved_;   // the heap while suspended
  nv_memfifo::NvMemFifoAddressSpace bar1_;
  nv_memfifo::NvMemFifoAddressSpace bar3_;
};

}  // namespace hardware::nv_nv50
