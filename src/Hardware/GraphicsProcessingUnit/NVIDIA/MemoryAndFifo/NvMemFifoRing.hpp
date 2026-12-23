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

// Ring management (docs/Hardware/Nvidia/MemoryAndFifo.md 6.5, 10.2, 10.9 progress tracking, 10.10 and 10.11): the NV04-NV4x pushbuffer
// ring with its 32-word skip area, wrap-around through a JUMP and free-space rule, and the NV50+ GPFIFO ring with its free-entry rule,
// kick (write barrier, GP_PUT, the GV100+ USERD read-back and doorbell), GET read-back, TOP_LEVEL_GET and the progress-semaphore value.
//
// USERD is reached through an IRegisterSpace: a window of BAR0 (NV04-NV4x, NV50/G84), of BAR1 (GF100-GP10x), or of whatever mapping the
// driver gave a GV100+ USERD. Not synchronized: the channel's owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// The CPU write barrier between filling a ring and writing PUT (6.5): orders the ring's stores before the store to USERD.
void nvmf_write_barrier();

// ---- NV04-NV4x pushbuffer ring (10.10) ----

class NvMemFifoDmaRing {
 public:
  static constexpr uint32_t kSkipWords = 32;   // NOUVEAU_DMA_SKIPS: 128 bytes of NOPs that are never jumped into

  // `ring` is the CPU's view of the ring; `ring_offset` its byte offset in the pushbuffer DMA object (what PUT, GET and the JUMP use).
  NvMemFifoDmaRing(const NvMemFifoChip& chip, ArrayView<uint32_t> ring, uint32_t ring_offset)
      : chip_(chip), ring_(ring), offset_(ring_offset) {}

  // Fills the skip area with NOPs and starts writing after it. False for a ring too small (or too large for 32-bit offsets), a misaligned
  // offset, or a GPFIFO chip.
  [[nodiscard]] bool init();
  // Waits until `words` words can be written at the current position (wrapping through a JUMP to the ring start when the end is reached).
  // Timeout when GET does not move for 2000 ms; BadArgument for more than the ring can ever hold.
  [[nodiscard]] NvMemFifoWait reserve(driver::IRegisterSpace& userd, driver::ITimeSource& time, uint32_t words);
  // The words that may be written now (after reserve), and how many of them were.
  ArrayView<uint32_t> space() const;
  [[nodiscard]] bool advance(uint32_t words);
  // Write barrier, then DMA_PUT (USERD +0x40) = the byte offset of the current position.
  void kick(driver::IRegisterSpace& userd);

  uint32_t current() const { return cur_; }   // word index of the next write
  uint32_t put() const { return put_; }
  uint32_t free() const { return free_; }
  uint32_t max() const { return max_; }
  // DMA_GET as a word index of the ring; empty for a value outside it or inside the skip area (the fetcher is in a called buffer or
  // in the skip area: ignored).
  [[nodiscard]] Optional<uint32_t> get_index(uint32_t dma_get) const;

 private:
  [[nodiscard]] Optional<uint32_t> read_get(driver::IRegisterSpace& userd) const;
  NvMemFifoChip chip_;
  ArrayView<uint32_t> ring_;
  uint32_t offset_ = 0;
  uint32_t max_ = 0;     // last usable word index (the ring minus 2 words: room for the JUMP)
  uint32_t cur_ = 0;
  uint32_t put_ = 0;
  uint32_t free_ = 0;
  bool ready_ = false;
};

// ---- NV50+ GPFIFO ring (10.11) ----

class NvMemFifoGpfifoRing {
 public:
  // `ring` holds `entries` 8-byte entries (2 words each); `entries` is a power of two of at least 2.
  NvMemFifoGpfifoRing(const NvMemFifoChip& chip, ArrayView<uint32_t> ring, uint32_t entries) : chip_(chip), ring_(ring), entries_(entries) {}

  [[nodiscard]] bool init();
  // Free entries: GP_GET - cur - 1, modulo the ring (the last entry is never filled).
  uint32_t free() const { return (get_ - cur_ - 1) & (entries_ - 1); }
  // Reads GP_GET (USERD +0x88) and keeps it if it lies inside the ring. Returns whether it did.
  [[nodiscard]] bool update_get(driver::IRegisterSpace& userd);
  // Waits until `entries` entries are free; Timeout when GP_GET does not move for 2000 ms.
  [[nodiscard]] NvMemFifoWait reserve(driver::IRegisterSpace& userd, driver::ITimeSource& time, uint32_t entries);
  // Writes one entry at the current position (refused when full or when the class cannot carry it).
  [[nodiscard]] NvMemFifoGpError push(const NvMemFifoGpEntry& entry);
  // Write barrier, GP_PUT (USERD +0x8c) = the current position; GV100+: read USERD back, then the doorbell token to USERMODE +0x90.
  // Unsupported on GV100+ without a token (the document gives none for GV100) or without a USERMODE space.
  [[nodiscard]] NvMemFifoWait kick(driver::IRegisterSpace& userd, driver::IRegisterSpace* usermode, Optional<uint32_t> token);

  uint32_t current() const { return cur_; }
  uint32_t get() const { return get_; }
  uint32_t entries() const { return entries_; }

 private:
  NvMemFifoChip chip_;
  ArrayView<uint32_t> ring_;
  uint32_t entries_ = 0;
  uint32_t cur_ = 0;
  uint32_t get_ = 0;
  bool ready_ = false;
};

// NV50-GP10x: TOP_LEVEL_GET (USERD +0x58, +0x5c [7:0] address bits 39:32, bit 31 valid), the pushbuffer GET for reuse. Empty while not
// valid. The high word is read before and after the low one, so a carry between the reads is not mixed in.
[[nodiscard]] Optional<uint64_t> nvmf_top_level_get(driver::IRegisterSpace& userd);

// GF100+ progress semaphore (10.9): (GPFIFO index of the next entry << 15) | pushbuffer word index after the submission. Empty when the
// word index does not fit 15 bits or the GPFIFO index 17.
[[nodiscard]] Optional<uint32_t> nvmf_progress_value(uint32_t next_gp_index, uint32_t push_word_index);
inline uint32_t nvmf_progress_gp_index(uint32_t value) { return value >> 15; }
inline uint32_t nvmf_progress_push_word(uint32_t value) { return value & 0x7fff; }

}  // namespace hardware::nv_memfifo
