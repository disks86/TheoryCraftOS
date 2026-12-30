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

// Command submission without GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 10.1 to 10.10 and the quirks of 16 that belong here), for
// the chips nouveau drives itself (TU10x, TU11x, GA102 to GA107). MemoryAndFifo owns the encoders of every NVIDIA generation (RAMFC,
// runlist entries, GPFIFO entries, the push writer, the channel bind/enable/preempt registers, the recovery steps); this file puts them
// together in this family's order:
//
//   - NvTuringFifo: the FIFO set-up of the non-GSP path (Turing: PBDMAs, the doorbell enable of 16 at 0xb65000, PBDMA interrupts, the
//     device information table and the PBDMA-to-runlist map, the channel count of CFG1; GA10x: every runlist block named by the device
//     information table, with its own doorbell enable at +0x300) and the runlists it found, with their engines and PBDMAs;
//   - nv_turing_doorbell_token: the work submit token of 10.7;
//   - nv_turing_subchannel_route and nv_turing_bind_subchannels: the subchannel rules of 10.5 and the SET_OBJECTs of 10.8 step 6;
//   - NvTuringRunlist: one runlist's members (TSGs and their channels) and its double buffer (10.6);
//   - NvTuringChannel: bring-up and teardown (10.8), submission with the GPPut ordering of 16 (10.3, 10.4), slot reclaim from GPGet,
//     and the kernel's fence (10.10) on a slot the CPU reads back;
//   - nv_turing_recover: the teardown sequence of 10.9 for the channels of one runlist, with the engine reset through PMC.
//
// Nothing here allocates: the instance block, USERD, GPFIFO ring, runlist buffers and fence slot are the caller's (the CPU view and the
// GPU address of each). Not synchronized: the GPU's channel lock serializes every call on a FIFO, its runlists and their channels.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

enum class NvTuringFifoStatus : uint8_t {
  Ok,
  Unsupported,   // GSP-RM owns the FIFO on this chip, or the step does not exist on it
  BadArgument,   // an id, address, size or memory view outside its range
  Timeout,       // a runlist update, preempt or PBDMA wait did not finish within 2 s (10.6, 10.8, 10.9)
  Dead,          // BAR0 answered all-ones
  NoRoom,        // the GPFIFO ring, the push buffer or the runlist is full
  Killed,        // the channel was torn down by recovery (10.9): nouveau answers ENODEV from then on
  Failed,        // another MemoryAndFifo refusal
};
[[nodiscard]] const char* nv_turing_fifo_status_name(NvTuringFifoStatus status);

// ---- 10.7: doorbell tokens ----

// The token written to USERMODE_DOORBELL (0xbb0090): Turing (runlist ID << 16) | channel; Ampere, Ada and Hopper (doorbell ID << 16) |
// channel, the doorbell ID being DOORBELL_CONFIG [31:16] of the runlist block; GB20x 0x40000000 | (runlist ID << 16) | channel. Empty
// for GB10x (the document gives no form: GSP-RM returns the token, 10.7), a channel above 0xfff, an ID above 0xffff, or on GB20x an ID
// that would reach bit 30 (above 0x3fff).
[[nodiscard]] Optional<uint32_t> nv_turing_doorbell_token(const NvTuringChip& chip, uint32_t runlist_or_doorbell_id, uint32_t channel);

inline constexpr uint32_t kNvTuringUsermodeBase = 0xbb0000;      // 4.2: priv base 0xb80000 + 0x30000
inline constexpr uint32_t kNvTuringUsermodeBytes = 0x10000;
inline constexpr uint32_t kNvTuringUsermodeDoorbell = 0x090;     // + kNvTuringUsermodeBase
inline constexpr uint32_t kNvTuringVirtualChannelCfg0 = 0xb65000;   // Turing NV_CTRL_VIRTUAL_CHANNEL_CFG(0)
inline constexpr uint32_t kNvTuringPfifoCfg1 = 0x002008;         // NUM_CHANNELS
inline constexpr uint32_t kNvTuringRunlistVirtualChannelCfg0 = 0x300;   // GA100+: + runlist block

// ---- 10.5: subchannels ----

enum class NvTuringRoute : uint8_t {
  Host,       // a host method (below 0x100): the PBDMA handles it on any subchannel
  FrontEnd,   // graphics runlist, subchannels 0 to 3: the front end (3D, compute, inline-to-memory, 2D)
  GrCopy,     // graphics runlist, subchannel 4: the graphics copy engines (GRCOPY0/1)
  Engine,     // any other runlist, subchannels 0 to 4: the runlist's engine
  Software,   // subchannels 5 to 7: the PBDMA DEVICE interrupt, for the driver to emulate
};
// Where a method goes (10.5). `subchannel` must be below 8 and `method` a byte offset below 0x4000 (12-bit word address).
[[nodiscard]] Optional<NvTuringRoute> nv_turing_subchannel_route(bool graphics_runlist, uint32_t subchannel, uint32_t method);

enum class NvTuringChannelKind : uint8_t {
  Graphics,   // on the graphics runlist: 3D on subchannel 0 (chips with graphics), compute on 1; copy on 4 needs no SET_OBJECT
  Copy,       // on a copy runlist: no SET_OBJECT (the runlist fixes the engine)
  Video,      // on an NVDEC runlist: the decoder class on subchannel 4
};
inline constexpr uint32_t kNvTuringSubchannel3d = 0, kNvTuringSubchannelCompute = 1, kNvTuringSubchannelCopy = 4,
                          kNvTuringSubchannelVideo = 4;
// 10.8 step 6 as NVK does it: SET_OBJECT 3D (subchannel 0, where the chip has graphics) and compute (1) on a graphics channel, the NVDEC
// class (4) on a video channel, nothing on a copy channel. All or nothing; false when the chip lacks a needed class or the writer is
// full.
[[nodiscard]] bool nv_turing_bind_subchannels(const NvTuringChip& chip, nv_memfifo::NvMemFifoPushWriter& push, NvTuringChannelKind kind);

// ---- The FIFO of the non-GSP path ----

inline constexpr uint32_t kNvTuringMaxRunlists = 16;
inline constexpr uint32_t kNvTuringMaxRunlistEngines = 4;

struct NvTuringRunlistInfo {
  uint32_t id = 0;              // Turing: the device information runlist ID (0 to 10); GA10x: the order the blocks were found in
  uint32_t block = 0;           // GA10x: BAR0 address of the runlist block; 0 on Turing
  uint16_t doorbell_id = 0;     // the runlist part of the doorbell token: Turing the runlist ID, GA10x DOORBELL_CONFIG [31:16]
  uint32_t pbdma_mask = 0;      // the PBDMAs serving it
  uint32_t channels = 0;        // channel IDs: Turing CFG1 (shared by every runlist), GA10x 1 << CHANNEL_CONFIG [3:0]
  uint32_t channel_ram = 0;     // GA10x: BAR0 address of the channel RAM
  uint32_t vector[2] = {};      // GA10x: INTR_VECTORID(0/1)
  nv_memfifo::NvMemFifoRunlistBlock::Pbdma pbdma[2] = {};   // GA10x: PBDMA_CONFIG(0/1), for the runlist interrupt (14.3)
  uint8_t engine_count = 0;
  uint32_t engines[kNvTuringMaxRunlistEngines] = {};   // engine status index: Turing the PFIFO engine ID, GA10x the index in the block
  uint32_t engine_resets[kNvTuringMaxRunlistEngines] = {};   // their reset IDs (nv_turing_reset_engine)
  NvTuringEngineId engine_ids[kNvTuringMaxRunlistEngines] = {};
  bool graphics = false;        // serves GR: subchannels 0-3 go to the front end, 4 to GRCOPY (10.5)
};

class NvTuringFifo {
 public:
  // The FIFO set-up of the non-GSP path. Unsupported on GSP-only chips; Dead for an all-ones PBDMA count, device information table or
  // CFG1; BadArgument when the device information table names more runlists or more engines per runlist than this unit keeps.
  [[nodiscard]] NvTuringFifoStatus init(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

  bool ready() const { return ready_; }
  const NvTuringChip& chip() const { return chip_; }
  const nv_memfifo::NvMemFifoChip& memfifo_chip() const { return mchip_; }
  ArrayView<const NvTuringRunlistInfo> runlists() const { return ArrayView<const NvTuringRunlistInfo>(runlists_, count_); }
  // The runlist serving engine `kind` instance `instance`, or null.
  const NvTuringRunlistInfo* runlist_of(NvTuringEngineKind kind, uint8_t instance) const;
  uint32_t pbdma_mask() const { return pbdma_mask_; }

 private:
  [[nodiscard]] NvTuringFifoStatus add_engine(const nv_memfifo::NvMemFifoEngine& engine, NvTuringRunlistInfo* runlist);
  NvTuringRunlistInfo* find_or_add(uint32_t id, uint32_t block);

  NvTuringChip chip_{};
  nv_memfifo::NvMemFifoChip mchip_{};
  NvTuringRunlistInfo runlists_[kNvTuringMaxRunlists];
  uint32_t count_ = 0;
  uint32_t pbdma_mask_ = 0;
  bool ready_ = false;
};

// ---- 10.6: one runlist ----

struct NvTuringRunlistMember {
  uint32_t channel = 0;
  uint32_t tsg = 0;
  uint64_t instance = 0;   // 4 KiB aligned VRAM
  uint64_t userd = 0;      // 512-byte aligned VRAM
  uint8_t runqueue = 0;
  bool used = false;
};

class NvTuringRunlist {
 public:
  // `first` and `second` are two VRAM buffers (4 KiB aligned) of the same size, `members` the storage for the channels it may hold and
  // `scratch` room for the entries (one per channel plus one per TSG: twice the members is always enough). BadArgument for a runlist that
  // is not the FIFO's, buffers of different size or misaligned, or scratch smaller than twice the members. With `sync` the buffer views are
  // shadows of VRAM (NvTuringInstmem): each new list is written out through it before it is submitted.
  [[nodiscard]] NvTuringFifoStatus init(const NvTuringFifo& fifo, const NvTuringRunlistInfo& runlist, nv_memfifo::NvMemFifoRunlist::Buffer first,
                                        nv_memfifo::NvMemFifoRunlist::Buffer second, ArrayView<NvTuringRunlistMember> members,
                                        ArrayView<nv_memfifo::NvMemFifoRunlistItem> scratch, INvTuringVramSync* sync = nullptr);

  // Membership only; commit() makes it visible to the scheduler. add: BadArgument for a channel already on it, a TSG ID above 0xfff or a
  // TSG that would hold more than 128 channels; NoRoom when the members are full.
  [[nodiscard]] NvTuringFifoStatus add(const NvTuringRunlistMember& member);
  // False when the channel is not on it.
  [[nodiscard]] bool remove(uint32_t channel);
  bool contains(uint32_t channel) const;
  uint32_t size() const;

  // 10.6: lays out every TSG followed by its channels (in the order the TSGs were first added) into the idle buffer, reads it back
  // through the BAR (or writes it out through the sync), submits it and waits for the update (2 s); the submitted buffer flips also on a
  // timeout (the hardware may be reading it). Dead when the sync could not write the list (nothing submitted). The member list itself is
  // kept whatever the result.
  [[nodiscard]] NvTuringFifoStatus commit(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

  const NvTuringRunlistInfo& info() const { return info_; }
  const NvTuringChip& chip() const { return chip_; }
  const nv_memfifo::NvMemFifoChip& memfifo_chip() const { return mchip_; }
  bool ready() const { return ready_; }
  uint32_t entries() const { return count_; }            // entries of the submitted list
  uint32_t current_buffer() const { return current_; }   // 0 or 1; 1 before the first commit

 private:
  NvTuringChip chip_{};
  nv_memfifo::NvMemFifoChip mchip_{};
  NvTuringRunlistInfo info_{};
  nv_memfifo::NvMemFifoRunlist::Buffer buffers_[2];
  ArrayView<NvTuringRunlistMember> members_;
  ArrayView<nv_memfifo::NvMemFifoRunlistItem> scratch_;
  INvTuringVramSync* sync_ = nullptr;
  uint32_t current_ = 1;
  uint32_t count_ = 0;
  bool ready_ = false;
};

// ---- 10.8: channels ----

struct NvTuringChannelConfig {
  uint32_t id = 0;                   // channel ID, below the runlist's channel count
  uint32_t tsg = 0;                  // TSG ID (0 to 0xfff); nouveau gives each kernel channel its own
  NvTuringChannelKind kind = NvTuringChannelKind::Graphics;
  bool privileged = false;           // kernel channel: HCE_PRIV_MODE and AUTH_LEVEL (10.2)
  uint32_t subdevice_mask = 0xfff;   // RAMFC 0x094 ID: 0xfff the kernel's channels, bit 0 user channels (10.2)
  uint8_t runqueue = 0;              // the runlist's PBDMA (0 or 1; 1 on the graphics runlist is compute only)
  uint32_t nonstall_vector = 0;      // GA10x INTR_NOTIFY: the engine's non-stall vector (GR 0x400160, CE 0x104424 + 0x80i)
  ByteView instance;                 // CPU view of the 4 KiB instance block
  uint64_t instance_address = 0;     // its VRAM address, 4 KiB aligned
  driver::IRegisterSpace* userd = nullptr;   // CPU access to the 512-byte USERD (a BAR mapping)
  uint64_t userd_address = 0;        // its VRAM address, 512-byte aligned
  ArrayView<uint32_t> gpfifo;        // CPU view of the ring (2 words per entry)
  uint64_t gpfifo_va = 0;            // its address in the channel's space (8-byte aligned, below 2^40)
  uint32_t gpfifo_entries = 0;       // a power of two, at least 2
  const nv_memfifo::NvMemFifoAddressSpace* space = nullptr;   // the channel's address space (initialised by nv_turing_space_init)
  driver::IRegisterSpace* fence = nullptr;   // CPU access to the fence slot buffer
  uint64_t fence_offset = 0;         // the channel's slot in it
  uint64_t fence_va = 0;             // the slot's address in the channel's space (4-byte aligned)
  // The copy engine's method buffer (9.2 0x220, its BAR2 address, 4 KiB aligned; 0: none). With it RAMFC TARGET gets CE_CTX_VALID
  // (10.2 0x0ac bit 17), without which a copy method raises CTXNOTVALID (14.2). Copy channels need one; on a graphics channel it serves
  // the GRCOPY engine of subchannel 4.
  uint64_t ce_method_buffer = 0;
  // When `instance` is a shadow of VRAM (NvTuringInstmem): the block is written out after it is filled and before the channel is bound.
  INvTuringVramSync* sync = nullptr;
};

class NvTuringChannel {
 public:
  // 10.8 steps 1 to 5: USERD cleared (10.3), RAMFC and the page directory pointer written (10.2, 9.2; unused subcontexts INVALID, 16),
  // the channel bound, added to `runlist` with its TSG and the runlist committed, enabled, and the doorbell rung once. Any failure undoes
  // what was done. BadArgument for a config that does not fit (sizes, alignment, IDs, a runlist of another FIFO, a channel already on it).
  [[nodiscard]] NvTuringFifoStatus create(NvTuringFifo& fifo, NvTuringRunlist& runlist, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                          const NvTuringChannelConfig& config);
  // Teardown of 10.8: disable, preempt the TSG (2 s), remove from the runlist and commit, unbind. Every step runs even when an earlier one
  // timed out; the first failure is returned. A killed channel skips what recovery already did.
  [[nodiscard]] NvTuringFifoStatus destroy(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

  // 10.4 and 16: one GPFIFO entry for the push buffer segment at `va` (`words` long; user push buffers go in as subroutines, the
  // kernel's as main), then GPPut, the write barrier, the USERD read-back and the doorbell. NoRoom when the ring stays full for 2 s
  // (reclaiming from GPGet first), BadArgument for a segment the entry cannot carry, Killed after recovery.
  [[nodiscard]] NvTuringFifoStatus submit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint64_t va, uint32_t words, bool subroutine,
                                          bool no_prefetch);
  // The same for a list of entries given as they are (user pushes with their SET_PB_SEGMENT_EXTENDED_BASE control entries, then the
  // kernel's fence entry: the EXEC of 17): every entry is encoded first, so an entry the class cannot carry (BadArgument) writes nothing;
  // then the room for all of them is reserved (NoRoom after 2 s, or for more entries than the ring holds), they are written and GPPut is
  // moved once, with the doorbell.
  [[nodiscard]] NvTuringFifoStatus submit_entries(driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                  ArrayView<const nv_memfifo::NvMemFifoGpEntry> entries);
  // The ring's size in entries (0 before create()).
  uint32_t gpfifo_entries() const { return live_ ? config_.gpfifo_entries : 0; }
  // 10.10: appends the kernel's fence for the next sequence number to `push` (host methods on subchannel 0) and returns that number. The
  // number is taken only when the whole fence fits. Killed after recovery.
  [[nodiscard]] NvTuringFifoStatus emit_fence(nv_memfifo::NvMemFifoPushWriter& push, uint32_t* sequence);
  // The last sequence the GPU wrote; empty when the device reads as gone.
  [[nodiscard]] Optional<uint32_t> fence_value() const;
  // Polls until `sequence` has passed (wrap-around compare). Timeout, Dead, or Killed when recovery killed the channel meanwhile.
  [[nodiscard]] NvTuringFifoStatus wait_fence(driver::ITimeSource& time, uint32_t sequence, uint64_t timeout_us) const;
  // 10.10: GPFIFO slots the GPU has consumed are free again; reads GPGet. Returns the free entries.
  uint32_t reclaim();

  // Recovery (10.9) marks the channel killed; it is off the runlist and disabled then.
  void mark_killed() { killed_ = true; }
  bool killed() const { return killed_; }
  bool live() const { return live_; }
  uint32_t id() const { return config_.id; }
  uint32_t tsg() const { return config_.tsg; }
  uint64_t instance_address() const { return config_.instance_address; }
  Optional<uint32_t> token() const { return token_; }
  uint32_t last_sequence() const { return sequence_; }
  nv_memfifo::NvMemFifoChannelRef ref() const;
  NvTuringRunlist* runlist() const { return runlist_; }

 private:
  [[nodiscard]] NvTuringFifoStatus check(const NvTuringFifo& fifo, const NvTuringRunlist& runlist, const NvTuringChannelConfig& config) const;
  void ring_doorbell(driver::IRegisterSpace& bar0);

  NvTuringChip chip_{};
  nv_memfifo::NvMemFifoChip mchip_{};
  NvTuringChannelConfig config_{};
  NvTuringRunlist* runlist_ = nullptr;
  driver::IRegisterSpace* bar0_ = nullptr;   // the presence check of fence reads (an all-ones slot)
  Optional<nv_memfifo::NvMemFifoGpfifoRing> ring_;
  Optional<uint32_t> token_;
  uint32_t sequence_ = 0;
  bool live_ = false;
  bool killed_ = false;
};

// ---- 10.9: recovery ----

struct NvTuringRecoveryReport {
  nv_memfifo::NvMemFifoRecoveryReport steps;
  uint32_t channels_killed = 0;
};
// The channel teardown sequence of 10.9 for `channels` (all on `runlist`): block the runlist, preempt it, disable the channels, wait for
// the PBDMAs, reset every engine of the runlist that holds one of their TSGs (PMC, nv_turing_reset_engine), commit the runlist without
// them, clear the fault state, unblock. The channels are marked killed. The re-initialisation of a reset engine (GR's 7.3 sequence) is
// the caller's. BadArgument for a channel that is not live on `runlist`.
[[nodiscard]] NvTuringFifoStatus nv_turing_recover(NvTuringRunlist& runlist, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                   ArrayView<NvTuringChannel* const> channels, NvTuringRecoveryReport* report);

}  // namespace hardware::nv_turing
