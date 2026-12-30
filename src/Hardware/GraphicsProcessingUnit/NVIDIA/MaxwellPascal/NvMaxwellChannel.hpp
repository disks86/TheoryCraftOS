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

// Command submission on Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 10, register table 5.8; the channel model of
// NVE0Kepler.md 10, which section 10 refers to): the channel's instance block (the page directory of 9.1 and the RAMFC of 10.1), its
// USERD, binding, enabling, disabling and unbinding, the runlist entries of 10.2 (TSG headers, the Maxwell channel entry, the Pascal entry
// with its runq bit) and their submit, the channel and TSG preempt of 10.3, and the GPFIFO entry and kick-off of 10.4.
//
// NvMaxwellScheduler keeps the channel groups (TSGs) and channels of every runlist and owns the double-buffered runlists: a channel is
// opened (10.1 steps 1-7) and closed (the stop sequence) through it, and the recovery of 14.3 (NvMaxwellFifoIntr) takes channels off a
// runlist through it.
//
//   NvMaxwellScheduler sched(allocator, chip, fifo);
//   s = sched.add_runlist(gr->runlist, buffer_a, buffer_b);               // runlist memory: VRAM (Tegra: non-coherent system memory)
//   s = sched.create_tsg(gr->runlist, 0, {});                             // Pascal: every channel in a TSG
//   s = sched.open_channel(bar0, time, channel, 0 /* tsg */, 0 /* runq */);
//   ... nvmaxwell_gpfifo_entry(...), nvmaxwell_kick(userd, put) ...
//   s = sched.close_channel(bar0, time, channel.id);
//
// Concurrency: every NvMaxwellScheduler call takes the scheduler's kernel::Mutex (it may wait up to 2 s for a runlist update or a preempt,
// so it is not for interrupt context). The free functions are not synchronized: they touch one channel's memory or one register sequence.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kChannelInstanceBytes = 0x1000;   // 10.1 step 1
inline constexpr uint32_t kRunlistEntryBytes = 8;           // 10.2
inline constexpr uint32_t kMaxRunlists = 16;                // 0x002274 bits 23:20, 0x800004 bits 19:16
inline constexpr uint32_t kMaxTsgChannels = 63;             // 10.2: TSG header bits 31:26
inline constexpr uint8_t kTsgTimesliceScaleMax = 3;         // 10.2: TSG header bits 15:14 (the timeout, bits 25:18, fills its uint8_t)
inline constexpr uint32_t kMaxRunlistEntries = 0xffff;      // 0x002274 bits 15:0
inline constexpr uint32_t kGpfifoMaxEntries = 1u << 31;     // RAMFC 0x4c bits 20:16: log2 of the entry count
inline constexpr uint32_t kSubdeviceAll = 0xfff;            // RAMFC 0x94 bits 11:0 (nouveau's value, 10.1)

// The USERD words of 10.1 step 4 and 10.4 (byte offsets in the channel's 0x200 bytes).
inline constexpr uint32_t kUserdGpGet = 0x88, kUserdGpPut = 0x8c;

struct NvMaxwellChannelMemory {
  ByteView instance;                  // the CPU's view of the 4 KiB instance block
  uint64_t instance_address = 0;      // its GPU address, 4 KiB aligned, below 2^40
  nv_memfifo::NvMemFifoAperture instance_aperture = nv_memfifo::NvMemFifoAperture::Vram;
  ByteView userd;                     // the CPU's view of the channel's 0x200 bytes of USERD (the slot of the BAR1 USERD array, 7.7)
  uint64_t userd_address = 0;         // its GPU address, 512-byte aligned, below 2^40
  nv_memfifo::NvMemFifoAperture userd_aperture = nv_memfifo::NvMemFifoAperture::Vram;
  uint64_t gpfifo_address = 0;        // the GPFIFO ring (GPU virtual address in the channel's space), 8-byte aligned, below 2^40
  uint32_t gpfifo_entries = 0;        // a power of two, 2..2^31
};

struct NvMaxwellChannelDesc {
  uint32_t id = 0;                    // channel ID < NvMaxwellFifoInfo::channels
  uint8_t runlist = 0;                // the runlist of the engine the channel feeds (PTOP, 10.2)
  bool privileged = false;            // a kernel channel: HCE_CTRL bit 5, Pascal CONFIG 0x100 (10.1)
  nv_memfifo::NvMemFifoPdb root;      // the channel's address space (9.1)
  bool replayable = false;            // Pascal: TEX/GCC faults to the replayable fault buffer
  NvMaxwellChannelMemory memory;
};

// 10.1 steps 2-4 in the channel's memory (no register is touched): the page directory (nvmaxwell_bind_instance), the RAMFC of the
// table (words not in it zero; Pascal privileged channels CONFIG 0x100), and the USERD words of step 4 cleared. BadArgument for memory
// that is too small or misplaced, a GPFIFO size that is not a power of two, an ID past 4095, VRAM on Tegra or peer memory anywhere.
[[nodiscard]] NvMaxwellStatus nvmaxwell_channel_prepare(const NvMaxwellChip& chip, const NvMaxwellChannelDesc& channel);

// 10.1 step 5 with the runlist select of the Kepler model (NVE0Kepler.md 10: 0x800004 bits 19:16 first, read-modify-write), then 0x800000 +
// 8 * id = 0x80000000 | target << 28 | instance >> 12 (target 0 VRAM, 2 coherent, 3 non-coherent system memory). BadArgument for an ID past
// 4095, a runlist past 15 or a misplaced block; DeviceLost when the GPU is gone.
[[nodiscard]] NvMaxwellStatus nvmaxwell_channel_bind(driver::IRegisterSpace& bar0, uint32_t id, uint8_t runlist, uint64_t instance,
                                                     nv_memfifo::NvMemFifoAperture aperture);
// 10.1 step 7: 0x800004 + 8 * id bit 10 (masked write).
[[nodiscard]] NvMaxwellStatus nvmaxwell_channel_enable(driver::IRegisterSpace& bar0, uint32_t id);
// The stop sequence's first step: 0x800004 + 8 * id bit 11 (masked write).
[[nodiscard]] NvMaxwellStatus nvmaxwell_channel_disable(driver::IRegisterSpace& bar0, uint32_t id);
// 0x800000 + 8 * id = 0.
[[nodiscard]] NvMaxwellStatus nvmaxwell_channel_unbind(driver::IRegisterSpace& bar0, uint32_t id);

// 10.3: 0x002634 = id (channel) or 0x01000000 | id (TSG), then bit 20 polled clear (2 s). Timeout, DeviceLost / PrivError; BadArgument for
// an ID past 4095.
[[nodiscard]] NvMaxwellStatus nvmaxwell_preempt(driver::IRegisterSpace& bar0, driver::ITimeSource& time, bool tsg, uint32_t id);

// 10.2 submit: 0x002270 = target << 28 | address >> 12 (target 0 VRAM, 3 non-coherent system memory), 0x002274 = runlist << 20 | count,
// then 0x002284 + 8 * runlist bit 20 polled clear (2 s). BadArgument for another aperture, a misplaced list, a runlist past 15 or more than
// 0xffff entries; Timeout, DeviceLost / PrivError.
[[nodiscard]] NvMaxwellStatus nvmaxwell_runlist_submit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint8_t runlist,
                                                       nv_memfifo::NvMemFifoAperture aperture, uint64_t address, uint32_t count);

// 10.4: a GPFIFO entry (8 bytes) for `words` 32-bit words of push buffer at `address` (4-byte aligned, below 2^40), 1..2^21 - 1 words.
struct NvMaxwellGpfifoEntry {
  uint32_t word0 = 0;
  uint32_t word1 = 0;
};
[[nodiscard]] Optional<NvMaxwellGpfifoEntry> nvmaxwell_gpfifo_entry(uint64_t address, uint32_t words, bool subroutine = false,
                                                                    bool no_prefetch = false);
// 10.4 kick-off: GP_PUT (USERD + 0x8c) = `put`. BadArgument for a USERD view under 0x200 bytes or `put` not below `entries`.
[[nodiscard]] NvMaxwellStatus nvmaxwell_kick(ByteView userd, uint32_t put, uint32_t entries);
// GP_GET (USERD + 0x88) as the host last wrote it back.
[[nodiscard]] Optional<uint32_t> nvmaxwell_gp_get(ConstByteView userd);

// ---- The scheduler ----

struct NvMaxwellRunlistBuffer {
  ByteView view;                      // the CPU's view of the list
  uint64_t address = 0;               // 4 KiB aligned, below 2^40
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;   // VRAM or non-coherent system memory (10.2)
};

struct NvMaxwellChannelRecord {
  uint32_t id = 0;
  uint8_t runlist = 0;
  bool in_tsg = false;
  uint32_t tsg = 0;
  uint8_t runq = 0;
  uint64_t instance = 0;              // the instance block, for the fault lookup of 14.3
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;
  bool dead = false;                  // taken off its runlist by a recovery; close_channel only unbinds it
};

class NvMaxwellScheduler {
 public:
  NvMaxwellScheduler(allocators::IAllocator& allocator, const NvMaxwellChip& chip, const NvMaxwellFifoInfo& fifo);
  NvMaxwellScheduler(const NvMaxwellScheduler&) = delete;
  NvMaxwellScheduler& operator=(const NvMaxwellScheduler&) = delete;

  // Gives runlist `runlist` its two buffers (each one list, the one not submitted is rewritten). BadArgument for a runlist no engine of
  // PTOP uses, misplaced buffers, VRAM on Tegra; InUse when the runlist has its buffers already.
  [[nodiscard]] NvMaxwellStatus add_runlist(uint8_t runlist, const NvMaxwellRunlistBuffer& first, const NvMaxwellRunlistBuffer& second);

  // A channel group on `runlist` (10.2): ID < channels, timeslice timeout 1..255 and scale 0..15 (nouveau 128 / 3). Not on the hardware
  // until it holds a channel. InUse for an ID taken; BadArgument otherwise.
  [[nodiscard]] NvMaxwellStatus create_tsg(uint8_t runlist, uint32_t id, nv_memfifo::NvMemFifoTimeslice timeslice = {});
  // InUse while it holds channels.
  [[nodiscard]] NvMaxwellStatus destroy_tsg(uint32_t id);

  // 10.1 steps 2-7: prepare the memory, bind, put the channel into its runlist (in TSG `tsg`, on runq `runq`), submit, enable. Pascal
  // channels must be in a TSG and may name runq 1 only when two PBDMAs serve the runlist; Maxwell channels take runq 0. Every step is
  // undone on failure (a failed submit is resubmitted without the channel). BadArgument, InUse (the ID is open), OutOfMemory, Timeout,
  // DeviceLost / PrivError.
  [[nodiscard]] NvMaxwellStatus open_channel(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellChannelDesc& channel,
                                             Optional<uint32_t> tsg, uint8_t runq = 0);
  // The stop sequence of 10.1: disable, preempt (its TSG when it has one, 10.3), off the runlist and submit, unbind. Every step runs even
  // when one failed; the first failure is returned (a Timeout from the preempt means the engine must be recovered, 14.3).
  [[nodiscard]] NvMaxwellStatus close_channel(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t id);

  // Rewrites and submits runlist `runlist` from the live (not dead) channels.
  [[nodiscard]] NvMaxwellStatus commit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint8_t runlist);

  // The channel whose instance block is at `instance` (14.3 fault lookup).
  [[nodiscard]] Optional<NvMaxwellChannelRecord> find_instance(uint64_t instance) const;
  [[nodiscard]] Optional<NvMaxwellChannelRecord> find_channel(uint32_t id) const;
  // The live channels of TSG `tsg` (or the channel itself when it has no TSG) into `out`; returns how many there are (more than fit
  // are counted, not stored).
  uint32_t group_of(uint32_t channel, ArrayView<uint32_t> out) const;
  // Marks the channels dead (they leave their runlist at the next commit; their IDs stay taken until closed). Returns how many were live.
  uint32_t kill(ArrayView<const uint32_t> channels);

  uint32_t runlist_entries(uint8_t runlist) const;   // the entry count last submitted
  uint32_t channel_count() const;

 private:
  struct Tsg {
    uint32_t id = 0;
    uint8_t runlist = 0;
    nv_memfifo::NvMemFifoTimeslice timeslice;
  };
  struct Runlist {
    bool present = false;
    NvMaxwellRunlistBuffer buffers[2];
    uint32_t current = 1;   // the buffer last submitted
    uint32_t count = 0;
    uint32_t pbdmas = 0;    // PBDMAs serving it (0x002390 + 4p)
  };
  NvMaxwellStatus commit_locked(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint8_t runlist);
  int64_t channel_index(uint32_t id) const;
  int64_t tsg_index(uint32_t id) const;
  uint32_t tsg_live_channels(uint32_t id) const;

  NvMaxwellChip chip_;
  nv_memfifo::NvMemFifoChip mf_;
  bool mf_ok_ = false;
  uint32_t channels_ = 0;
  uint32_t runlist_engines_ = 0;   // bit r: an engine of PTOP uses runlist r
  Runlist runlists_[kMaxRunlists];
  List<NvMaxwellChannelRecord> channel_list_;
  List<Tsg> tsgs_;
  List<nv_memfifo::NvMemFifoRunlistItem> scratch_;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::nv_maxwell
