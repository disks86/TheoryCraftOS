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

// PFIFO of the NV30/NV40 families (docs/Hardware/Nvidia/NV30NV40.md sections 10 and 14): initialisation, channel start and stop with the
// RAMFC entry, the Curie engine-context binding, pause and resume, USERD, and the interrupt half with the software object.
//
// The register sequences are MemoryAndFifo's (nvmf_nv04_fifo_init, nvmf_nv04_ramfc, nvmf_nv04_channel_stop, nvmf_nv04_pfifo_intr,
// nvmf_nv04_fifo_pause); this class runs them against the shadow of the RAMFC area and writes the changed entries to instance memory. Where
// the document's procedure differs from what MemoryAndFifo does, this class does the document's:
//
//   - RUNOUT (bit 4) and RUNOUT_OVERFLOW (bit 8) are logged and acknowledged (section 14) instead of being masked as unknown bits.
//   - The Curie engine-context binding (section 10, "Binding an engine context") writes the RAMFC word to instance memory while CACHES is
//     still 0, so that PFIFO cannot load the channel between the register write and the RAMFC write.
//   - A software method is taken only on a subchannel whose last SET_OBJECT bound a software object of that channel (the ENGINE-nibble
//     rule of section 14), and only the methods of the NV10 software class exist: 0x0000 (bind) and 0x0500 (PAGE_FLIP, section 12).
//
// Threads: start/stop/bind/pause run under the device's channel lock and may sleep (pause polls). interrupt() runs in the interrupt
// routine: it only reads and writes PFIFO registers and the software object's atomics.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Objects.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint32_t kNv30Channels = 32;
inline constexpr uint32_t kNv30SoftwareHandles = 4;          // software objects one channel may name
inline constexpr uint32_t kNv30MethodPageFlip = 0x0500;     // NV10 software class (section 12)
inline constexpr uint32_t kNv30PfifoRunout = 1u << 4;
inline constexpr uint32_t kNv30PfifoRunoutOverflow = 1u << 8;

// The software objects of every channel (the NV10 software class). Registration runs in a thread (under the channel lock); the interrupt
// half reads it lock-free. A PAGE_FLIP method is counted per channel with its last data word, for the display code to pick up.
class Nv30SoftwareObjects final : public nv_memfifo::INvMemFifoSoftwareObjects {
 public:
  Nv30SoftwareObjects();
  // Registers `handle` as a software object of `channel`. False when the channel's slots are full or the handle is 0.
  [[nodiscard]] bool add(uint32_t channel, uint32_t handle);
  void remove(uint32_t channel, uint32_t handle);
  void clear_channel(uint32_t channel);
  // Takes the PAGE_FLIP requests of `channel` counted since the last call; `data` gets the last one's data word.
  uint32_t take_page_flips(uint32_t channel, uint32_t* data);

  // INvMemFifoSoftwareObjects (interrupt context).
  bool bind_object(uint32_t channel, uint32_t subchannel, uint32_t handle) override;
  bool method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override;

 private:
  struct alignas(kCacheLineBytes) Channel {
    // Every field is read and written with __atomic builtins only (the interrupt half runs beside the registering thread).
    uint32_t handles[kNv30SoftwareHandles];
    uint32_t software_subchannels;   // bit s: subchannel s is bound to a software object
    uint32_t page_flips;
    uint32_t page_flip_data;
  };
  Channel channels_[kNv30Channels];
};

// What one pass of the interrupt half did.
struct Nv30FifoReport {
  nv_memfifo::NvMemFifoPfifoReport fifo;
  uint32_t runout = 0;              // RUNOUT / RUNOUT_OVERFLOW bits acknowledged
  uint32_t runout_channel = 0;
};

class Nv30Fifo {
 public:
  Nv30Fifo() = default;
  Nv30Fifo(const Nv30Fifo&) = delete;
  Nv30Fifo& operator=(const Nv30Fifo&) = delete;

  // Section 10, "PFIFO initialisation", on the layout of `instmem` (whose RAMHT, RAMFC and RAMRO it zeroed). `objects` must have been
  // initialized on the same instance memory: its RAMHT register value is checked against the one written.
  [[nodiscard]] Nv30Status initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Instmem& instmem, const Nv30Objects& objects);

  bool ready() const { return instmem_ != nullptr; }
  const nv_memfifo::NvMemFifoChip& fifo_chip() const { return fifo_chip_; }
  // Whether `channel` may be used (0-30: 31 is the "no channel" id).
  bool channel_usable(uint32_t channel) const { return fifo_chip_.channel_usable(channel); }
  // The BAR0 offset of a channel's USERD: 0x800000 + c * 0x10000 (Rankine), 0xc00000 + c * 0x1000 (Curie, the new area with CGET).
  [[nodiscard]] Optional<uint32_t> userd(uint32_t channel) const;
  // The RAMFC entry's instance address.
  [[nodiscard]] Optional<uint32_t> ramfc_entry(uint32_t channel) const;

  // Start: the RAMFC entry with the push buffer's DMA object and start offset, then the channel's MODE bit.
  [[nodiscard]] Nv30Status start_channel(uint32_t channel, uint32_t pushbuf_object, uint32_t push_offset, bool big_endian);
  // Stop (section 10): the loaded channel's registers are saved into its RAMFC entry, then its MODE bit is cleared. `free` also zeroes the
  // entry.
  [[nodiscard]] Nv30Status stop_channel(uint32_t channel, bool free);
  // Curie: binds a PGRAPH (or MPEG) context image (instance address, 16-byte aligned; 0 unbinds). Unsupported on Rankine.
  [[nodiscard]] Nv30Status bind_context(uint32_t channel, nv_memfifo::NvMemFifoNv40Context engine, uint32_t instance);
  // Pause before touching shared PFIFO/PGRAPH state; resume after (section 10). Timeout leaves PFIFO paused: resume it.
  [[nodiscard]] Nv30Status pause(driver::ITimeSource& time);
  [[nodiscard]] Nv30Status resume();

  // The PFIFO half of the interrupt handler. False when nothing was pending or the device is gone (report.fifo.device_gone).
  [[nodiscard]] bool interrupt(Nv30SoftwareObjects* software, Nv30FifoReport* report);

 private:
  driver::IRegisterSpace* bar0_ = nullptr;
  Nv30Instmem* instmem_ = nullptr;
  Nv30Chip chip_{};
  nv_memfifo::NvMemFifoChip fifo_chip_{};
};

}  // namespace hardware::nv_nv30
