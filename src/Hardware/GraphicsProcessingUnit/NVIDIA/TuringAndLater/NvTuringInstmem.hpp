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

// Instance memory of the non-GSP path (docs/Hardware/Nvidia/TuringAndLater.md 4.3, 7.2 steps 2 to 4, 9.6 step 1, 10.2, 15 step 4): the VRAM
// the driver keeps for itself, and how the CPU reaches it.
//
// The CPU has no plain memory view of VRAM (BAR1 and BAR2 are register windows here, DriverArchitecture.md 3.1), while the builders of
// this unit and MemoryAndFifo fill structures through byte views. So every VRAM object the CPU fills has a shadow: a system-memory copy of
// the same size that the builders write into, and that is written to VRAM through the PRAMIN window of 4.3 (BAR0 0x700000, 32-bit
// accesses) when it is complete. The objects are:
//
//   - shadowed objects (allocate with a shadow): instance blocks of the BARs and channels, written out once before the GPU is told where
//     they are (INvTuringVramSync); the GPU may write them afterwards (RAMFC is saved there on a channel switch), so a shadow is not
//     written out again by itself;
//   - page tables (INvMemFifoTableMemory, for the BAR1, BAR2 and channel address spaces): the GPU only reads them, so the shadow stays the
//     truth; after each change (tables_written) the words that differ from what VRAM holds (a second copy, the mirror) are written out;
//   - VRAM-only blocks (no shadow): memory only the GPU uses (the MMU debug buffers of 7.2 step 3, USERD, the copy engine's method
//     buffer), reached by the CPU through a BAR mapping if at all.
//
// For suspend (15 step 4: "instance memory objects that must survive ... are copied out of VRAM into system memory word by word and copied
// back on resume") save() reads every shadowed object back into its shadow and restore() writes every shadow (objects and tables) to VRAM.
//
// Every PRAMIN batch ends with a read of the last word written, so the posted BAR0 writes have reached VRAM before the call returns (the
// "write then read back" of 10.6). Calls are serialized by the object's lock (the PRAMIN window is one register); none may come from
// interrupt context.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

// One VRAM block the driver keeps.
struct NvTuringVramObject {
  uint64_t address = 0;   // VRAM offset
  uint64_t bytes = 0;     // a multiple of 4 KiB
  ByteView shadow;        // the CPU's copy; empty for a VRAM-only block
  uint64_t handle = 0;    // non-zero while allocated
  bool valid() const { return handle != 0; }
};

struct NvTuringInstmemCounts {
  uint32_t objects = 0;           // shadowed objects and VRAM-only blocks
  uint32_t tables = 0;
  uint64_t bytes = 0;             // VRAM taken by both
  uint64_t words_written = 0;     // 32-bit PRAMIN writes so far
};

class NvTuringInstmem final : public nv_memfifo::INvMemFifoTableMemory, public INvTuringVramSync {
 public:
  explicit NvTuringInstmem(allocators::IAllocator& allocator) : allocator_(allocator), records_(allocator) {}
  ~NvTuringInstmem() { shutdown(); }
  NvTuringInstmem(const NvTuringInstmem&) = delete;
  NvTuringInstmem& operator=(const NvTuringInstmem&) = delete;

  // Takes over the heaps of `vram` (nv_turing_detect_vram, or the usable FB regions GSP-RM reports) for the allocations; `bar0` and the
  // PRAMIN window of `chip` for the writes. Without `gsp_rm` Unsupported on GSP-only chips (nothing but GSP-RM may own their VRAM);
  // with it any chip of 1.1 (the PRAMIN window of 4.3 exists on every one). BadArgument for no usable heap.
  [[nodiscard]] NvTuringMemStatus init(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const nv_memfifo::NvMemFifoVram& vram, bool gsp_rm = false);
  // Frees every object and table (their VRAM and shadows). The objects handed out are invalid afterwards.
  void shutdown();
  bool ready() const { return ready_; }

  // `bytes` of VRAM (rounded up to 4 KiB) aligned to `align` (a power of two, at least 4 KiB). With `shadowed`, a zeroed shadow and the
  // VRAM written to zero through PRAMIN (10.2: instance blocks are zeroed before use); without, the VRAM is left as it is. Empty when VRAM
  // or system memory ran out, or PRAMIN failed (nothing is kept).
  [[nodiscard]] Optional<NvTuringVramObject> allocate(uint64_t bytes, uint64_t align, bool shadowed);
  // Gives the object back. False for an object this does not hold.
  bool release(const NvTuringVramObject& object);

  // Writes [offset, offset + bytes) of the object's shadow to VRAM (4-byte aligned and sized, inside the object). Dead when PRAMIN fails.
  [[nodiscard]] NvTuringMemStatus write_out(const NvTuringVramObject& object, uint64_t offset, uint64_t bytes);
  // Reads the same range of VRAM back into the shadow.
  [[nodiscard]] NvTuringMemStatus read_in(const NvTuringVramObject& object, uint64_t offset, uint64_t bytes);
  // Any VRAM through PRAMIN: 32-bit words, 4-byte aligned. Dead when the window cannot reach the address.
  [[nodiscard]] NvTuringMemStatus write_words(uint64_t vram_address, ConstByteView bytes);
  [[nodiscard]] NvTuringMemStatus read_words(uint64_t vram_address, ByteView out);

  // INvTuringVramSync: `bytes` is the shadow of the VRAM at `vram_address`.
  [[nodiscard]] bool vram_written(uint64_t vram_address, ConstByteView bytes) override;

  // 15 step 4: every shadowed object read back into its shadow (the GPU wrote some of them, RAMFC), and on resume every shadow and table
  // written to VRAM again. The first failure is returned; restore() tries every object.
  [[nodiscard]] NvTuringMemStatus save();
  [[nodiscard]] NvTuringMemStatus restore();

  // INvMemFifoTableMemory: tables in VRAM with a shadow and a mirror (zeroed in both and in VRAM).
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  // Writes the words of every table whose shadow differs from its mirror. A failure is kept for table_error() (the interface returns
  // nothing): the next map of a space sees it there.
  void tables_written() override;
  NvTuringMemStatus table_error() const { return table_error_; }

  NvTuringInstmemCounts counts() const;
  const nv_memfifo::NvMemFifoChip& memfifo_chip() const { return mchip_; }

 private:
  struct Record {
    explicit Record(allocators::IAllocator& allocator) : shadow(allocator), mirror(allocator) {}
    ByteBuffer shadow;   // empty for a VRAM-only block
    ByteBuffer mirror;   // tables: what VRAM holds
    uint64_t address = 0;
    uint64_t bytes = 0;
    bool table = false;
  };
  [[nodiscard]] Record* find(uint64_t address);
  [[nodiscard]] Record* make(uint64_t bytes, uint64_t align, bool shadowed, bool table);
  void drop(Record* record);
  // With the lock held.
  [[nodiscard]] bool write_locked(uint64_t vram_address, ConstByteView bytes);
  [[nodiscard]] bool read_locked(uint64_t vram_address, ByteView out);
  [[nodiscard]] bool flush_table(Record& record);

  allocators::IAllocator& allocator_;
  NvTuringChip chip_{};
  nv_memfifo::NvMemFifoChip mchip_{};
  driver::IRegisterSpace* bar0_ = nullptr;
  Optional<nv_memfifo::NvMemFifoVramAllocator> vram_;
  Hive<Record> records_;
  kernel::Mutex lock_;
  uint64_t words_written_ = 0;
  NvTuringMemStatus table_error_ = NvTuringMemStatus::Ok;
  bool ready_ = false;
};

// A register-space view of system memory the GPU writes (a fence slot buffer, 10.10): aligned 8- to 64-bit accesses with atomic loads and
// stores, so a word the GPU writes is read whole and never cached in a register. Out-of-range or misaligned accesses read all-ones and
// drop the write, as a device would.
class NvTuringSysmemSpace final : public driver::IRegisterSpace {
 public:
  NvTuringSysmemSpace() = default;
  explicit NvTuringSysmemSpace(ByteView memory) : memory_(memory) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return memory_.size(); }

 private:
  [[nodiscard]] bool fits(uint64_t offset, uint8_t bytes) const;
  ByteView memory_;
};

}  // namespace hardware::nv_turing
