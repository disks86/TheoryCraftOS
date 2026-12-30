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

// The kernel's command submission on Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 17 items 1-6 and 8, built on 10,
// 11.2, 11.5, 14.3, 14.4 and 15): channels in channel groups on the GR and copy-engine runlists, the objects of 1.3 bound on Mesa's
// subchannels (10.7 of NVE0Kepler.md: 0 3D, 1 compute, 2 inline-to-memory, 3 2D on a graphics channel; 4 copy on a copy channel), one
// address space all of them share with the client's memory mapped into it, a fence per submission (SEMAPHOREA-D 16-byte release with
// wait-for-idle, then NON_STALL_INTERRUPT: MemoryAndFifo.md 10.8 "GF100-GP10x"), the faults and engine errors of a channel reported with
// the channel and its fences failed, the channel recovery of 14.3, and the ZBC entries user space adds (11.5).
//
// Ownership and life time. The object belongs to the driver instance, not to the device: everything a channel needs lives in system
// memory the object owns (the instance block, the GPFIFO ring and push buffer, the GR context image and patch list, the shared
// fence-semaphore page, the address space's tables, the GR global buffers of 11.2 that every context's patch list points at), so a
// channel survives a suspend. attach() is called by each start of the device (the first start and every resume), detach() by its stop:
//
//   attach  the runlists get their buffers in the USERD block (VRAM after the channels' USERD array, seen through BAR1), every channel
//           that existed is prepared again (RAMFC, USERD cleared), bound, put on its runlist and enabled, and the runlists are submitted
//           ("resubmit the runlists", 15). A channel's ring starts empty again, since USERD did not survive.
//   detach  every channel is disabled, preempted, taken off its runlist and unbound (10.1 "To stop"); work still in flight is lost with
//           the GPU's state, so its fences are signalled failed (Fence.hpp: an abandoned job must be failed).
//
// The ring of a channel: kSubmitGpfifoEntries GPFIFO entries, then a push buffer of kSubmitPushBytes used as a ring of words. A submission
// copies the caller's words (after the validator: NvMemFifoPushReader, no SET_OBJECT, no subchannel 5-7 software methods since no software
// object is bound) and appends the fence words, as one GPFIFO entry, then writes GP_PUT (10.4). Space is taken back when a submission's
// fence has passed. Completion is seen by reading the channel's semaphore slot: from service() on the non-stall interrupt and from
// wait() while it waits (polling every kSubmitPollUs), so it works without an interrupt line.
//
// Errors. The device's PFIFO and PGRAPH handlers call note_fault() / note_pbdma_error() / note_gr_error() from the interrupt pass (no
// allocation, no lock but an atomic bitmap); service() then runs nvmaxwell_fifo_recover for each noted channel (its TSG is the channel
// itself here), marks it dead with the error kept (error()), and fails its fences. A wait() that runs past kSubmitJobTimeoutUs notes the
// channel as hung for the same recovery. A dead channel accepts no submission; close() frees it.
//
// Concurrency. One kernel::Mutex guards the channel table, the scheduler and every register access the object makes; wait() does not
// hold it while it sleeps. The instance calls attach(), detach() and service() under its own lock; the client calls open(), close(),
// submit(), wait(), map() and unmap() from its own thread. Lock order: the instance's lock, then this one. FenceTimeline has its own.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifoIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrContext.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellZbc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint64_t kSubmitFirstVa = uint64_t{1} << 20;          // nothing is mapped below 1 MiB (a null pointer faults)
inline constexpr uint64_t kSubmitSpaceBytes = uint64_t{1} << 38;        // the shared space: [0, 256 GiB), inside every chip's 40 bits
inline constexpr uint32_t kSubmitRunlistBytes = 0x2000;                 // one runlist buffer: 1024 entries
inline constexpr uint64_t kSubmitRunlistArea = uint64_t{kMaxRunlists} * 2 * kSubmitRunlistBytes;   // after the USERD array
inline constexpr uint32_t kSubmitMaxChannels = 64;                      // channels open at once (IDs 1..64)
inline constexpr uint32_t kSubmitGpfifoEntries = 128;                   // a power of two (RAMFC 0x4c LIMIT2)
inline constexpr uint32_t kSubmitMaxInFlight = 32;                      // submissions not yet seen finished, per channel
static_assert(kSubmitMaxInFlight <= driver::FenceTimeline::kRememberedFailures, "every abandoned fence must answer Failed");
inline constexpr uint32_t kSubmitPushBytes = 0x40000;                   // the push ring of a channel
inline constexpr uint32_t kSubmitFenceWords = 7;                        // SEMAPHOREA-D (header + 4) and NON_STALL_INTERRUPT (header + 1)
inline constexpr uint32_t kSubmitMaxWords = kSubmitPushBytes / 8 - kSubmitFenceWords;   // at most half the ring per submission
inline constexpr uint32_t kSubmitSemaphoreSlot = 16;                    // the 16-byte release: payload, 0, PTIMER time
inline constexpr uint64_t kSubmitJobTimeoutUs = 2000000;                // a submission that runs longer is a hang (14.3 recovery)
inline constexpr uint64_t kSubmitPollUs = 1000;                         // wait(): how often the semaphores are read
inline constexpr uint32_t kSubcThreeD = 0, kSubcCompute = 1, kSubcInlineToMemory = 2, kSubcTwoD = 3, kSubcCopy = 4;
inline constexpr uint32_t kSubmitMaxMappings = 1024;

enum class NvMaxwellQueue : uint8_t { Graphics, Copy };

enum class NvMaxwellChannelErrorKind : uint8_t { None, MmuFault, Pbdma, Graphics, Hang, Lost };
const char* nvmaxwell_channel_error_name(NvMaxwellChannelErrorKind kind);

// What broke a channel (17 item 8: "with the channel that caused them").
struct NvMaxwellChannelError {
  NvMaxwellChannelErrorKind kind = NvMaxwellChannelErrorKind::None;
  NvMaxwellMmuFault fault;                    // MmuFault: the decoded fault of 14.3
  uint32_t pbdma = 0, intr0 = 0, intr1 = 0;   // Pbdma: the PBDMA and its INTR_0 / INTR_1 (14.4)
  uint32_t gr_status = 0;                     // Graphics: 0x400100 as read (14.2)
  NvMaxwellStatus recovery = NvMaxwellStatus::Ok;   // what nvmaxwell_fifo_recover returned
  NvMaxwellRecoveryReport report;
};

// What the device lends each attach(). Every pointer must stay valid until detach().
struct NvMaxwellSubmissionAttach {
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  NvMaxwellChip chip;
  const NvMaxwellFifoInfo* fifo = nullptr;
  NvMaxwellBigPage big_page = NvMaxwellBigPage::PerSpace;   // the memory stage's MMU mode (9.1)
  uint32_t big_page_bytes = 0x20000;
  // The USERD block (7.7 step 5): VRAM at `userd_address`, channels x 0x200 bytes of USERD followed by kSubmitRunlistArea bytes for the
  // runlist buffers; `userd` is the CPU's view of all of it (through BAR1).
  ByteView userd;
  uint64_t userd_address = 0;
  // PGRAPH while it runs (null: no graphics channel can be opened): the topology for the global buffers, the golden image to copy.
  const NvMaxwellGrTopology* topology = nullptr;
  ConstByteView golden;
  bool nouveau_firmware = false;      // the context header layout of 11.2 (nouveau's FECS firmware on GM107/GM108)
  // Engine resets for the recovery (14.3); required.
  INvMaxwellRecoveryHooks* hooks = nullptr;
  // The ZBC tables (11.5) of the kept PGRAPH state; null without PGRAPH.
  NvMaxwellZbc* zbc = nullptr;
};

struct NvMaxwellSubmissionCounters {
  uint32_t submissions = 0;
  uint32_t recoveries = 0;
  uint32_t hangs = 0;
  uint32_t faults = 0;            // MMU faults that named one of the channels
  uint32_t foreign_faults = 0;    // MMU faults whose instance block is none of them
  uint32_t refused = 0;           // submissions the validator refused
};

class NvMaxwellSubmission {
 public:
  explicit NvMaxwellSubmission(allocators::IAllocator& allocator);
  ~NvMaxwellSubmission() { release(); }
  NvMaxwellSubmission(const NvMaxwellSubmission&) = delete;
  NvMaxwellSubmission& operator=(const NvMaxwellSubmission&) = delete;

  // See the header comment. The first attach creates the address space (and, with PGRAPH, the global buffers); a later one checks that
  // the chip is the same (BadArgument otherwise: release() first). Every failure leaves the object detached with every channel's
  // hardware state undone (the channels stay, for the next attach). BadArgument for a missing input or a USERD block too small,
  // OutOfMemory, and the status of a scheduler step.
  [[nodiscard]] NvMaxwellStatus attach(const NvMaxwellSubmissionAttach& attach);
  void detach();
  bool attached() const { return attached_; }
  // Every channel closed (their fences failed), every mapping and buffer given back. Detaches first.
  void release();

  // A channel on the engine of `queue` (`copy`: the copy engine instance; Copy queues only on a CE that PTOP lists and the fuses keep).
  // Graphics needs PGRAPH (Unsupported without it). Returns the channel ID. BadArgument (not attached, no such engine), InUse (every
  // channel taken), OutOfMemory, and every step's status (all undone).
  [[nodiscard]] NvMaxwellStatus open(NvMaxwellQueue queue, uint8_t copy, uint32_t* channel);
  // Waits up to kSubmitJobTimeoutUs for the channel's work, takes it off the hardware, fails what is left, frees it.
  [[nodiscard]] NvMaxwellStatus close(uint32_t channel);

  // One submission: `words` (1..kSubmitMaxWords, the GF100 method stream of the classes of 1.3) checked, copied and kicked off, with the
  // fence returned through `fence`. BadArgument for an unknown channel or a stream the validator refuses (refused_at() says where);
  // InUse for a dead channel (error() says why) or when detached; Timeout when the ring stays full for kSubmitJobTimeoutUs.
  [[nodiscard]] NvMaxwellStatus submit(uint32_t channel, ArrayView<const uint32_t> words, uint64_t* fence);
  // Done, Failed (the channel broke or was detached), TimedOut. Reads the semaphores while it waits.
  [[nodiscard]] driver::FenceStatus wait(uint32_t channel, uint64_t fence, uint64_t timeout_us);
  bool finished(uint32_t channel, uint64_t fence);

  // The client's memory in the shared space: `bytes` (4 KiB multiple) of coherent system memory at bus address `bus`, with PTE kind
  // `kind` (9.3: pitch 0 by default; a block-linear kind for surfaces, which NvMaxwellAddressSpace checks against the chip's table and
  // replaces by its uncompressed fallback). BadArgument (an invalid kind too), OutOfMemory (no VA left, a table), and the TLB
  // invalidate's status when attached.
  [[nodiscard]] NvMaxwellStatus map(uint64_t bus, uint64_t bytes, bool read_only, uint64_t* va, uint8_t kind = 0);
  [[nodiscard]] NvMaxwellStatus unmap(uint64_t va);

  // ZBC (11.5, 17 item 5) through the kept manager, both halves written. Unsupported without PGRAPH, BadArgument when detached.
  [[nodiscard]] NvMaxwellStatus add_zbc_color(const NvMaxwellZbcColor& color, uint32_t* index);
  [[nodiscard]] NvMaxwellStatus add_zbc_depth(const NvMaxwellZbcValue& depth, uint32_t* index);
  [[nodiscard]] NvMaxwellStatus add_zbc_stencil(const NvMaxwellZbcValue& stencil, uint32_t* index);

  // From the device's interrupt pass (no lock but atomics, no allocation): the channel is recovered by the next service().
  void note_fault(const NvMaxwellMmuFault& fault);
  void note_pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1);
  void note_gr_error(uint64_t instance, uint32_t status);
  // The thread half: recover the noted channels, then read every semaphore and signal what passed.
  void service();

  // The channel's state: open, dead, and the error that killed it.
  [[nodiscard]] bool dead(uint32_t channel);
  [[nodiscard]] NvMaxwellChannelError error(uint32_t channel);
  // For the tests and the graphics device: the channel's instance block, ring VA, context VA, and the fence slot's VA.
  struct ChannelInfo {
    NvMaxwellQueue queue = NvMaxwellQueue::Graphics;
    uint8_t runlist = 0;
    uint64_t instance_bus = 0;
    uint64_t ring_va = 0;          // GPFIFO entries; the push ring follows at + kSubmitGpfifoEntries * 8
    uint64_t context_va = 0;       // Graphics: the context image (the patch list is the 4 KiB before it)
    uint64_t semaphore_va = 0;
    uint32_t put = 0;              // next GPFIFO entry
  };
  [[nodiscard]] Optional<ChannelInfo> info(uint32_t channel);
  const NvMaxwellAddressSpace& space() const { return space_; }
  uint64_t refused_at() const { return refused_at_; }
  NvMaxwellSubmissionCounters counters() const { return counters_; }
  uint32_t channel_count() const;
  uint64_t semaphore_bus() const { return semaphores_.bus(); }

 private:
  struct Pending {
    uint64_t fence = 0;
    uint32_t push_end = 0;         // the push ring's word index after this submission
    uint64_t submitted_us = 0;
  };
  struct Channel {
    uint32_t id = 0;
    NvMaxwellQueue queue = NvMaxwellQueue::Graphics;
    uint8_t copy = 0;
    uint8_t runlist = 0;
    driver::DmaBuffer instance;     // 4 KiB, coherent system memory
    driver::DmaBuffer ring;         // GPFIFO entries, then the push ring
    uint64_t ring_va = 0;
    driver::DmaBuffer context;      // Graphics: the patch list (4 KiB), then the context image
    uint64_t context_va = 0;
    uint32_t put = 0;               // GPFIFO
    uint32_t push_head = 0;         // next word to write in the push ring
    uint32_t push_tail = 0;         // oldest word still in use
    Pending pending[kSubmitMaxInFlight];
    uint32_t pending_first = 0, pending_count = 0;
    driver::FenceTimeline timeline;
    uint32_t waiters = 0;           // wait() calls sleeping on `timeline` (close() frees the channel only when none is left)
    bool on_hardware = false;
    bool dead = false;
    NvMaxwellChannelError error;
  };

  [[nodiscard]] NvMaxwellStatus create_space();
  [[nodiscard]] NvMaxwellStatus create_globals();
  [[nodiscard]] NvMaxwellStatus map_buffer(driver::DmaBuffer& buffer, uint64_t bytes, bool privileged, uint64_t* va);
  void unmap_buffer(uint64_t va, uint64_t bytes);
  [[nodiscard]] NvMaxwellStatus prepare_context(Channel& c);
  [[nodiscard]] NvMaxwellStatus to_hardware(Channel& c);
  void off_hardware(Channel& c);
  [[nodiscard]] NvMaxwellStatus bind_objects(Channel& c);
  [[nodiscard]] NvMaxwellStatus push(Channel& c, ArrayView<const uint32_t> words, uint64_t fence);
  [[nodiscard]] bool validate(const Channel& c, ArrayView<const uint32_t> words);
  void retire(Channel& c);
  void fail_all(Channel& c);
  void kill(Channel& c, const NvMaxwellChannelError& error);
  void recover(Channel& c, NvMaxwellChannelError error);
  void note(uint32_t id, const NvMaxwellChannelError& error);
  void free_channel(Channel* c);
  const NvMaxwellEngine* engine_for(NvMaxwellQueue queue, uint8_t copy) const;
  Channel* find(uint32_t id);
  Channel* find_instance(uint64_t instance);
  uint32_t semaphore_value(const Channel& c) const;
  uint64_t semaphore_va(const Channel& c) const { return semaphore_va_ + uint64_t{c.id} * kSubmitSemaphoreSlot; }
  ArrayView<uint32_t> push_words(Channel& c);
  bool alive() const;

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  NvMaxwellSubmissionAttach attach_;
  driver::ITimeSource* clock_ = nullptr;   // the last attach's clock: the instance's, kept for waiters past a detach
  NvMaxwellFifoInfo fifo_;
  nv_memfifo::NvMemFifoChip mf_;
  bool attached_ = false;
  bool have_chip_ = false;
  NvMaxwellChip chip_;
  NvMaxwellSystemTables tables_;      // before the space: it gives its tables back into it
  NvMaxwellAddressSpace space_;
  RangeAllocator<kSubmitMaxMappings> vas_;
  driver::DmaBuffer semaphores_;      // kSubmitMaxChannels + 1 slots of 16 bytes
  uint64_t semaphore_va_ = 0;
  // 11.2: the global buffers every graphics context points at, and their VAs.
  driver::DmaBuffer page_pool_, bundle_, attrib_;
  NvMaxwellGrBufferAddresses globals_;
  NvMaxwellGrBufferSizes global_sizes_;
  bool globals_ready_ = false;
  NvMaxwellRegWrites scratch_;        // the patch-list writes of one context (6 KiB: a member, not on the stack)
  Optional<NvMaxwellScheduler> scheduler_;
  Hive<Channel> channels_;
  // Channels noted for recovery: bit (id - 1). `noted_` and `noted_error_` are written by the device's interrupt pass (the thread half,
  // the same thread as service()); `hung_` by wait() from any thread, atomically.
  uint64_t noted_ = 0;
  uint64_t hung_ = 0;
  NvMaxwellChannelError noted_error_[kSubmitMaxChannels];
  // Faults that name an instance block (MMU faults, PGRAPH errors), resolved to a channel by service() under the lock.
  static constexpr uint32_t kNotedFaults = 8;
  struct NotedFault {
    uint64_t instance = 0;
    NvMaxwellChannelError error;
  };
  NotedFault faults_[kNotedFaults];
  uint32_t fault_count_ = 0;
  uint64_t refused_at_ = 0;
  NvMaxwellSubmissionCounters counters_;
};

}  // namespace hardware::nv_maxwell
