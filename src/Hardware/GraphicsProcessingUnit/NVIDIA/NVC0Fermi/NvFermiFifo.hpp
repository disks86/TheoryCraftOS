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

// PFIFO and channels of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md section 10, interrupts 14.3 and 14.5, registers 5.3):
//
//   F1  PFIFO initialisation (10.2) through NvMemFifo's GF100 init, with the USERD array in VRAM mapped through BAR1.
//   F2  Channels: the 4 KiB instance block with the RAMFC of 10.3 and the page directory, the USERD slot of 10.4, the channel's own
//       address space, the engine context pointers.
//   F3  The GPFIFO ring (10.5) and push buffers (10.6): user entries and the kernel's own push buffer.
//   F4  The double-buffered runlist, bind / enable / disable / unbind, preempt, scheduler block and unblock (10.8).
//   F5  The software object (10.9): the vblank semaphore and the MP trap methods.
//   F6  Fences through host semaphores (10.10): one 16-byte slot per channel, the release with NON_STALL_INTERRUPT, the acquire for
//       cross-channel waits, a FenceTimeline per channel.
//   F7  Error recovery (10.11): channel kill, engine reset, the context-switch timeout through forced MMU faults.
//   D4, D5, D7  The PFIFO interrupt of 14.3 with the PBDMA handling of 10.7 and the MMU faults of 14.5.
//
// Threads and locks: NvFermiFifo is not synchronized. The device serialises every call, and runs interrupt() and recover() from its
// deferred work (the thread half of the interrupt), never from the fast routine: the handlers poll and flush (BAR rebinds, the vblank
// release), which may sleep. The fast routine only masks PMC (NvFermiPmcInterrupt).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiSubchannels.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_fermi {

// ---- Engines (10.1) ----

// Runlist engine IDs: the bit positions of 0x002630 and the index of the status registers 0x002640 + 4e.
enum class NvFermiEngine : uint8_t { Graph = 0, Mspdec = 1, Msppp = 2, Msvld = 3, Ce0 = 4, Ce1 = 5 };
inline constexpr uint32_t kNvfFifoEngines = 6;
inline constexpr uint32_t kNvfSoftwareEngine = 15;

struct NvFermiFifoEngineInfo {
  const char* name;
  uint8_t fault_id;      // the MMU fault engine (unit) ID of 14.5
  uint8_t pbdma;         // the PBDMA that serves it (10.2 step 3)
  NvFermiUnit unit;      // its PMC enable bit (15.1)
  nv_memfifo::NvMemFifoContextEngine context;   // its context pointer in the instance block (10.3)
  uint8_t context_instance;
};
const NvFermiFifoEngineInfo& nvf_fifo_engine(NvFermiEngine engine);
// The runlist engine whose MMU fault ID is `fault_id`; empty for a unit that is not an engine (BAR1, PEEPHOLE, PFIFO, PMU, ...).
[[nodiscard]] Optional<NvFermiEngine> nvf_fifo_engine_of_fault(uint32_t fault_id);
// Whether the chip has the engine (CE1 only where 1.4 lists a second copy engine).
bool nvf_fifo_engine_present(const NvFermiChip& chip, NvFermiEngine engine);

// ---- MMU fault names (14.5) ----

inline constexpr uint32_t kNvfFaultPeephole = 0x03, kNvfFaultBar1 = 0x04, kNvfFaultBar3 = 0x05;
const char* nvf_mmu_fault_unit_name(uint32_t unit);
const char* nvf_mmu_fault_reason_name(uint32_t reason);
const char* nvf_mmu_fault_client_name(bool hub, uint32_t client);
// The 14.3 name of PFIFO interrupt bit `bit`, or null.
const char* nvf_pfifo_intr_name(uint32_t bit);
// BIND_ERROR (0x00252c) and SCHED_ERROR (0x00254c) codes of 14.3, or null.
const char* nvf_bind_error_name(uint32_t code);
const char* nvf_sched_error_name(uint32_t code);

// ---- PBDMA (10.7) ----

inline constexpr uint32_t kNvfPbdmaIllegalMethod = 0x00200000u;
inline constexpr uint32_t kNvfPbdmaEmptySubchannel = 0x00800000u;
inline constexpr uint32_t kNvfPbdmaFatal = 0xc67fe000u;
inline constexpr uint32_t kNvfPbdmaMethodClear = 0x80600008u;

// ---- Push buffers and GPFIFO entries (10.5, 10.6) ----

// The method headers of 10.6 as Mesa writes them (counts up to 8191, data of an immediate below 0x2000).
constexpr uint32_t nvf_push_increasing(uint32_t subc, uint32_t method, uint32_t count) {
  return 0x20000000u | (count << 16) | (subc << 13) | (method >> 2);
}
constexpr uint32_t nvf_push_non_increasing(uint32_t subc, uint32_t method, uint32_t count) {
  return 0x60000000u | (count << 16) | (subc << 13) | (method >> 2);
}
constexpr uint32_t nvf_push_immediate(uint32_t subc, uint32_t method, uint32_t data) {
  return 0x80000000u | (data << 16) | (subc << 13) | (method >> 2);
}
constexpr uint32_t nvf_push_increase_once(uint32_t subc, uint32_t method, uint32_t count) {
  return 0xa0000000u | (count << 16) | (subc << 13) | (method >> 2);
}
// SET_OBJECT data (10.6): class in bits 15:0, engine in bits 20:16 (0x1f = software).
constexpr uint32_t nvf_set_object_data(uint32_t cls, uint32_t engine) { return (cls & 0xffff) | ((engine & 0x1f) << 16); }

// The SEMAPHORED words of 10.10: release (OPERATION_RELEASE, wait for idle, 16 bytes) and acquire (ACQ_GEQ, switch enabled).
inline constexpr uint32_t kNvfSemaphoreRelease = 0x00000002u;
inline constexpr uint32_t kNvfSemaphoreAcquireGeq = 0x00001004u;

// The 64-bit fence whose low 32 bits are `payload`, nearest above `last` (fences in flight span less than 2^31).
// A payload behind `last` gives a value below it (the caller ignores that).
constexpr uint64_t nvf_fence_extend(uint64_t last, uint32_t payload) {
  const int32_t delta = static_cast<int32_t>(payload - static_cast<uint32_t>(last));
  return last + static_cast<uint64_t>(static_cast<int64_t>(delta));
}

// ---- Hooks the device implements ----

// 10.11 step 3: after the PMC pulse of an engine, its own initialisation (PGRAPH: 7.7; copy engines: their firmware). True when the
// engine is usable again.
class INvFermiEngineRecovery {
 public:
  virtual bool reinit_engine(NvFermiEngine engine) = 0;

 protected:
  constexpr INvFermiEngineRecovery() = default;
  ~INvFermiEngineRecovery() = default;
};

// 10.9 method 0x040c: a channel wants the next vblank of `head`. True when the display delivers it (it then calls NvFermiFifo::vblank).
class INvFermiVblankRequests {
 public:
  virtual bool request_vblank(uint32_t head) = 0;

 protected:
  constexpr INvFermiVblankRequests() = default;
  ~INvFermiVblankRequests() = default;
};

// ---- Channels ----

inline constexpr uint32_t kNvfChannels = 128;
inline constexpr uint32_t kNvfUserdBytes = 0x1000;            // one slot per channel (10.4)
inline constexpr uint32_t kNvfFenceSlotBytes = 16;            // a 16-byte release writes payload and timestamp (10.10)
inline constexpr uint32_t kNvfMaxGpfifoEntries = 1024;
inline constexpr uint64_t kNvfRunlistWaitUs = 10'000'000;     // 10.8: 10 s for a runlist update

struct NvFermiFifoConfig {
  uint64_t userd_bar1 = 0;        // BAR1 address of the 128 x 4 KiB USERD array (4 KiB aligned; the caller owns BAR1's address space)
};

struct NvFermiChannelConfig {
  uint64_t vm_bytes = 1ull << 40;   // the channel's address space [0, vm_bytes): 0x208/0x20c hold vm_bytes - 1 (10.3)
  uint32_t gpfifo_entries = 512;    // a power of two, 16 to kNvfMaxGpfifoEntries
  uint32_t push_bytes = 0x10000;    // the kernel's push buffer of the channel, a multiple of 4 KiB
  bool software_object = true;      // the channel gets the software object of 10.9
  bool graph = false;               // NvFermiDevice gives the channel a PGRAPH context (11.2); NvFermiFifo ignores it
  uint8_t engines = 0;              // NvFermiDevice gives it copy/video engine contexts (13.3; bit 1 << NvFermiFalconId); NvFermiFifo ignores it
};

// One GPFIFO submission: user push-buffer segments (in the channel's address space) followed by the kernel's words (copied into the
// channel's own push buffer), then the fence release. Either part may be empty.
struct NvFermiSubmission {
  ArrayView<const nv_memfifo::NvMemFifoGpEntry> user;
  ArrayView<const uint32_t> kernel;
};

enum class NvFermiChannelState : uint8_t { Free, Live, Dead };

struct NvFermiPbdmaError {
  uint32_t pbdma = 0;
  uint32_t channel = 0;
  uint32_t status = 0;     // 0x040108 & 0x04010c as handled
  uint32_t method = 0;     // byte address of the faulting method (0x0c0 bits 13:2)
  uint32_t subchannel = 0;
  uint32_t data = 0;
  bool fatal = false;
};

// What one pass of NvFermiFifo::interrupt() found (14.3).
struct NvFermiFifoReport {
  static constexpr uint32_t kFaults = 8;
  static constexpr uint32_t kPbdmaErrors = 4;
  bool device_gone = false;
  uint32_t status = 0;             // 0x002100 & 0x002140
  uint32_t handled = 0;
  uint32_t masked = 0;             // not in 14.3: written back and taken out of 0x002140
  bool bind_error = false;
  uint32_t bind_code = 0;
  bool pio_error = false;
  bool sched_error = false;
  uint32_t sched_code = 0;
  uint32_t forced_engines = 0;     // engines a context-switch timeout forced a fault on (bit per runlist engine)
  bool chsw_error = false;
  uint32_t chsw_detail = 0;
  bool fb_flush_timeout = false;
  bool lb_error = false;
  uint32_t lb_source = 0;
  bool dropped_fault = false;
  uint32_t fault_units = 0;        // 0x00259c as handled
  uint32_t fault_count = 0;
  nv_memfifo::NvMemFifoMmuFault faults[kFaults] = {};
  uint32_t faults_dropped = 0;     // faults past kFaults (handled, not recorded)
  uint32_t pbdmas = 0;             // 0x0025a0 as handled
  uint32_t software_methods = 0;
  uint32_t pbdma_error_count = 0;
  NvFermiPbdmaError pbdma_errors[kPbdmaErrors] = {};
  uint32_t runlist_events = 0;     // 0x002a00 as read
  uint32_t runlist_errors = 0;     // bits other than 28
  uint32_t engine_errors = 0;      // non-stall fields with bits other than NOTIFY (masked in 0x002628)
  bool non_stall = false;
  uint32_t recoveries_queued = 0;  // channels queued for recover()
};

struct NvFermiRecoveryReport {
  uint32_t channels_killed = 0;
  uint32_t engines_reset = 0;      // bit per runlist engine
  uint32_t engines_failed = 0;     // the reinit hook refused
  bool preempt_timed_out = false;
  NvFermiStatus runlist = NvFermiStatus::Ok;
};

class NvFermiFifo {
 public:
  NvFermiFifo(allocators::IAllocator& allocator, const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::IRegisterSpace& bar1,
              driver::ITimeSource& time, NvFermiMemory& memory, INvFermiEngineRecovery& recovery);
  ~NvFermiFifo() { stop(); }
  NvFermiFifo(const NvFermiFifo&) = delete;
  NvFermiFifo& operator=(const NvFermiFifo&) = delete;

  // F1: the USERD array (VRAM, mapped at config.userd_bar1), the runlist buffers and the fence slots (system memory), then 10.2. The
  // memory must be started. BadArgument for a USERD address BAR1 cannot hold; NoSpace without VRAM; NoDevice when the PBDMA probe
  // reads nothing. On failure everything is released again.
  [[nodiscard]] NvFermiStatus start(const NvFermiFifoConfig& config);
  // Kills every channel (fences failed), masks the PFIFO interrupts, releases everything. Safe to call twice.
  void stop();
  bool ready() const { return ready_; }
  uint32_t pbdma_mask() const { return pbdmas_.mask; }
  void set_vblank_requests(INvFermiVblankRequests* requests) { vblank_requests_ = requests; }

  // F2, F4: a channel with its own address space, bound, enabled and on the runlist. NoSpace when all 128 are taken or memory runs out;
  // BadArgument for a configuration outside the limits above; Timeout from a flush or the runlist update (everything undone).
  [[nodiscard]] NvFermiStatus create_channel(const NvFermiChannelConfig& config, uint32_t* id);
  // Disable, preempt, off the runlist, unbind; pending fences fail. BadArgument for a channel that does not exist.
  [[nodiscard]] NvFermiStatus destroy_channel(uint32_t id);
  NvFermiChannelState channel_state(uint32_t id) const;
  NvFermiVm* channel_vm(uint32_t id);
  uint64_t channel_instance(uint32_t id) const;
  // The channel whose instance block is at `instance` (a fault record, a PGRAPH error): empty for none.
  Optional<uint32_t> channel_of_instance(uint64_t instance) const;
  // A free range of the channel's address space (alignment a power of two of at least 4 KiB), for the caller's own mappings.
  [[nodiscard]] Optional<uint64_t> allocate_va(uint32_t id, uint64_t bytes, uint64_t alignment);
  [[nodiscard]] bool release_va(uint32_t id, uint64_t va);

  // F2: an engine context at `va` of the channel's space (4 KiB aligned): the pointer words of 10.3 with bit 2, then the BAR flush.
  [[nodiscard]] NvFermiStatus bind_engine_context(uint32_t id, NvFermiEngine engine, uint64_t va);
  [[nodiscard]] NvFermiStatus unbind_engine_context(uint32_t id, NvFermiEngine engine);

  // F3, F6: one submission and its fence (`*fence`, the channel's timeline). Waits up to 2 s for GPFIFO entries and push-buffer room.
  // BadArgument for a dead or missing channel or an entry the class cannot carry; NoSpace when the kernel words can never fit; Timeout
  // when the GPU does not consume.
  [[nodiscard]] NvFermiStatus submit(uint32_t id, const NvFermiSubmission& submission, uint64_t* fence);
  // F6: make channel `id` wait (ACQ_GEQ, the channel yields while waiting) for fence `fence` of channel `other`.
  [[nodiscard]] NvFermiStatus wait_on(uint32_t id, uint32_t other, uint64_t fence);
  // Reads every live channel's semaphore slot and signals its timeline up to the payload.
  void update_fences();
  // Waits for a fence, polling update_fences() (and the caller's `pump`, when given, which runs interrupt work without a thread).
  [[nodiscard]] driver::FenceStatus wait_fence(uint32_t id, uint64_t fence, uint64_t timeout_us, void (*pump)(void*) = nullptr,
                                               void* context = nullptr);
  driver::FenceTimeline* timeline(uint32_t id);
  // 10.2 step 8: the non-stall (ENGINE, bit 31 of 0x002140) interrupt is enabled on demand, while someone waits for a fence by interrupt.
  void set_non_stall(bool enabled);

  // D4, D5, D7: one pass of 14.3 (thread half). Recoveries it finds are queued for recover().
  [[nodiscard]] NvFermiFifoReport interrupt();
  // F7: the recovery sequence of 10.11 for every queued channel and engine.
  [[nodiscard]] NvFermiRecoveryReport recover();
  // F7: kill a channel from outside (an engine error PGRAPH reported): queued like a fault.
  void queue_recovery(uint32_t id, uint32_t engines);
  bool recovery_pending() const;

  // F5: the vblank of `head` happened: release every semaphore armed on it (10.9 method 0x040c).
  void vblank(uint32_t head);

  // F4 primitives (also used by the PGRAPH reset of 7.7).
  void block_engines(uint32_t engines);
  void unblock_engines(uint32_t engines);
  [[nodiscard]] NvFermiStatus commit_runlist();
  [[nodiscard]] NvFermiStatus preempt(uint32_t id);
  // Engine status (10.8): bit 28 busy, bit 20 saving, bits 14 and 12 switch pending, bits 6:0 channel.
  uint32_t engine_status(NvFermiEngine engine);

 private:
  struct InFlight {
    uint64_t fence = 0;
    uint32_t push_start = 0;     // word index
    uint32_t push_words = 0;
  };
  struct Channel {
    Channel(allocators::IAllocator& allocator, NvFermiInstanceTables& tables, const nv_memfifo::NvMemFifoChip& chip)
        : vm(allocator, tables), ring(chip, ArrayView<uint32_t>(), 0) {}
    NvFermiVm vm;
    nv_memfifo::NvMemFifoGpfifoRing ring;
    RangeAllocator<64> va;
    NvFermiInstanceBlock block;
    driver::DmaBuffer gpfifo;
    driver::DmaBuffer push;
    uint64_t gpfifo_va = 0, push_va = 0, fence_va = 0;
    NvFermiMapped gpfifo_mapped, push_mapped, fence_mapped;
    bool gpfifo_mapped_ok = false, push_mapped_ok = false, fence_mapped_ok = false;
    uint32_t gpfifo_entries = 0;
    uint32_t push_words = 0;     // capacity
    uint32_t push_head = 0;      // next word to write
    uint32_t inflight_head = 0, inflight_count = 0;
    InFlight inflight[kNvfMaxGpfifoEntries];
    driver::FenceTimeline timeline;
    bool software = false;
    uint32_t contexts = 0;       // bit per runlist engine with a bound context
    // 10.9 vblank semaphore.
    uint64_t vblank_address = 0;
    uint32_t vblank_value = 0;
    int32_t vblank_head = -1;
  };

  [[nodiscard]] NvFermiStatus build_channel(Channel& channel, uint32_t id, const NvFermiChannelConfig& config);
  void release_channel(uint32_t id);
  [[nodiscard]] NvFermiStatus map_buffer(Channel& channel, const driver::DmaBuffer& buffer, uint64_t* va, NvFermiMapped* mapped);
  [[nodiscard]] NvFermiStatus write_runlist(uint32_t* count);
  [[nodiscard]] NvFermiStatus wait_runlist();
  [[nodiscard]] NvFermiStatus reserve_push(Channel& channel, uint32_t words, uint32_t* start);
  void retire(Channel& channel);
  void fail_fences(Channel& channel);
  bool software_method(uint32_t channel, uint32_t method, uint32_t data);
  void pbdma_interrupt(uint32_t pbdma, NvFermiFifoReport& report);
  void mmu_fault_unit(uint32_t unit, NvFermiFifoReport& report);
  void ctxsw_timeout(NvFermiFifoReport& report);
  void engine_interrupt(NvFermiFifoReport& report);
  void queue(uint32_t id, uint32_t engines);
  uint32_t engines_holding(uint32_t id);
  nv_memfifo::NvMemFifoChannelRef ref(uint32_t id) const;
  driver::RegisterWindow userd(uint32_t id);
  ArrayView<uint32_t> words_of(const driver::DmaBuffer& buffer) const;
  Channel* live(uint32_t id);

  allocators::IAllocator& allocator_;
  NvFermiChip chip_;
  nv_memfifo::NvMemFifoChip mchip_;
  driver::IRegisterSpace& bar0_;
  driver::IRegisterSpace& bar1_;
  driver::ITimeSource& time_;
  NvFermiMemory& memory_;
  INvFermiEngineRecovery& recovery_;
  INvFermiVblankRequests* vblank_requests_ = nullptr;

  bool ready_ = false;
  nv_memfifo::NvMemFifoPbdmas pbdmas_;
  uint64_t userd_bar1_ = 0;
  uint64_t userd_vram_ = 0;
  bool userd_allocated_ = false;
  bool userd_mapped_ = false;
  NvFermiMapped userd_mapped_info_;
  driver::DmaBuffer runlist_;     // two 4 KiB halves (10.8)
  uint32_t runlist_current_ = 1;
  driver::DmaBuffer fences_;      // kNvfChannels x 16 bytes
  UniquePointer<Channel> channels_[kNvfChannels];
  NvFermiChannelState states_[kNvfChannels] = {};
  // Recovery queue (10.11): channels to kill (bitmap) and the engines to reset with them.
  uint32_t kill_[kNvfChannels / 32] = {};
  uint32_t reset_engines_ = 0;
  uint32_t forced_engines_ = 0;   // forced faults outstanding (bit per runlist engine)
};

}  // namespace hardware::nv_fermi
