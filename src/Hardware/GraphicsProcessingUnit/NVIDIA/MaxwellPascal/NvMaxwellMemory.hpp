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

// The memory stage of a Maxwell / Pascal discrete GPU (docs/Hardware/Nvidia/MaxwellPascal.md section 7 step 4: "FB, RAM and LTC (7.4, 7.5),
// then the MMU (9) and the BARs (9.4)"), run by NvMaxwellDevice after the FB size and the LTC parameters are known:
//
//   1. VRAM management: MemoryAndFifo's VRAM allocator over the heaps of the FB detection (7.4 steps 1-2: the upper heap of a mixed board
//      takes neither compressed nor displayable surfaces).
//   2. 7.4 step 4: the system-memory flush page (one 4 KiB device page below 2^40).
//   3. 7.4 step 5: the two MMU debug buffers in VRAM (size = the big page size, 4 KiB aligned). GM200+ get them through 0x100cc8 / 0x100ccc;
//      on GM107/GM108 the PGRAPH init writes them (gm107_debug_words()).
//   4. 7.4 steps 6-8 with step 5 through nvmaxwell_fb_mmu_init: the remapper off on Pascal, the big page mode (GM107/GM108: 128 KiB global;
//      GM200..GM206: per space, the unit's spaces use 128 KiB; Pascal: per space, 64 KiB), the GP100 HSMMU copies.
//   5. 7.5 steps 2-3: the compression tag store in VRAM where the chip has a base rule (GM107..GM206; the Pascal dGPUs have none, 19), and
//      the per-chip LTC set-up of nvmaxwell_ltc_init.
//   6. 9.4: the BAR1 and BAR2 address spaces. Page tables in coherent system memory (the walker's tables carry their aperture); each
//      instance block is 4 KiB of VRAM (BAR*_BLOCK holds a VRAM address, 5.2) written through the PRAMIN window (MemoryAndFifo 6.1), since
//      nothing maps VRAM for the CPU before BAR2 is bound. BAR1 maps its whole aperture 1:1 onto VRAM [0, size): the firmware's console
//      reaches the screen through BAR1 before the bind, and keeps working after it (the status file's decisions). BAR2 has every table of
//      its aperture preallocated at 4 KiB pages, so mapping instance memory into it never allocates. Bound in the order BAR1, BAR2.
//
// stop() undoes all of it in reverse: BAR2 and BAR1 unbound (with their waits), the spaces shut down, every VRAM block and system page given
// back. Not synchronized: the device runs start() and stop() under its owner's lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

// Page tables (and other small structures the GPU reads) in coherent system memory, one device allocation each. The GPU address is the
// bus address; it must lie below the chip's system-memory limit (40 bits, Pascal 47: 9.1), or the table is refused.
class NvMaxwellSystemTables final : public nv_memfifo::INvMemFifoTableMemory {
 public:
  explicit NvMaxwellSystemTables(allocators::IAllocator& allocator) : allocator_(allocator), buffers_(allocator) {}
  ~NvMaxwellSystemTables() { buffers_.clear(); }
  NvMaxwellSystemTables(const NvMaxwellSystemTables&) = delete;
  NvMaxwellSystemTables& operator=(const NvMaxwellSystemTables&) = delete;

  void set_limit_bits(uint8_t bits) { limit_bits_ = bits; }
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  // The CPU's writes cleaned to memory (a no-op on cache-coherent x86, a clean on the others).
  void tables_written() override;
  uint64_t count() const { return buffers_.count(); }
  // Once every table is back: the bookkeeping memory too (a Hive keeps its blocks for reuse).
  void trim() {
    if (buffers_.count() == 0) buffers_.clear();
  }

 private:
  allocators::IAllocator& allocator_;
  Hive<driver::DmaBuffer> buffers_;
  uint8_t limit_bits_ = 40;
};

// One block of VRAM the memory stage owns.
struct NvMaxwellVramBlock {
  uint64_t address = 0;
  uint64_t bytes = 0;
  bool valid = false;
};

struct NvMaxwellMemoryReport {
  NvMaxwellBigPage big_page = NvMaxwellBigPage::PerSpace;   // what 0x100c80 was set to
  uint32_t space_big_page_bytes = 0;                        // the big page of the unit's spaces
  uint64_t flush_page = 0;                                  // bus address of the flush page
  NvMaxwellVramBlock debug_write, debug_read;               // 7.4 step 5
  NvMaxwellVramBlock tag_store;                             // 7.5 step 2 (valid only where compression is set up)
  uint32_t tag_lines = 0;
  uint32_t tag_base = 0;                                    // 0x17e278
  NvMaxwellVramBlock bar1_block, bar2_block;                // the instance blocks
  uint64_t bar1_bytes = 0, bar2_bytes = 0;                  // the apertures the spaces cover
  uint64_t bar1_identity_bytes = 0;                         // BAR1 [0, n) -> VRAM [0, n)
};

class NvMaxwellMemory {
 public:
  NvMaxwellMemory(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  ~NvMaxwellMemory() { stop(); }
  NvMaxwellMemory(const NvMaxwellMemory&) = delete;
  NvMaxwellMemory& operator=(const NvMaxwellMemory&) = delete;

  // Steps 1-6 above. `bar1_bytes` / `bar2_bytes` are the PCI apertures (powers of two, at least 1 MiB). Unsupported for a Tegra chip or a
  // chip without VRAM (the Tegra unit's), BadArgument for an aperture the spaces cannot cover, OutOfMemory for VRAM or system memory,
  // Timeout / DeviceLost / PrivError from a register wait or read. Everything done so far is undone on failure.
  [[nodiscard]] NvMaxwellStatus start(const NvMaxwellChip& chip, const NvMaxwellFbInfo& fb, const NvMaxwellLtcInfo& ltc, uint64_t bar1_bytes,
                                      uint64_t bar2_bytes);
  void stop();
  bool running() const { return running_; }

  const NvMaxwellMemoryReport& report() const { return report_; }
  // GM107/GM108: the words for 0x4188b4 / 0x4188b8 (7.4 step 5, written by the PGRAPH init). Empty elsewhere or before start().
  Optional<uint32_t> gm107_debug_word(bool write) const;

  // VRAM for the engines. Empty when no heap has room or the request is malformed.
  [[nodiscard]] Optional<NvMaxwellVramBlock> allocate_vram(uint64_t bytes, uint64_t alignment, bool compressed = false, bool scanout = false);
  void release_vram(NvMaxwellVramBlock& block);
  uint32_t vram_allocations() const { return vram_.allocation_count(); }

  NvMaxwellSystemTables& system_tables() { return tables_; }
  NvMaxwellAddressSpace& bar1() { return bar1_; }
  const NvMaxwellAddressSpace& bar1() const { return bar1_; }
  NvMaxwellAddressSpace& bar2() { return bar2_; }

  // Writes `words` to VRAM at `address` (4-byte aligned) through the PRAMIN window, then flushes host writes (0x070000). DeviceLost /
  // PrivError for a dead window, BadArgument for a misaligned address.
  [[nodiscard]] NvMaxwellStatus write_vram(uint64_t address, ArrayView<const uint32_t> words);
  // The same for bytes (address and size 4-byte aligned).
  [[nodiscard]] NvMaxwellStatus write_vram_bytes(uint64_t address, ConstByteView bytes);
  // One VRAM word through the PRAMIN window (4-byte aligned). DeviceLost / PrivError for a dead window, BadArgument otherwise.
  [[nodiscard]] NvMaxwellStatus read_vram32(uint64_t address, uint32_t* value);
  // A 4 KiB instance block in VRAM for `root` (9.1): built in a CPU copy, zero but for the root words, and written whole (then flushed).
  [[nodiscard]] NvMaxwellStatus write_instance_block(const NvMaxwellVramBlock& block, const nv_memfifo::NvMemFifoPdb& root);
  // The chip start() was given (valid while running()).
  const NvMaxwellChip& chip() const { return chip_; }

 private:
  [[nodiscard]] NvMaxwellStatus run(const NvMaxwellChip& chip, const NvMaxwellFbInfo& fb, const NvMaxwellLtcInfo& ltc);
  [[nodiscard]] NvMaxwellStatus setup_mmu();
  [[nodiscard]] NvMaxwellStatus setup_ltc(const NvMaxwellLtcInfo& ltc);
  [[nodiscard]] NvMaxwellStatus setup_bar(uint32_t bar, NvMaxwellAddressSpace& space, uint64_t bytes, NvMaxwellVramBlock* block);

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvMaxwellChip chip_;
  nv_memfifo::NvMemFifoVramAllocator vram_;
  NvMaxwellSystemTables tables_;          // before the spaces: they give their tables back into it when they shut down
  NvMaxwellAddressSpace bar1_;
  NvMaxwellAddressSpace bar2_;
  driver::DmaBuffer flush_page_;
  NvMaxwellMemoryReport report_;
  uint64_t vram_bytes_ = 0, vram_lower_bytes_ = 0;
  bool vram_ready_ = false;
  bool bar1_bound_ = false, bar2_bound_ = false;
  bool running_ = false;
};

}  // namespace hardware::nv_maxwell
