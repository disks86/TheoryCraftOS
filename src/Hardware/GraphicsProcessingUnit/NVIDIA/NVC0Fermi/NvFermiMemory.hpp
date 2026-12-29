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

// The Fermi memory objects (docs/Hardware/Nvidia/NVC0Fermi.md sections 9.1-9.3, 9.5-9.7 and 9.9): the VRAM allocator over the heaps
// of 9.6, instance memory, the BAR2 and BAR1 address spaces with their instance blocks and bindings, the comptag RAM, the MMU debug
// buffers and the system-memory flush page, and mapping buffers into any GF100-format address space with kinds, compression tags and the
// uncompressed fallback, followed by the TLB invalidate of 9.2.
//
// Where the memory is:
//  - Instance memory is one VRAM range at the top of the lower heap. BAR2 maps it from BAR2 offset 0 with 4 KiB pages, so the CPU sees
//    it through the BAR2 aperture (`instance_view`: the kernel's mapping of the instance BAR, a buffer in the tests). Channel instance
//    blocks, BAR1's page tables and instance block, channel page tables and the debug buffers live there.
//  - BAR2's own page tables cannot be written through BAR2 before it works (9.5). They are in coherent system memory (the PDE and PTE
//    aperture 2 of 9.2, volatile), allocated in full before the binding; BAR2's instance block is written through the PRAMIN window.
//  - The flush page is a 4 KiB page of system memory (9.6).
//
// Lock order and threads: none. NvFermiMemory is not synchronized; the device serialises every call (start, stop, map, unmap, the
// allocators). map() and the allocators allocate, so not in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/UniquePointer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiLtc.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_fermi {

// ---- Instance memory (9.9) ----

struct NvFermiInstanceBlock {
  uint64_t vram = 0;   // VRAM address
  ByteView view;       // the CPU's view of it (through BAR2)
};

// First fit over the instance range [base, base + bytes) with its CPU view. Not synchronized.
class NvFermiInstanceMemory {
 public:
  static constexpr uint32_t kRecords = 1024;

  [[nodiscard]] bool initialize(uint64_t vram_base, uint64_t bytes, ByteView view);
  void reset();
  bool ready() const { return bytes_ != 0; }
  uint64_t base() const { return base_; }
  uint64_t bytes() const { return bytes_; }

  // `align` a power of two from 256 to 1 MiB. `zero`: clear it through the view (false only before BAR2 works). Empty when full.
  [[nodiscard]] Optional<NvFermiInstanceBlock> allocate(uint64_t bytes, uint64_t align, bool zero = true);
  [[nodiscard]] bool release(uint64_t vram);
  // The CPU view of [vram, vram + bytes) inside the range; empty view outside.
  ByteView view_of(uint64_t vram, uint64_t bytes) const;

 private:
  RangeAllocator<kRecords> space_;
  uint64_t base_ = 0;
  uint64_t bytes_ = 0;
  ByteView view_;
};

// Page tables in instance memory (BAR1 and channel address spaces). After every change: the double BAR flush (9.5). A flush that fails is
// remembered (`failed()`): the interface gives tables_written() no result, so the caller checks after map/unmap.
class NvFermiInstanceTables final : public nv_memfifo::INvMemFifoTableMemory {
 public:
  NvFermiInstanceTables(NvFermiInstanceMemory& memory, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
      : memory_(memory), bar0_(bar0), time_(time) {}
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  void tables_written() override;
  [[nodiscard]] bool failed() const { return failed_; }
  void clear_failure() { failed_ = false; }
  uint32_t live() const { return live_; }

 private:
  NvFermiInstanceMemory& memory_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  uint32_t live_ = 0;
  bool failed_ = false;
};

// Page tables in coherent system memory (BAR2's own address space): one DMA block per table, below 2^40, cleaned to memory after every
// change. At most kSlots tables (BAR2 needs a root and one small-page table per 128 or 64 MiB).
class NvFermiSystemTables final : public nv_memfifo::INvMemFifoTableMemory {
 public:
  static constexpr uint32_t kSlots = 16;

  explicit NvFermiSystemTables(allocators::IAllocator& allocator) : allocator_(allocator) {}
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  void tables_written() override;
  uint32_t live() const;

 private:
  allocators::IAllocator& allocator_;
  driver::DmaBuffer slots_[kSlots];
};

// ---- Address spaces and mappings (9.2, 9.3) ----

// One GF100-format address space and the TLB scope its invalidates use.
struct NvFermiVm {
  NvFermiVm(allocators::IAllocator& allocator, nv_memfifo::INvMemFifoTableMemory& tables) : space(allocator, tables) {}
  nv_memfifo::NvMemFifoAddressSpace space;
  NvFermiTlbScope scope = NvFermiTlbScope::Space;
};

struct NvFermiMapping {
  uint64_t va = 0;
  uint64_t bytes = 0;
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;
  uint64_t physical = 0;           // VRAM offset or system bus address of the first page (contiguous)
  uint8_t page_shift = 0;          // 12 or the big page (16, 17); 0: the largest that fits
  uint8_t kind = 0;                // 9.3; a compressed kind asks for compression
  bool read_only = false;
  bool privileged = false;
};

struct NvFermiMapped {
  uint8_t kind = 0;                // the kind the PTEs hold (the fallback when no tags were free)
  bool compressed = false;
  uint32_t comptag_first = 0;
  uint32_t comptag_count = 0;
};

// ---- The memory of one GPU ----

struct NvFermiMemoryConfig {
  NvFermiFb fb;                    // nvf_fb_detect
  NvFermiBarLayout bars;           // nvf_bar_layout / nvf_size_bars
  bool big_page_64k = false;       // 9.6: 128 KiB by default
  uint64_t instance_bytes = 0;     // 0: min(BAR2 size, 32 MiB); a multiple of 64 KiB, at most the BAR2 size
  ByteView instance_view;          // the CPU's view of the instance BAR from offset 0, at least instance_bytes
  bool compression = true;         // set up the comptag RAM (9.7) when the layout has LTCs
  NvFermiLtcLayout ltc;            // nvf_ltc_read_layout (needed with compression)
};

enum class NvFermiMemoryStep : uint8_t {
  None, MmuControl, VramHeaps, InstanceRange, Bar2Space, Bar2Bind, DebugBuffers, Bar1Space, Bar1Bind, Comptags, Ready,
};
const char* nvf_memory_step_name(NvFermiMemoryStep step);

class NvFermiMemory {
 public:
  static constexpr uint64_t kDefaultInstanceBytes = 32ull << 20;
  static constexpr uint64_t kBlockBytes = 0x1000;    // instance blocks: 4 KiB, 4 KiB aligned
  static constexpr uint64_t kTrackedBlocks = 256;    // VRAM blocks the VRAM_USED table holds before it grows

  NvFermiMemory(allocators::IAllocator& allocator, const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  ~NvFermiMemory() { stop(); }
  NvFermiMemory(const NvFermiMemory&) = delete;
  NvFermiMemory& operator=(const NvFermiMemory&) = delete;

  // The steps above in order; on failure everything done is undone (bindings cleared, memory released) and `failed_step()` names the
  // step. NotFermi for a chip NvMemFifo does not describe as Fermi; BadArgument for a configuration that does not fit; NoSpace when VRAM
  // cannot hold the instance range or the comptag RAM; DeviceError for memory the hardware refuses; Timeout from a wait.
  [[nodiscard]] NvFermiStatus start(const NvFermiMemoryConfig& config);
  // Unbinds BAR1 and BAR2 and releases everything. Safe to call twice.
  void stop();
  bool ready() const { return step_ == NvFermiMemoryStep::Ready; }
  NvFermiMemoryStep failed_step() const { return failed_step_; }

  // E8: VRAM and instance memory.
  [[nodiscard]] Optional<nv_memfifo::NvMemFifoVramBlock> allocate_vram(const nv_memfifo::NvMemFifoVramRequest& request);
  [[nodiscard]] bool release_vram(uint64_t address);
  // The VRAM the device holds (section 17 VRAM_USED): the instance range (BAR page tables, instance blocks, contexts), the comptag RAM
  // and every block allocate_vram handed out and release_vram has not taken back. 0 when not ready.
  uint64_t vram_in_use() const { return instance_reserved_ + comptag_bytes_ + buffer_bytes_; }
  NvFermiInstanceMemory& instance() { return instance_; }
  NvFermiInstanceTables& instance_tables() { return instance_tables_; }

  // E5: a channel address space of `bytes` from 0 with its tables in instance memory (40-bit VA; the caller keeps the NvFermiVm).
  [[nodiscard]] NvFermiStatus create_vm(NvFermiVm& vm, uint64_t bytes);
  // Maps, then invalidates the space's TLB. A compressed kind on VRAM with big pages gets comptag lines, cleared first (9.7); without free
  // lines, or for small pages or system memory, the PTEs take the uncompressed fallback kind (9.3). BadArgument for an invalid kind or a
  // range the space refuses; NoSpace when a table cannot be allocated (nothing stays mapped); Timeout from the clear or the invalidate.
  [[nodiscard]] NvFermiStatus map(NvFermiVm& vm, const NvFermiMapping& mapping, NvFermiMapped* out);
  // Unmaps, invalidates, then gives the comptag lines back.
  [[nodiscard]] NvFermiStatus unmap(NvFermiVm& vm, uint64_t va, uint64_t bytes, const NvFermiMapped& mapped);

  // E7: the BAR address spaces and their recovery (14.5 / 10.11: rewrite the binding after an MMU fault on that BAR).
  NvFermiVm& bar1() { return bar1_; }
  NvFermiVm& bar2() { return bar2_; }
  uint64_t bar1_block() const { return bar1_block_.vram; }
  uint64_t bar2_block() const { return bar2_block_; }
  [[nodiscard]] NvFermiStatus rebind_bar1();
  [[nodiscard]] NvFermiStatus rebind_bar2();
  // PEEPHOLE fault: read 0x001718 and write the value back.
  void touch_peephole();

  // E3: the GPC MMU debug buffers (7.6 step 4) and the flush page.
  uint64_t mmu_rd() const { return mmu_rd_.vram; }
  uint64_t mmu_wr() const { return mmu_wr_.vram; }
  uint64_t flush_page() const { return flush_page_.bus(); }
  uint32_t big_page_bytes() const { return big_page_64k_ ? 0x10000u : 0x20000u; }

  // E4/E8: the comptag RAM.
  bool compression() const { return tags_.tags() != 0; }
  const NvFermiComptagPlan& comptag_plan() const { return plan_; }
  uint64_t comptag_ram() const { return comptag_ram_; }
  uint32_t tag_base() const { return tag_base_; }

 private:
  [[nodiscard]] NvFermiStatus run(const NvFermiMemoryConfig& config);
  [[nodiscard]] NvFermiStatus start_bar2();
  [[nodiscard]] NvFermiStatus start_bar1();
  [[nodiscard]] NvFermiStatus start_comptags(const NvFermiMemoryConfig& config);
  [[nodiscard]] NvFermiStatus bind(uint32_t bar, uint64_t block, const nv_memfifo::NvMemFifoPdb& pdb, uint64_t bar_bytes);
  [[nodiscard]] NvFermiStatus invalidate(NvFermiVm& vm);

  allocators::IAllocator& allocator_;
  NvFermiChip chip_;
  nv_memfifo::NvMemFifoChip mchip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;

  NvFermiMemoryStep step_ = NvFermiMemoryStep::None;
  NvFermiMemoryStep failed_step_ = NvFermiMemoryStep::None;
  bool big_page_64k_ = false;
  bool bar1_bound_ = false;
  bool bar2_bound_ = false;
  uint64_t bar1_bytes_ = 0;
  uint64_t bar2_bytes_ = 0;

  driver::DmaBuffer flush_page_;
  nv_memfifo::NvMemFifoVramAllocator vram_;
  bool vram_ready_ = false;
  uint64_t instance_vram_ = 0;
  NvFermiInstanceMemory instance_;
  NvFermiInstanceTables instance_tables_;
  NvFermiSystemTables system_tables_;
  NvFermiVm bar2_;
  uint64_t bar2_block_ = 0;
  NvFermiInstanceBlock mmu_rd_;
  NvFermiInstanceBlock mmu_wr_;
  NvFermiVm bar1_;
  NvFermiInstanceBlock bar1_block_;

  NvFermiLtcLayout ltc_;
  NvFermiComptagPlan plan_;
  uint64_t comptag_ram_ = 0;
  bool comptag_allocated_ = false;
  uint32_t tag_base_ = 0;
  nv_memfifo::NvMemFifoTagAllocator tags_;

  // VRAM_USED accounting.
  uint64_t instance_reserved_ = 0;
  uint64_t comptag_bytes_ = 0;
  uint64_t buffer_bytes_ = 0;
  // allocate_vram blocks: address -> bytes. Made by start() and dropped by stop(), so a stopped object holds no memory.
  UniquePointer<Dictionary<uint64_t, uint64_t>> buffer_sizes_;
};

}  // namespace hardware::nv_fermi
