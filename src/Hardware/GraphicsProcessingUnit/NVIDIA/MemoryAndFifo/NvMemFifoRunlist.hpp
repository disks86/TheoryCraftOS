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

// Runlists (docs/Hardware/Nvidia/MemoryAndFifo.md 7.10 and 10.6): the channel and TSG entries of every generation with the timeslice
// encoding, a validating writer that lays out a whole list (a TSG header followed by exactly its channels), the submit sequence of every
// generation with its 2000 ms pending poll, and a double-buffered runlist that builds into the buffer not currently submitted.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_memfifo {

// The timeslice of a TSG: (timeout << scale) x 1024 ns. nouveau writes 128 / 3 (about 1.05 ms) on every generation; a timeout of 0 is
// refused (the hardware treats it as 1, 10.6).
struct NvMemFifoTimeslice {
  uint8_t timeout = 128;
  uint8_t scale = 3;   // [3:0]
};

struct NvMemFifoRunlistItem {
  bool tsg = false;
  uint32_t id = 0;               // channel id, or TSG id
  uint32_t tsg_channels = 0;     // TSG: how many channel entries follow (GK110-GP10x 1-63, GV100+ 1-128)
  NvMemFifoTimeslice timeslice;  // TSG
  uint8_t runqueue = 0;          // GP100+: the PBDMA of the runlist that serves the channel (GP100-GP10x [15:14]; GV100+ bit 1)
  uint64_t instance = 0;         // GM107+: the channel's instance block (4 KiB aligned, VRAM)
  uint64_t userd = 0;            // GV100+: the channel's USERD (512-byte aligned, VRAM)
};

// One entry into `entry` (runlist_entry_bytes long). False when the chip has no runlists, a field does not fit, or the entry kind does
// not exist on the chip (TSGs before GK110).
[[nodiscard]] bool nvmf_runlist_entry(const NvMemFifoChip& chip, const NvMemFifoRunlistItem& item, ByteView entry);

// Lays out `items` from the start of `buffer` and returns the entry count. Refuses (empty) an item the chip cannot encode, a TSG whose
// declared channel count does not match the channel entries that follow it before the next TSG or the end (BAD_TSG on hardware), a
// channel outside a TSG on a chip whose runlists hold only TSGs (GV100+ require every channel in a TSG), or a buffer too small.
[[nodiscard]] Optional<uint32_t> nvmf_runlist_write(const NvMemFifoChip& chip, ArrayView<const NvMemFifoRunlistItem> items, ByteView buffer);

struct NvMemFifoRunlistTarget {
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;   // VRAM or non-coherent system memory only (7.10)
  uint64_t address = 0;                                   // 4 KiB aligned, below 2^40
  uint32_t runlist = 0;                                   // GK104-TU10x: the runlist id
  uint32_t block = 0;                                     // GA100+: the runlist register block (BAR0 address, PTOP)
};

// The submit of 7.10 for `count` entries, then the pending poll (2000 ms). Unsupported before NV50 and on GSP-RM-only chips.
[[nodiscard]] NvMemFifoWait nvmf_runlist_submit(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                const NvMemFifoRunlistTarget& target, uint32_t count);

// A double-buffered runlist: commit() writes the new list into the buffer that is not submitted, submits it and makes it the current one.
// A failed write leaves the current list in place; a submit that times out still flips (the hardware may be reading the new one).
class NvMemFifoRunlist {
 public:
  struct Buffer {
    ByteView view;
    uint64_t address = 0;
    NvMemFifoAperture aperture = NvMemFifoAperture::Vram;
  };
  NvMemFifoRunlist(const NvMemFifoChip& chip, Buffer first, Buffer second, uint32_t runlist = 0, uint32_t block = 0)
      : chip_(chip), runlist_(runlist), block_(block) {
    buffers_[0] = first;
    buffers_[1] = second;
  }
  [[nodiscard]] NvMemFifoWait commit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvMemFifoRunlistItem> items);
  uint32_t current() const { return current_; }   // index of the submitted buffer, 1 before the first commit
  uint32_t count() const { return count_; }

 private:
  NvMemFifoChip chip_;
  Buffer buffers_[2];
  uint32_t runlist_ = 0;
  uint32_t block_ = 0;
  uint32_t current_ = 1;
  uint32_t count_ = 0;
};

}  // namespace hardware::nv_memfifo
