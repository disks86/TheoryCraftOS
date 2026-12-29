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

// Channels, TSGs and runlists of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 6, 7.8 steps 4-6, 10.1-10.6, 10.8), on the
// MemoryAndFifo unit's RAMFC writer, channel control, runlist entry writer, GPFIFO ring and push-buffer writer:
//
//   - NvKeplerFifoManager: the FIFO of one device. start() allocates the USERD area (channels x 0x200 bytes), maps it through BAR1 and runs the
//     bring-up of 7.8 steps 1-5 with its BAR1 address (nvk_fifo_init), then step 6: a double-buffered runlist for every runlist an engine
//     of PTOP uses, each committed empty. It hands out channel ids (4096, 1024 on GK208) and TSG ids (GK110+), keeps which channel is on
//     which runlist and in which TSG, and commits runlists as 10.4 says: the new list built into the buffer that is not submitted,
//     0x002270 = target << 28 | address >> 12, 0x002274 = runlist << 20 | count, then 0x002284 + runlist * 8 bit 20 polled clear for up
//     to 10 s (section 6). Preemption is 10.5's: 0x002634 = channel id (or 0x01000000 | TSG id), bit 20 polled clear for 10 s.
//   - NvKeplerChannel: one GPFIFO channel (10.1): its instance block (RAMFC through nvmf_ramfc with the values of table 10.2, the VM
//     description of 9.4, the engine context pointers of 10.3), its USERD slot (cleared, 10.2), its GPFIFO ring and push buffer mapped in
//     its VM, the runlist field, bind and enable, and the runlist commit; destruction in 10.1's order (disable, preempt, off the runlist,
//     unbind). submit() copies a push segment into the push buffer, writes a GPFIFO entry (10.6), flushes the BAR write path and kicks
//     GP_PUT (USERD 0x8c, through BAR1).
//
// Not synchronized: runlist commits must be serialised (section 6), so the device holds one lock around this FIFO object and its
// channels. Nothing here runs in the interrupt routine (every commit and preempt waits).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerViewRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVm.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerRunlists = 16;             // 0x800004 bits 19:16
inline constexpr uint32_t kNvKeplerRunlistBase = 0x002270;
inline constexpr uint32_t kNvKeplerRunlistSubmit = 0x002274;
inline constexpr uint32_t kNvKeplerRunlistPending = 0x002284;   // + runlist * 8, bit 20
inline constexpr uint32_t kNvKeplerPreempt = 0x002634;
inline constexpr uint32_t kNvKeplerRunlistBlock = 0x002630;
inline constexpr uint32_t kNvKeplerRunlistFaultClear = 0x00262c;
inline constexpr uint32_t kNvKeplerPendingBit = 0x00100000;     // bit 20 of 0x002284 + rl * 8 and of 0x002634
inline constexpr uint32_t kNvKeplerPreemptTsg = 0x01000000;
inline constexpr uint32_t kNvKeplerNoTsg = 0xffffffffu;
inline constexpr uint32_t kNvKeplerMaxTsgChannels = 63;         // TSG_LENGTH is bits 31:26

// 10.4 commit steps 2-4 for an already written list. BadArgument for a runlist past 15, an address that is not 4 KiB aligned or past
// 2^40, a count past 16 bits, or an aperture that is not VRAM or non-coherent system memory; Timeout after 10 s; DeviceLost for all ones.
[[nodiscard]] NvKeplerStatus nvk_runlist_submit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t runlist, uint64_t address,
                                                nv_memfifo::NvMemFifoAperture aperture, uint32_t count);
// 10.4 commit steps 2-3 without the wait (recovery submits, clears the fault and unblocks before it waits, 15.7 step 4), and the wait.
[[nodiscard]] NvKeplerStatus nvk_runlist_write(driver::IRegisterSpace& bar0, uint32_t runlist, uint64_t address,
                                               nv_memfifo::NvMemFifoAperture aperture, uint32_t count);
[[nodiscard]] NvKeplerStatus nvk_runlist_wait(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t runlist);
// 10.5: preempt channel `id` (tsg: TSG `id`, GK110+), 10 s.
[[nodiscard]] NvKeplerStatus nvk_preempt(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, uint32_t id, bool tsg);
// 10.5: block (or allow again) runlist `runlist` from being scheduled; clear a faulted runlist.
[[nodiscard]] NvKeplerStatus nvk_runlist_block(driver::IRegisterSpace& bar0, uint32_t runlist, bool blocked);
[[nodiscard]] NvKeplerStatus nvk_runlist_clear_fault(driver::IRegisterSpace& bar0, uint32_t runlist);

// 10.4: the TSG header word 0 for `channels` following entries; empty when a field does not fit.
[[nodiscard]] Optional<uint32_t> nvk_tsg_header(uint32_t tsg, uint32_t channels, nv_memfifo::NvMemFifoTimeslice timeslice);

class NvKeplerChannel;

inline constexpr uint32_t kNvKeplerEngineFaultTrigger = 0x002a30;   // + engine id * 4 (5.4)
inline constexpr uint32_t kNvKeplerFaultTriggerBit = 0x00000100;
inline constexpr uint32_t kNvKeplerPbdmaRunlists = 0x002390;        // + pbdma * 4
inline constexpr uint32_t kNvKeplerPbdmaStatus = 0x003080;          // + pbdma * 4, idle when bits 15:13 are 0
inline constexpr uint32_t kNvKeplerPbdmaBusy = 0x0000e000;
inline constexpr uint32_t kNvKeplerChannelDisable = 0x00000800;     // 0x800004 + id * 8 bit 11

// What one recovery of 15.7 did.
struct NvKeplerRecovery {
  uint32_t runlist = 0;
  uint32_t owner = 0;                  // the channel, or its TSG
  bool tsg = false;
  uint32_t channels = 0;               // channels taken off the runlist (the channel, or every member of its TSG)
  uint32_t reset_engines = 0;          // 1 << NvKeplerEngineKind of each engine reset through PMC_ENABLE (step 3)
  bool preempt_timeout = false;        // step 1: the preempt did not finish in 10 s (the engine reset of step 3 ends it)
  bool pbdma_timeout = false;          // step 2: a PBDMA of the runlist stayed busy for 2 s
};

// What the context-switch-timeout recovery of 15.7 found and did.
struct NvKeplerCtxswRecovery {
  uint32_t triggered = 0;              // 1 << NvKeplerEngineKind of each engine whose MMU fault was triggered
  uint32_t runlists = 0;               // the runlists blocked and allowed again
};

// What a suspend of the FIFO (15.8, nvgpu's channel side) did.
struct NvKeplerFifoSuspend {
  uint32_t channels = 0;         // live channels disabled, preempted, taken off their runlists and unbound (rebound at resume)
  uint32_t preempts = 0;         // preempts issued (one per channel without a TSG, one per TSG)
  uint32_t runlists = 0;         // bit r: runlist r was submitted without them
  uint32_t faulted = 0;          // channels already recovered (15.7): unbound, not rebound at resume
};

struct NvKeplerFifoConfig {
  uint32_t runlist_entries = 0;   // capacity of each runlist buffer; 0: chip.channels x 2 (every channel in its own TSG)
};

class NvKeplerFifoManager {
 public:
  NvKeplerFifoManager(allocators::IAllocator& allocator, NvKeplerInstmem& instmem);
  ~NvKeplerFifoManager() { stop(); }
  NvKeplerFifoManager(const NvKeplerFifoManager&) = delete;
  NvKeplerFifoManager& operator=(const NvKeplerFifoManager&) = delete;

  // 7.8 steps 1-6. BadState before instance memory is ready; OutOfMemory for the USERD area, BAR1 or the runlist buffers; the statuses of
  // nvk_fifo_init and of the empty commits. On failure everything allocated is given back.
  [[nodiscard]] NvKeplerStatus start(const NvKeplerFifoConfig& config = NvKeplerFifoConfig{});
  // Every channel must have been destroyed. Frees the runlists and the USERD area.
  void stop();
  bool ready() const { return ready_; }

  const NvKeplerFifoState& state() const { return state_; }
  const NvKeplerChip& chip() const { return instmem_.chip(); }
  NvKeplerInstmem& instmem() { return instmem_; }
  uint64_t userd_bar1() const { return userd_bar1_; }
  const NvKeplerObject& userd() const { return userd_; }
  // Whether runlist `runlist` exists (an engine of PTOP uses it).
  bool has_runlist(uint32_t runlist) const { return runlist < kNvKeplerRunlists && runlists_[runlist].used; }
  uint32_t runlist_count(uint32_t runlist) const { return has_runlist(runlist) ? runlists_[runlist].count : 0; }
  // The buffer last submitted for `runlist` (its VRAM address), for tests and fault reports.
  uint64_t runlist_address(uint32_t runlist) const;
  // The runlist of an engine kind (from PTOP); empty when the engine is absent or has none.
  [[nodiscard]] Optional<uint32_t> engine_runlist(NvKeplerEngineKind kind) const;

  // TSGs (GK110 and later, 10.1). Unsupported on GK104/GK106/GK107; OutOfMemory when every id is taken.
  [[nodiscard]] NvKeplerStatus tsg_create(uint32_t runlist, nv_memfifo::NvMemFifoTimeslice timeslice, uint32_t* id);
  // Refused (BadState) while channels are in it.
  [[nodiscard]] NvKeplerStatus tsg_destroy(uint32_t id);
  uint32_t tsg_channels(uint32_t id) const;

  uint32_t channels_in_use() const { return channels_in_use_; }

  // ---- Suspend and resume (15.8) ----
  // nvgpu's steps 2 and 5, which a Kepler driver follows so that work in flight continues after resume: every live channel that recovery
  // did not mark (15.7) is disabled, then preempted (its TSG once), so FECS saves its context into its context buffer; the affected
  // runlists are submitted without them (one update each); then every bound channel is unbound (CHAN_INST = 0). Channels keep their ids,
  // instance blocks, USERD slots and rings. BadState unless running and not suspended; DeviceLost; Timeout when a preempt or a runlist
  // update does not finish: then every channel is enabled and listed again and the FIFO keeps running (the suspend is abandoned).
  [[nodiscard]] NvKeplerStatus suspend(NvKeplerFifoSuspend* out = nullptr);
  // After the instance memory is back: 7.8 steps 1-5 again (nvk_fifo_init with the same USERD address), every channel suspend() took off
  // bound to its instance block and runlist and enabled again, and every runlist submitted with them (7.8 step 6). BadState unless
  // suspended; the statuses of nvk_fifo_init, the binds and the commits (the FIFO then stays suspended).
  [[nodiscard]] NvKeplerStatus resume();
  bool suspended() const { return suspended_; }

  // ---- Recovery (15.7, NvKeplerRecovery.cpp) ----
  // The channel whose instance block is at `instance` (an MMU fault's instance, 14.3); empty when no live channel has it.
  [[nodiscard]] Optional<uint32_t> channel_by_instance(uint64_t instance) const;
  // Whether channel `id` was recovered (it is off its runlist for good: its owner destroys it; submit() refuses it).
  bool faulted(uint32_t id) const { return id < channels_.count() && channels_[id].used && channels_[id].faulted; }
  // Channel error recovery, steps 1-4: block the runlist, disable the channel (every member of its TSG) and preempt it (the TSG);
  // take it off the runlist and wait for the runlist's PBDMAs to go idle; reset each engine of the runlist whose ENGINE_STATUS owner
  // is the channel (TSG) and that is busy, faulted or switching (PMC_ENABLE, 15.6); submit the runlist without it, clear the
  // runlist's fault state, allow the runlist, wait for the update. A preempt or PBDMA timeout does not stop the recovery (it is noted
  // in `out`). `engines` gives the PMC reset bits, `nvidia_firmware` the PGRAPH loading test of table 5.4a. BadArgument for an unused
  // id; BadState for a channel already recovered; the statuses of the commit and DeviceLost. An engine reset leaves that engine
  // uninitialised: the owner initialises every engine of `out->reset_engines` again.
  [[nodiscard]] NvKeplerStatus recover_channel(uint32_t id, bool nvidia_firmware, NvKeplerRecovery* out);
  // Context-switch timeout (SCHED_ERROR 0x0a), steps 1-3: for each engine of PTOP with an engine id and a fault id whose ENGINE_STATUS
  // shows BUSY and CTXSW: block its runlist; mask SCHED_ERROR (0x002140 bit 8), acknowledge it (0x002100 = 0x100) and trigger an MMU
  // fault on the engine (0x002a30 + id * 4 = 0x100 | fault id); then allow the runlists again. Step 4 is
  // fault_triggered() when the MMU fault arrives.
  [[nodiscard]] NvKeplerStatus recover_ctxsw_timeout(NvKeplerCtxswRecovery* out);
  // Step 4's first half for an MMU fault of fault unit `fault_unit`: if an engine with that fault id has its trigger bit set, the bit
  // is cleared and SCHED_ERROR enabled again (0x002140 bit 8). True when the fault was one recovery raised.
  bool fault_triggered(uint32_t fault_unit);
  // The channel to recover for an MMU fault of fault unit `fault_unit` that recovery raised (step 4): the ENGINE_STATUS owner of the
  // engine with that fault id (a TSG owner gives its first live member). Empty when no engine has the id or its owner is no live
  // channel.
  [[nodiscard]] Optional<uint32_t> owner_of_fault_unit(uint32_t fault_unit, bool nvidia_firmware) const;

 private:
  friend class NvKeplerChannel;
  struct Runlist {
    NvKeplerObject buffer[2];
    uint32_t current = 1;   // index of the submitted buffer
    uint32_t count = 0;
    bool used = false;
  };
  struct ChannelSlot {
    uint32_t tsg = kNvKeplerNoTsg;
    uint8_t runlist = 0;
    bool used = false;
    bool listed = false;   // on its runlist
    bool faulted = false;  // recovered (15.7): never listed again
    bool parked = false;   // listed when suspend() took it off (15.8)
    uint64_t instance = 0; // its bound instance block
  };
  struct TsgSlot {
    nv_memfifo::NvMemFifoTimeslice timeslice;
    uint16_t members = 0;
    uint8_t runlist = 0;
    bool used = false;
  };

  [[nodiscard]] Optional<uint32_t> take_channel_id();
  void give_channel_id(uint32_t id);
  // Rebuilds runlist `runlist` from the slots (TSGs in id order, each followed by its listed channels; then the listed channels without a
  // TSG) and submits it.
  [[nodiscard]] NvKeplerStatus commit(uint32_t runlist, bool wait = true);
  void free_runlists();
  // suspend()'s undo: every channel it disabled enabled again, every parked channel listed again, the runlists of `runlists` submitted.
  void unpark(uint32_t runlists);
  [[nodiscard]] NvKeplerStatus set_enabled(uint32_t id, bool enabled);

  NvKeplerInstmem& instmem_;
  NvKeplerFifoState state_;
  NvKeplerObject userd_;
  uint64_t userd_bar1_ = 0;
  bool userd_mapped_ = false;
  uint32_t runlist_entries_ = 0;
  Runlist runlists_[kNvKeplerRunlists];
  List<ChannelSlot> channels_;
  List<TsgSlot> tsgs_;
  struct TsgCursor {
    uint32_t count = 0;   // listed channels of the TSG on the runlist being built
    uint32_t next = 0;    // the index of its next entry
  };
  List<TsgCursor> cursors_;   // GK110+: scratch for commit(), one per TSG id, reserved at start()
  uint32_t channels_in_use_ = 0;
  bool ready_ = false;
  bool suspended_ = false;
};

// The engines whose context pointer a channel can carry on Kepler (10.3): copy engines have none, SEC and VIC are absent.
enum class NvKeplerContextEngine : uint8_t { Gr, Mspdec, Msppp, Msvld, Msenc };

struct NvKeplerChannelConfig {
  uint32_t runlist = 0;              // the engine's runlist (NvKeplerFifoManager::engine_runlist)
  uint32_t tsg = kNvKeplerNoTsg;     // GK110+: the TSG to join (it must be on the same runlist)
  uint32_t gpfifo_entries = 512;     // a power of two, 2 to 2^31 / 8... limited here to 32768 (256 KiB)
  uint32_t push_bytes = 0x10000;     // the kernel push buffer, a multiple of 4 KiB
  bool privileged = true;            // RAMFC 0xe4 HCE_PRIV_MODE (a kernel channel)
};

class NvKeplerChannel {
 public:
  NvKeplerChannel(NvKeplerFifoManager& fifo, NvKeplerVm& vm) : fifo_(fifo), vm_(vm) {}
  ~NvKeplerChannel() { (void)destroy(); }
  NvKeplerChannel(const NvKeplerChannel&) = delete;
  NvKeplerChannel& operator=(const NvKeplerChannel&) = delete;

  // 10.1 creation steps 1-6. BadState when the FIFO or the VM is not ready or the channel exists; BadArgument for a runlist no engine uses,
  // a TSG on another runlist or unknown, a TSG on GK104-GK107, a full TSG, or a malformed size; OutOfMemory for ids, instance memory or VA.
  // On failure nothing stays allocated or bound.
  [[nodiscard]] NvKeplerStatus create(const NvKeplerChannelConfig& config);
  // 10.1 destruction. Timeout when the preempt does not finish: the channel stays disabled and bound, and keeps its memory (the
  // hardware may still use it), for recovery (15.7) to reset the engine; a later destroy() tries again.
  [[nodiscard]] NvKeplerStatus destroy();
  bool live() const { return live_; }

  uint32_t id() const { return id_; }
  uint32_t runlist() const { return config_.runlist; }
  uint32_t tsg() const { return config_.tsg; }
  const NvKeplerObject& instance() const { return instance_; }
  uint64_t gpfifo_va() const { return gpfifo_map_.va; }
  uint64_t push_va() const { return push_map_.va; }
  uint64_t userd_address() const;    // VRAM address of the USERD slot
  NvKeplerViewRegisters& userd() { return userd_; }

  // 10.3: the context at `va` (4 KiB aligned, mapped in this channel's VM) of `engine`; 0 to remove it.
  [[nodiscard]] NvKeplerStatus bind_context(NvKeplerContextEngine engine, uint64_t va);

  // A push segment of `words` at the push buffer's next free place, a GPFIFO entry for it (PRIV for a privileged channel), the BAR write
  // flush and GP_PUT. Waits (2 s each) for GPFIFO room and, when the push buffer is full, for the host to finish what it holds.
  // BadArgument for an empty or oversized segment.
  [[nodiscard]] NvKeplerStatus submit(ArrayView<const uint32_t> words);
  // Whether the host has fetched every submitted entry (USERD GP_GET == GP_PUT).
  [[nodiscard]] bool idle();
  const nv_memfifo::NvMemFifoChip& memfifo() const { return fifo_.instmem().memfifo(); }

 private:
  [[nodiscard]] NvKeplerStatus build();
  void release_memory();
  [[nodiscard]] NvKeplerStatus wait_drained();

  NvKeplerFifoManager& fifo_;
  NvKeplerVm& vm_;
  NvKeplerChannelConfig config_;
  uint32_t id_ = 0;
  bool have_id_ = false;
  bool bound_ = false;
  bool listed_ = false;
  bool live_ = false;
  NvKeplerObject instance_;
  NvKeplerObject gpfifo_;
  NvKeplerObject push_;
  NvKeplerMapping gpfifo_map_;
  NvKeplerMapping push_map_;
  NvKeplerViewRegisters userd_;
  Optional<nv_memfifo::NvMemFifoGpfifoRing> ring_;
  uint64_t push_put_ = 0;   // bytes of the push buffer in use since it last drained
};

}  // namespace hardware::nv_kepler
