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

// The A2xx GPU behind its register window (docs/Hardware/Qualcomm/AdrenoA2xx.md 6, 7, 10, 14, 15): the hardware and CP initialisation in the
// document's exact order, the ring and memptrs in the MH MMU's window, job submission with the Linux ring sequence, the interrupt routine and
// fence processing, the hang check and recovery with its register dump, runtime idle (power down after 66 ms without work), suspend/resume, and
// per-process page tables switched from the ring (9).
//
// Threads and locks. submit(), wait(), process_completions(), hang_check(), recover(), suspend() and resume() may be called from any thread; they
// serialise on one kernel::Mutex (the ring, the job queue and the CP state). handle_interrupt() is the fast routine: it touches only registers and the
// atomics of InterruptState and never takes the mutex. The address space has its own mutex, taken after this one (never the other way round). The
// FenceTimeline's lock is taken last. IGpuPower is called with the mutex held (its own lock comes after it).
//
// Runtime idle (15). poll() (a housekeeping thread calls it every 10 ms; wait() calls it too) powers the GPU down once nothing has been submitted or
// completed for kAutosuspendUs and the CP is idle: the interrupts are masked, the ME halted and IGpuPower::power_off() takes the clocks away. The next
// submit() turns them on again and runs the full init (7) before it writes the job.
//
// Page tables (9). Every job runs in the shared table or in a per-process space from create_space(), which carries the ring, memptrs and the helper
// page at the shared table's addresses. When a job's table differs from the one the CP uses, its ring sequence starts with the switch: protection
// off, CP_WAIT_FOR_IDLE, MH_MMU_PT_BASE and MH_MMU_INVALIDATE by type 0, on A20x the VGT workaround draw pair, CP_INVALIDATE_STATE, protection on.
// Without a switch an A20x still flushes the TLB from the ring before every job (KGSL's fix for a freeze).
//
// Hardware contexts (ContextSwitch companion). A job may run in an AdrenoA2xxContext from create_context(): when the next job's context differs from
// the CP's, its ring sequence first saves the old context (in the old table, before the page-table switch) and restores the new one after it
// (emit_context_save / emit_context_restore). A preamble context is never saved or restored (its command buffers re-emit every state), and a job
// without a context leaves the state as it is (after saving the context it switches away from). Before runtime idle powers the GPU down and before
// suspend, the current context is saved through the ring; an init (power-up, recovery, resume) starts with no current context, so the next job
// restores its context from the images. Recovery loses what a context changed since its last save (its shadowed registers and constants excepted).
//
// Sequence numbers. The CP writes a 32-bit sequence number to memptrs + 4; the timeline counts in 64 bits. Job n carries sequence number n mod 2^32,
// and the completed value is widened against the last signalled fence (at most 2^31 jobs are ever in flight: the queue holds kMaxJobsInFlight).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxContextSwitch.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a2xx {

// --- Values of the init sequence (7) ---
inline constexpr uint32_t kMeCntlHalt = 0x10000000;
inline constexpr uint32_t kPmOverride1ResetValue = 0xFFFFFFFE, kPmOverride2ResetValue = 0xFFFFFFFF;
inline constexpr uint32_t kSoftResetAll = 0xFFFFFFFF, kSoftResetRecovery = 1;
inline constexpr uint64_t kSoftResetHoldUs = 30'000;
inline constexpr uint32_t kSqFlowControlA225 = 0x18000000;
inline constexpr uint32_t kRbbmCntlA22x = 0x00004442, kRbbmCntlA20x = 0x0000FFFF;
inline constexpr uint32_t kMpuBase = 0, kMpuEnd = 0xFFFFF000;
inline constexpr uint32_t kArbiterConfig = 0x07C8E590;
inline constexpr uint32_t kClntIntfCtrlConfig1A22x = 0x00032F07;
inline constexpr uint32_t kPmOverride1Msm8960 = 0x00000200, kPmOverride2Msm8960A22x = 0x00000080;
inline constexpr uint32_t kRbbmDebugValue = 0x00080000;
inline constexpr uint32_t kRbbmIntRdErr = 1u << 0;
inline constexpr uint32_t kCpIntSwInt = 1u << 19, kCpIntT0PacketInIb = 1u << 23, kCpIntOpcodeError = 1u << 24, kCpIntProtectedModeError = 1u << 25,
                          kCpIntReservedBitError = 1u << 26, kCpIntIbError = 1u << 27, kCpIntIb2 = 1u << 29, kCpIntIb1 = 1u << 30,
                          kCpIntRb = 1u << 31;
inline constexpr uint32_t kCpIntEnabled = 0xCF800000;
inline constexpr uint32_t kCpIntFatal = kCpIntT0PacketInIb | kCpIntOpcodeError | kCpIntProtectedModeError | kCpIntReservedBitError | kCpIntIbError;
inline constexpr uint32_t kCpIntCompletion = kCpIntRb | kCpIntIb1;
static_assert((kCpIntFatal | kCpIntCompletion) == kCpIntEnabled);
inline constexpr uint32_t kMhIntAxiReadError = 1u << 0, kMhIntAxiWriteError = 1u << 1, kMhIntMmuPageFault = 1u << 2, kMhIntEnabled = 7;
inline constexpr uint32_t kMasterIntMh = 1u << 5, kMasterIntSq = 1u << 26, kMasterIntCp = 1u << 30, kMasterIntRbbm = 1u << 31;
inline constexpr uint32_t kMhDebugVirtualAddress = 44, kMhDebugPhysicalAddress = 45;
// Registers the section 5 table names (from KGSL) that the Registers companion's database lacks, so the generated header has no constant for them.
inline constexpr uint32_t kMhAxiError = 0x0a45, kMhDebugCtrl = 0x0a4e, kMhDebugData = 0x0a4f;
inline constexpr uint32_t kRbbmStatusGuiActive = 1u << 31;
inline constexpr uint32_t kCpIntStatusRereads = 10;
inline constexpr uint32_t kRbCntlValue = 0x0800020C;
inline constexpr uint32_t kCpInterruptRb = 0x80000000;
// CP_ME_INIT dwords 3-10: the first register of each 0x80-register context block, minus 0x2000.
inline constexpr uint32_t kContextShadowOffsets[8] = {0x000, 0x080, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380};

// --- Hang check and recovery (6, 15) ---
inline constexpr uint64_t kHangCheckPeriodUs = 250'000;
inline constexpr uint32_t kHangRetries = 3;
inline constexpr uint64_t kIdleWaitUs = 1'000'000;
inline constexpr uint64_t kAutosuspendUs = 66'000;     // 15: Linux's autosuspend delay for A2xx
inline constexpr uint64_t kHousekeepingUs = 10'000;    // how often the owner calls poll()

// --- The page-table switch from the ring (9) ---
inline constexpr uint32_t kInvalidateStateAll = 0x7FFF;
// The helper page: the A20x dummy draws read three 16-bit zero indices from its start (16, the Helper buffer table's 8 zero bytes at offset 64 are
// the same thing in Mesa's buffer); it is also the dummy bin base of the page-table switch.
inline constexpr uint32_t kHelperBytes = 4096;

// RBBM_READ_ERROR (KGSL): byte address of the bad read in bits 16:2 (so dword = bits 16:2 >> 2), requester bit 30 (1 host CPU), valid bit 31.
struct ReadError {
  uint32_t dword = 0;
  bool from_cpu = false;
  bool valid = false;
};
constexpr ReadError decode_read_error(uint32_t value) {
  ReadError e;
  e.dword = (value & 0x0001FFFCu) >> 2;
  e.from_cpu = (value & (1u << 30)) != 0;
  e.valid = (value & (1u << 31)) != 0;
  return e;
}

enum class GpuError : uint8_t {
  None,
  NotReady,        // initialise() has not succeeded (or the GPU was stopped or lost)
  OutOfMemory,
  NoFirmware,
  MmuMap,          // the ring or memptrs could not be mapped
  Upload,          // the microcode upload refused the images
  Stream,          // a packet could not be built (a bad command buffer: address not dword aligned, size 0 or too large)
  RingFull,        // the CP did not free ring space within 1000 ms
  RingNotDrained,  // init: RPTR did not reach WPTR within 1000 ms (CP_ME_INIT did not complete)
  Busy,            // init: RBBM_STATUS.GUI_ACTIVE stayed set
  TooManyBuffers,  // more than kMaxBuffersPerJob command buffers in one job
  QueueFull,       // kMaxJobsInFlight jobs are outstanding (wait for one)
  Suspended,
  Power,           // the clocks could not be turned on again after runtime idle
  BadSpace,        // a per-process space that this GPU did not make, or one not ready
  BadContext,      // a context of another GPU or another address space than the job's
};
const char* gpu_error_name(GpuError error);

// A command buffer of a job (17): executed through CP_INDIRECT_BUFFER_PFD, executed only after a context switch, or only reached from other IBs.
enum class BufferKind : uint8_t { Buffer, ContextRestore, IbTarget };
struct CommandBuffer {
  uint32_t gpu_address = 0;
  uint32_t dwords = 0;
  BufferKind kind = BufferKind::Buffer;
};
inline constexpr uint32_t kMaxBuffersPerJob = 16;
inline constexpr uint32_t kMaxJobsInFlight = 32;

// What the interrupt routine saw, for status and tests. Written by the fast routine only (atomically), read anywhere.
struct InterruptCounts {
  uint32_t interrupts = 0;        // routine calls that found a cause
  uint32_t page_faults = 0;
  uint32_t axi_errors = 0;
  uint32_t cp_fatal = 0;
  uint32_t cp_empty_status = 0;   // CP_INT_STATUS stayed 0 through the re-reads
  uint32_t read_errors = 0;       // RDERR that was not the harmless CPU read of CP_INT_STATUS
  uint32_t last_page_fault = 0;   // MH_MMU_PAGE_FAULT
  uint32_t last_axi_error = 0;    // MH_AXI_ERROR
  uint32_t last_axi_virtual = 0;  // MH_DEBUG_DATA after 44
  uint32_t last_axi_physical = 0; // MH_DEBUG_DATA after 45
  uint32_t last_cp_fatal = 0;     // CP_INT_STATUS with a fatal cause
  uint32_t last_read_error = 0;   // RBBM_READ_ERROR
};

enum class HangVerdict : uint8_t { Idle, Progressing, Hung };
struct HangDump {
  uint32_t scratch[8] = {};       // CP_SCRATCH_REG0..7 at the last recovery
  uint32_t ib[4] = {};            // CP_IB1_BASE, CP_IB1_BUFSZ, CP_IB2_BASE, CP_IB2_BUFSZ
  uint32_t rptr = 0, wptr = 0;
  uint64_t failed_fence = 0;
};

// The power the GPU needs besides its registers (its clocks): switched off at runtime idle and on again before the next job. Called with the GPU's
// mutex held.
class IGpuPower {
 public:
  [[nodiscard]] virtual bool power_on() = 0;
  virtual void power_off() = 0;

 protected:
  ~IGpuPower() = default;
};

// A hardware context: its state buffer (gpustate) and GMEM shadow, mapped in one address space, and the command buffers built for it.
struct ContextOptions {
  bool preamble = false;         // the context's command buffers re-emit every state: never saved or restored
  bool preserve_gmem = false;    // GMEM is saved and restored with the context (a GMEM shadow of the chip's size)
  bool save_shaders = true;      // the instruction store is saved when the context ran since its last save
  bool shadow_writes = true;     // CP_LOAD_CONSTANT_CONTEXT shadowing; false: every register and constant read back at each save
  uint32_t bin_base_offset = 0;  // A20x: CP_SET_BIN_BASE_OFFSET after every restore
};
class AdrenoA2xxGpu;
class AdrenoA2xxContext {
 public:
  AdrenoA2xxContext() = default;
  // Unmaps the buffers from the space they were mapped in (which must still exist). Call AdrenoA2xxGpu::release_context() first.
  ~AdrenoA2xxContext();
  AdrenoA2xxContext(const AdrenoA2xxContext&) = delete;
  AdrenoA2xxContext& operator=(const AdrenoA2xxContext&) = delete;
  uint32_t id() const { return id_; }
  const ContextOptions& options() const { return options_; }
  const ContextLayout& layout() const { return layout_; }
  const ContextCommands& commands() const { return commands_; }
  const ContextSwitchState& state() const { return state_; }
  uint32_t gpustate_address() const { return gpustate_gpu_; }
  uint32_t gmem_shadow_address() const { return gmem_gpu_; }
  // The CPU view of the state buffer (layout().total_bytes from gpustate_address()) and of the GMEM shadow.
  ByteView gpustate() const { return gpustate_view_; }
  ByteView gmem_shadow() const { return gmem_.view(); }

 private:
  friend class AdrenoA2xxGpu;
  const AdrenoA2xxGpu* gpu_ = nullptr;
  AdrenoA2xxAddressSpace* space_ = nullptr;   // where the buffers are mapped
  const AdrenoA2xxAddressSpace* job_space_ = nullptr;   // the space jobs in this context name (null: the shared one)
  driver::DmaBuffer gpustate_, gmem_;
  ByteView gpustate_view_;
  uint32_t gpustate_mapping_ = 0, gpustate_gpu_ = 0, gmem_gpu_ = 0;
  uint32_t id_ = 0;
  ContextOptions options_;
  ContextLayout layout_;
  ContextCommands commands_;
  ContextSwitchState state_;
};

struct GpuOptions {
  Soc soc = Soc::Unknown;                                    // MSM8960: KGSL's clock overrides (7 step 14)
  ClientBehaviour mmu_behaviour = ClientBehaviour::TranslateRange;   // MH_MMU_CONFIG for every client (mainline 1)
};

class AdrenoA2xxGpu final : public IMmuInvalidate, public adreno_cs::IRptrReader, public adreno_cs::ICpIdleTest {
 public:
  AdrenoA2xxGpu(driver::IRegisterSpace& registers, driver::ITimeSource& time, allocators::IAllocator& allocator);
  ~AdrenoA2xxGpu() { shutdown(); }
  AdrenoA2xxGpu(const AdrenoA2xxGpu&) = delete;
  AdrenoA2xxGpu& operator=(const AdrenoA2xxGpu&) = delete;

  // Allocates the page table, the 32 KiB ring and memptrs, maps the last two, and runs the init sequence (7). `firmware` must stay loaded while the GPU
  // runs (recovery and resume upload it again). Undoes everything on failure.
  [[nodiscard]] GpuError initialize(const ChipIdentity& chip, const AdrenoA2xxFirmware& firmware, const GpuOptions& options = GpuOptions());
  // Halts the ME, masks the interrupts, fails every outstanding job and frees everything. Safe to call twice.
  void shutdown();
  bool ready() const { return state_ != State::Off; }
  const ChipIdentity& chip() const { return chip_; }

  // --- Submission (10) ---
  // Writes the job's ring sequence and rings the doorbell. `context_switched` says whether ContextRestore buffers run. `fence_out` gets the job's fence.
  // `space`: the per-process space the buffers live in (from create_space()), or null for the shared table. After runtime idle the GPU is powered and
  // initialised first.
  // `context`: the hardware context the job runs in (null: none); it must have been made for `space`.
  [[nodiscard]] GpuError submit(ArrayView<const CommandBuffer> buffers, bool context_switched, uint64_t* fence_out,
                                AdrenoA2xxAddressSpace* space = nullptr, AdrenoA2xxContext* context = nullptr);
  // Waits for a fence: polls the interrupt routine when no line is attached, runs the completion work when there is no thread, and the hang check
  // every 250 ms (with recovery). TimedOut after `timeout_us`.
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us);
  driver::FenceTimeline& timeline() { return timeline_; }
  uint32_t jobs_in_flight() const;

  // Housekeeping: interrupts when none is attached, completions, the hang check when it is due, and the runtime-idle power-down. Any thread.
  void poll();

  // --- Per-process address spaces (9) ---
  // A new table with the ring, memptrs and the helper page at the shared table's addresses; map the process's buffers into it.
  [[nodiscard]] GpuError create_space(UniquePointer<AdrenoA2xxAddressSpace>& out);
  // Waits (up to `timeout_us`) for the jobs that run in `space`, and makes sure the CP no longer uses its table (MMIO switch back to the shared one
  // with the GPU idle). Only then may the caller destroy it. TimedOut leaves it in use: the jobs are failed by recovery first.
  [[nodiscard]] GpuError release_space(AdrenoA2xxAddressSpace& space, uint64_t timeout_us);
  // The table the CP was last told to use (MH_MMU_PT_BASE).
  uint32_t current_table() const;
  uint32_t table_switches() const { return __atomic_load_n(&table_switches_, __ATOMIC_RELAXED); }
  uint32_t helper_gpu_address() const { return helper_gpu_; }

  // --- Hardware contexts (ContextSwitch companion) ---
  // A new context whose buffers are mapped in `space` (null: the shared table); jobs in it must name the same space.
  [[nodiscard]] GpuError create_context(const ContextOptions& options, UniquePointer<AdrenoA2xxContext>& out, AdrenoA2xxAddressSpace* space = nullptr);
  // Waits (up to `timeout_us`) for the jobs that run in `context` and makes sure the CP no longer treats it as current; only then may the caller
  // destroy it. Busy when its jobs did not finish.
  [[nodiscard]] GpuError release_context(AdrenoA2xxContext& context, uint64_t timeout_us);
  // The id of the context the CP's state belongs to (0: none).
  uint32_t current_context_id() const;
  uint32_t context_switches() const { return __atomic_load_n(&context_switches_, __ATOMIC_RELAXED); }

  // --- Runtime idle (15) ---
  void set_power(IGpuPower* power) { power_ = power; }
  bool idle_off() const;
  uint32_t idle_power_downs() const { return __atomic_load_n(&idle_downs_, __ATOMIC_RELAXED); }

  // --- Interrupts (14) ---
  // The fast routine: false when MASTER_INT_SIGNAL shows nothing (the line is not this GPU's), or when the GPU is not powered (suspended, stopped or
  // lost: its registers are not read then, since a read with the clocks off can stall the bus). Signals `work` when it found a cause.
  bool handle_interrupt();
  // Who to tell when the fast routine found something (the thread half); null: process_completions() is called from wait().
  void set_work(driver::DeferredWork* work) { work_ = work; }
  void set_interrupt_attached(bool attached) { interrupt_attached_ = attached; }
  // The thread half: retires every job up to the fence the CP wrote.
  void process_completions();
  InterruptCounts interrupt_counts() const;
  bool fatal_error_seen() const { return __atomic_load_n(&fatal_, __ATOMIC_ACQUIRE); }

  // --- Hang check and recovery (6, 15) ---
  // One tick of the check (call every kHangCheckPeriodUs while jobs are outstanding; wait() does). Recovers when it finds a hang.
  HangVerdict hang_check();
  // Soft reset and full init; the oldest unfinished job fails and the later ones are submitted again. False: the GPU did not come back (device lost).
  [[nodiscard]] bool recover();
  uint32_t recoveries() const { return recoveries_; }
  const HangDump& last_hang() const { return hang_; }
  // The register dump taken at the last recovery (Snapshot header); false if none was taken or memory ran out copying it.
  [[nodiscard]] bool copy_last_snapshot(AdrenoA2xxSnapshot& out) const;

  // --- Power (15) ---
  // Waits for the outstanding jobs (up to 1000 ms), halts the ME and masks the interrupts.
  [[nodiscard]] GpuError suspend();
  // Runs the full init again.
  [[nodiscard]] GpuError resume();
  bool suspended() const;

  // --- The address space ---
  AdrenoA2xxAddressSpace& address_space() { return space_; }
  uint32_t ring_gpu_address() const { return ring_gpu_; }
  uint32_t fence_gpu_address() const { return memptrs_gpu_ + adreno_cs::kMemptrsFence; }
  const adreno_cs::Ring& ring() const { return ring_; }

  // IMmuInvalidate: MH_MMU_INVALIDATE = 3.
  void invalidate_tlb() override;
  // IRptrReader: CP_RB_RPTR (NO_UPDATE: no memory copy).
  uint32_t read_rptr() override;
  // ICpIdleTest: RBBM_STATUS.GUI_ACTIVE clear.
  bool idle() override;

 private:
  enum class State : uint8_t { Off, Running, Idle, Suspended, Lost };
  struct Job {
    uint64_t fence;
    uint32_t count;
    uint32_t table;                         // MH_MMU_PT_BASE the job runs with
    const AdrenoA2xxAddressSpace* space;    // null: the shared table
    bool context_switched;
    AdrenoA2xxContext* context;             // the hardware context (null: none)
    CommandBuffer buffers[kMaxBuffersPerJob];
  };
  struct JobQueue {
    Job jobs[kMaxJobsInFlight];
    uint32_t head = 0;    // the oldest
    uint32_t count = 0;
  };
  // Interrupt-side state, written by the fast routine on its own line.
  struct alignas(kCacheLineBytes) InterruptState {
    InterruptCounts counts;
  };

  [[nodiscard]] GpuError hardware_init();   // steps 1-20
  [[nodiscard]] GpuError start_cp();        // steps 21-31
  [[nodiscard]] GpuError emit_job(const Job& job);
  void emit_table_switch(adreno_cs::StreamWriter& writer, uint32_t table);
  void emit_tlb_flush(adreno_cs::StreamWriter& writer);
  SwitchEnvironment switch_environment() const;
  // Saves the current context through the ring (runtime idle, suspend); it is no longer current afterwards.
  [[nodiscard]] GpuError save_current_context_locked();
  [[nodiscard]] GpuError power_up_locked();   // Idle -> Running: clocks, full init
  void idle_check_locked(uint64_t now);
  void retire_locked(uint64_t completed, bool failed_first);
  uint64_t completed_fence_locked();
  void mask_interrupts();
  void power_down_locked();   // the fast routine off, interrupts masked, the ME halted
  void fail_all_locked();
  void release_memory();
  bool handle_mh();
  bool handle_cp(uint32_t master);
  bool handle_rbbm();
  uint32_t r(uint32_t dword) { return registers_.read32(uint64_t{dword} * 4); }
  void w(uint32_t dword, uint32_t value) { registers_.write32(uint64_t{dword} * 4, value); }

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  ChipIdentity chip_;
  GpuOptions options_;
  const AdrenoA2xxFirmware* firmware_ = nullptr;
  AdrenoA2xxAddressSpace space_;
  driver::DmaBuffer ring_memory_, memptrs_memory_, helper_memory_;
  adreno_cs::Ring ring_;
  adreno_cs::Memptrs memptrs_;
  uint32_t ring_gpu_ = 0, memptrs_gpu_ = 0, helper_gpu_ = 0;
  uint32_t current_table_ = 0;
  uint32_t table_switches_ = 0;
  // Hardware contexts.
  UniquePointer<ContextSwitchPrograms> context_programs_;
  AdrenoA2xxContext* current_context_ = nullptr;
  uint32_t next_context_id_ = 0;
  uint32_t switches_without_draw_ = 0;   // A225 PC-cache workaround
  uint32_t context_switches_ = 0;
  IGpuPower* power_ = nullptr;
  uint64_t last_activity_us_ = 0;
  uint32_t idle_downs_ = 0;
  AdrenoA2xxSnapshot snapshot_;
  List<uint32_t> stream_;
  UniquePointer<JobQueue> queue_;
  driver::FenceTimeline timeline_;
  driver::DeferredWork* work_ = nullptr;
  bool interrupt_attached_ = false;
  State state_ = State::Off;
  bool fatal_ = false;
  // The fast routine may read registers (the clocks are on and the window is the GPU's): set at the start of every init, cleared before the GPU is
  // halted for suspend, shutdown or loss. Atomic: the routine reads it on any core.
  bool powered_ = false;
  // Hang check samples.
  uint32_t last_fence_seen_ = 0;
  uint32_t ib_sample_[4] = {};
  uint32_t retries_ = 0;
  uint64_t last_check_us_ = 0;
  uint32_t recoveries_ = 0;
  HangDump hang_;
  InterruptState irq_;
};

}  // namespace hardware::adreno_a2xx
