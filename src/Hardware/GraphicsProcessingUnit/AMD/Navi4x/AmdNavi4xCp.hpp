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

// The command-processor queues of GC 12.0.x (docs/Hardware/AMD/Navi4x.md 7.3.4, 7.4, 10.1, 10.2, 10.4, 10.5, 10.7):
//
// - AmdNavi4xGartBuffer: system memory mapped into consecutive GART pages (VMID 0), the home of every kernel ring, its descriptor,
//   end-of-pipe buffer and test buffers; AmdNavi4xWriteback: the 32 KiB write-back page set of amd_core (read pointers, shadows, fences).
// - The register sequences of 7.3.4 (the KIQ on the MEC, graphics ring 0 through the legacy CP_RB0 interface) and of 7.4 (MES start
//   addresses, enable and disable, the KIQ pipe's queue registers, the version word, the unmapped doorbell, the aggregated doorbells,
//   the stop of the scheduler queue).
// - AmdNavi4xCpRing: one kernel ring (graphics, compute, KIQ or MES) on amd_core's ring and fence sequence. PM4 rings are written with
//   amd_core's PM4 writer for GFX12 and padded to 256 dwords (10.2); MES rings carry 64-dword frames and are padded to 2. The ring test
//   and indirect-buffer test of 10.7, fences (RELEASE_MEM, or the KIQ's WRITE_DATA fence), and the ring's queue descriptor (10.3).
// - AmdNavi4xMes: both MES pipes brought up as 7.4 orders it, with amd_core's MES frames and submission protocol (10.4) on top, and the
//   mapping of kernel rings through ADD_QUEUE (map_legacy_kq) or, without the unified firmware, MAP_QUEUES on the KIQ pipe (10.5).
//
// Locking: the register sequences take the GRBM_GFX_CNTL selection lock (6.1) for the banked writes. A ring is written by one submitter
// at a time (its own mutex); waits for fences run outside it. AmdNavi4xMes is started and stopped by the device's bring-up thread; its
// commands may be sent from any thread (amd_core's MES serializes each pipe).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMqd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUcode.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

enum class CpStatus : uint8_t {
  kOk,
  kBadConfig,     // an input the registers or descriptors cannot hold (size, alignment, index, a descriptor too short)
  kNoMemory,      // system memory, GART pages or write-back slots ran out
  kNotReady,      // not initialized / not started, or already
  kFull,          // the ring has no room for the submission
  kTimeout,       // a poll, a ring test or a fence ran out of time
  kFailed,        // the MES reported a failed command (its error word is in last_error())
  kUnsupported,   // the operation does not exist for this ring kind or firmware
};
const char* cp_status_name(CpStatus status);

// CP_PQ_STATUS is named by 7.3.4 step 8 but missing from the KernelRegisters companion; GC 12.0 segment 0 index 0x1E58 with
// DOORBELL_ENABLE at bit 1 is taken from the reference register headers (see the status file's open gaps).
inline constexpr reg::Reg kCpPqStatus{reg::Block::kGc, 0, 0x1E58};
inline constexpr reg::Field kCpPqStatus_DoorbellEnable{1, 1};

inline constexpr uint32_t kMeGfx = 0, kMeMec = 1, kMeMes = 3;
inline constexpr uint32_t kMesPipeScheduler = 0, kMesPipeKiq = 1;   // kMesPipes (2) and kMesDataBound come from AmdNavi4xUcode.hpp
inline constexpr uint32_t kMesKiqSchedulers = 0xE8;            // 7.4 KIQ step 1: 0x80 | 3 << 5 | 1 << 3 | 0
inline constexpr uint32_t kMesIcacheBound = kMesCodeBound;
inline constexpr uint64_t kMesEnableWaitUs = 50, kMesUnifiedEnableWaitUs = 500;
inline constexpr uint32_t kMesUnmappedDoorbellProcLsb = 0xD;
inline constexpr uint32_t kMesRingRequestDwords = 1024;       // 7.4: "a requested size of 1024" for the generic ring allocator
inline constexpr uint32_t kMesHwRsrc1Version = 0x4B;          // 7.4 scheduler step 3
inline constexpr uint32_t kPm4AlignDwords = 256, kMesAlignDwords = 2;   // 10.2 padding granules
inline constexpr uint32_t kRingTestSeed = 0xCAFEDEAD, kRingTestValue = 0xDEADBEEF;
inline constexpr uint32_t kCpcIntStatusKiqInterrupt = 0x20000000;       // 10.5 KIQ fence interrupt
inline constexpr uint64_t kLegacyRingCntlDelayUs = 1000;                // 7.3.4 graphics ring step 5

// --- memory --------------------------------------------------------------------------------------------------------------------------
class AmdNavi4xGartBuffer {
 public:
  AmdNavi4xGartBuffer(allocators::IAllocator& allocator, AmdNavi4xGart& gart) : allocator_(allocator), gart_(gart) {}
  ~AmdNavi4xGartBuffer() { release(); }
  AmdNavi4xGartBuffer(const AmdNavi4xGartBuffer&) = delete;
  AmdNavi4xGartBuffer& operator=(const AmdNavi4xGartBuffer&) = delete;

  // `bytes` rounded up to whole pages, zeroed, mapped page by page into consecutive GART pages. kNotReady when already allocated,
  // kBadConfig for 0 or more than kMaxPages pages, kNoMemory when the memory or the GART pages run out (nothing is kept then).
  static constexpr uint64_t kMaxPages = 1024;
  [[nodiscard]] CpStatus allocate(uint64_t bytes);
  // GART entries cleared, pages and memory given back.
  void release();

  bool valid() const { return mapped_; }
  uint64_t bytes() const { return memory_.size(); }
  uint64_t gpu_address(uint64_t offset = 0) const { return gpu_ + offset; }
  ByteView view() const { return memory_.view(); }
  // `count` 32-bit words from byte `offset` (4-byte aligned, inside the buffer); empty otherwise.
  ArrayView<uint32_t> words(uint64_t offset, uint64_t count) const;
  // Cache maintenance of a range (clipped to the buffer) for a device that does not snoop.
  void clean(uint64_t offset, uint64_t length) const;
  void invalidate(uint64_t offset, uint64_t length) const;

 private:
  allocators::IAllocator& allocator_;
  AmdNavi4xGart& gart_;
  driver::DmaBuffer memory_;
  uint64_t gpu_ = 0, first_page_ = 0, pages_ = 0;
  bool mapped_ = false;
};

class AmdNavi4xWriteback {
 public:
  AmdNavi4xWriteback(allocators::IAllocator& allocator, AmdNavi4xGart& gart) : allocator_(allocator), buffer_(allocator, gart) {}
  [[nodiscard]] CpStatus initialize();
  // Every ring using the page set must be gone first.
  void shutdown();
  amd_core::AmdCoreWriteback* get() const { return writeback_ ? writeback_.get() : nullptr; }

 private:
  allocators::IAllocator& allocator_;
  AmdNavi4xGartBuffer buffer_;
  UniquePointer<amd_core::AmdCoreWriteback> writeback_;
};

// --- 7.3.4 kernel queues without MES ------------------------------------------------------------------------------------------------
struct KiqHqdConfig {
  uint32_t me = kMeMec, pipe = 0, queue = 0;
  ArrayView<const uint32_t> mqd;        // a built v12_compute_mqd (mqd_compute::kDwords)
  bool doorbell = false;                // the descriptor has a doorbell: the MEC range and CP_PQ_STATUS.DOORBELL_ENABLE
  uint32_t doorbell_index = doorbell::kKiq;   // in 64-bit units (section 4)
  bool virtual_function = false;        // step 2.1
};
// Steps 1 and 2.1-2.8 (RLC_CP_SCHEDULERS, then the queue registers under the queue's selection). kBadConfig with nothing written for a
// short descriptor or a selection out of range; kTimeout when an active queue does not dequeue (the registers before the poll stay).
[[nodiscard]] CpStatus kiq_program_hqd(AmdNavi4xMmio& mmio, GrbmBanks& banks, const KiqHqdConfig& config);

struct LegacyGfxRingConfig {
  uint64_t ring_address = 0;            // 256-byte aligned, 48 bits
  uint32_t ring_bytes = 0;              // a power of two, 32 bytes to 2^66 (RB_BUFSZ = log2(bytes / 8), 6 bits)
  uint64_t rptr_address = 0;            // 4-byte aligned
  uint64_t wptr_shadow_address = 0;     // 4-byte aligned
  bool doorbell = true;
  uint32_t doorbell_index = doorbell::kGfxRing0;   // 64-bit units
  uint32_t hw_contexts = 8;
};
// The CP_RB0_CNTL value of step 3 (kBadConfig for a ring size it cannot hold).
[[nodiscard]] CpStatus legacy_rb_cntl(uint32_t ring_bytes, uint32_t* out);
// Steps 1-9 of "graphics ring 0 without a queue manager". kBadConfig with nothing written for a bad configuration; kTimeout when PFP/ME
// do not go idle after the un-halt (everything else is written).
[[nodiscard]] CpStatus gfx_ring0_program(AmdNavi4xMmio& mmio, GrbmBanks& banks, const LegacyGfxRingConfig& config);

// --- 7.4 MES pipes -------------------------------------------------------------------------------------------------------------------
// CP_MES_CNTL with both pipes inactive, MES_INVALIDATE_ICACHE, both pipe resets and MES_HALT.
void mes_disable(AmdNavi4xMmio& mmio);
// Step 2: CP_MES_PRGRM_CNTR_START / _HI of `pipe` = start >> 2 (low 32 bits, high bits in IP_START). False for a pipe out of range or an
// address whose >> 2 does not fit 62 bits.
[[nodiscard]] bool mes_program_start(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe, uint64_t start);
struct MesEnableConfig {
  uint32_t pipes = kMesPipes;           // 1 (scheduler only) or 2
  bool write_start = true;              // the start addresses written again (direct and backdoor load)
  uint64_t start[kMesPipes] = {};
  bool unified = true;                  // the wait after the enable: 500 us unified, 50 us otherwise
  bool event_log = false;               // CP_MES_MSCRATCH_LO/HI of each pipe = scratch[pipe] (the caller zeroes the log first)
  uint64_t scratch[kMesPipes] = {};
};
// Step 3 for each pipe: select, (scratch), the pipe's reset bit set, start addresses again, CP_MES_CNTL = the active bits of the pipes so
// far with the resets clear; then the wait. False (nothing written) for a bad pipe count or start address.
[[nodiscard]] bool mes_enable(AmdNavi4xMmio& mmio, GrbmBanks& banks, const MesEnableConfig& config);
// Step 4 with `pipe` selected: the KIQ pipe's queue registers from a built v12_compute_mqd. False for a short descriptor.
[[nodiscard]] bool mes_program_hqd(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe, ArrayView<const uint32_t> mqd);
// Step 5: CP_MES_GP3_LO of the pipe (the version word amd_core decodes).
uint32_t mes_version_word(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe);
// Scheduler step 1: CP_UNMAPPED_DOORBELL.PROC_LSB = 0xD, ENABLE = 1.
void mes_set_unmapped_doorbell(AmdNavi4xMmio& mmio);
// Scheduler step 4: CP_MES_DOORBELL_CONTROL1..5 = the aggregated doorbells (dword indexes) of the five priority levels with
// DOORBELL_EN, then CP_HQD_GFX_CONTROL = DB_UPDATED_MSG_EN, under the scheduler pipe's selection. False when a doorbell does not fit.
[[nodiscard]] bool mes_program_aggregated_doorbells(AmdNavi4xMmio& mmio, GrbmBanks& banks, const uint32_t (&doorbells)[5]);
// "To stop the scheduler without unified firmware": pipe 0 dequeued (polled), its doorbell disabled with DOORBELL_HIT pulsed, the
// pointers zeroed. False when the queue does not dequeue (the rest is still written).
[[nodiscard]] bool mes_stop_scheduler_queue(AmdNavi4xMmio& mmio, GrbmBanks& banks);

// --- kernel rings ---------------------------------------------------------------------------------------------------------------------
enum class CpRingKind : uint8_t { kGfx, kCompute, kKiq, kMes };

struct CpRingContext {
  AmdNavi4xMmio* mmio = nullptr;
  amd_core::AmdCoreMmio* core = nullptr;   // amd_core's view of the same register BAR (rings without a doorbell)
  allocators::IAllocator* allocator = nullptr;
  AmdNavi4xGart* gart = nullptr;
  amd_core::AmdCoreWriteback* writeback = nullptr;
  driver::IRegisterSpace* doorbells = nullptr;   // the doorbell BAR (BAR 2)
  bool valid() const { return mmio && core && allocator && gart && writeback && writeback->valid() && doorbells; }
};

class AmdNavi4xCpRing {
 public:
  // The page after the ring: the queue descriptor, the end-of-pipe buffer, the test indirect buffer and the test slot (byte offsets).
  static constexpr uint64_t kMqdOffset = 0x0000, kEopOffset = 0x0800, kIbOffset = 0x1000, kTestSlotOffset = 0x1400;
  static constexpr uint64_t kAuxBytes = 0x2000;
  static constexpr uint32_t kIbDwords = kPm4AlignDwords;   // 10.2: indirect buffers padded like the ring

  AmdNavi4xCpRing(const CpRingContext& context, CpRingKind kind, uint32_t doorbell_index)
      : context_(context), kind_(kind), doorbell_index_(doorbell_index), memory_(*context.allocator, *context.gart) {}
  ~AmdNavi4xCpRing() { shutdown(); }
  AmdNavi4xCpRing(const AmdNavi4xCpRing&) = delete;
  AmdNavi4xCpRing& operator=(const AmdNavi4xCpRing&) = delete;

  // The ring (`dwords`, a power of two from 512 (MES frames: 256) to 2^20) and its page in one GART buffer, amd_core's ring with the write-back
  // slots, and the fence sequence. `mes_frames` false makes a MES-kind ring carry PM4 (the KIQ pipe without the unified firmware).
  [[nodiscard]] CpStatus initialize(uint32_t dwords, bool mes_frames = true);
  void shutdown();
  bool initialized() const { return ring_ ? true : false; }

  // Reserves `max_words` (plus the padding), lets `fill` write with a PM4 writer at the write pointer, pads to 256 dwords and commits
  // (shadow, then the 64-bit doorbell with the pointer in dwords). kFull when the ring has no room for `max_words` (nothing is
  // published), kBadConfig when `fill` wrote more than `max_words` or a packet was refused, kUnsupported on a ring of MES frames.
  template <class Fill>
  [[nodiscard]] CpStatus submit(uint32_t max_words, Fill&& fill) {
    kernel::ScopedMutex guard(lock_);
    uint32_t start = 0, room = 0;
    const CpStatus reserved = reserve(max_words, &start, &room);
    if (reserved != CpStatus::kOk) [[unlikely]] return reserved;
    amd_core::AmdCorePm4Writer writer(ring_->words(), start, room, amd_core::CpGeneration::kGfx12);
    fill(writer);
    return finish(writer, start, max_words);
  }
  // The same, followed by the fence of the next sequence number (RELEASE_MEM, or the KIQ fence), whose number goes to `sequence`. When
  // `fill` is refused the fence alone is still published in its place (the number is taken and also goes to `sequence`), and kBadConfig
  // is returned; a refusal before anything was reserved leaves `sequence` alone. `fill` runs under the ring's lock, so the fence of the
  // job before this one is `fences()->last_emitted() - 1` inside it, whoever else submits on the ring.
  template <class Fill>
  [[nodiscard]] CpStatus submit_fenced(uint32_t max_words, bool interrupt, uint64_t* sequence, Fill&& fill);
  // A fence of the next sequence number (RELEASE_MEM on graphics and compute, the KIQ's WRITE_DATA fence on a KIQ) with or without the
  // end-of-pipe interrupt; `sequence` gets its number.
  [[nodiscard]] CpStatus emit_fence(bool interrupt, uint64_t* sequence);
  [[nodiscard]] CpStatus wait(uint64_t sequence, uint64_t timeout_us = kDeviceTimeoutUs);

  // 10.7: SCRATCH_REG0 = 0xCAFEDEAD, then SET_UCONFIG_REG (the KIQ: WRITE_DATA without address increment) of 0xDEADBEEF, the register
  // polled for the device time-out. A failed test marks the ring not ready.
  [[nodiscard]] CpStatus ring_test();
  // 10.7: the slot set to 0xCAFEDEAD, a 256-dword indirect buffer with WRITE_DATA (memory, write-confirm) of 0xDEADBEEF, a fence;
  // the fence waited for and the slot checked. kUnsupported on the KIQ and MES rings, which take no indirect buffers.
  [[nodiscard]] CpStatus ib_test();

  // 10.3: the ring's descriptor in its page (a compute descriptor for compute, KIQ and MES rings, the graphics one for the graphics
  // ring). The register defaults 10.3 names are read under the queue's selection by the caller and passed in.
  [[nodiscard]] CpStatus build_descriptor(uint32_t doorbell_control_default, uint32_t mes_quantum_default = 0);
  ArrayView<const uint32_t> descriptor() const;
  // 15.4 "after a queue reset": every emitted fence forced complete (the jobs on the ring are lost), the ring cleared, the descriptor
  // restored from the copy build_descriptor() kept, and the queue's pointers (descriptor and write-back slots) set to the driver's
  // current position, so that the queue starts empty when it is mapped again. amd_core's ring cannot rewind its write pointer, so the
  // queue resumes at that position instead of 0 (see the status file). kNotReady without a ring or a built descriptor. The caller has
  // reset the hardware queue first and maps it again afterwards.
  [[nodiscard]] CpStatus restore_after_reset();
  bool descriptor_saved() const { return saved_; }
  // Every emitted fence taken as complete (recovery, 15.4): the waiters are released and the fence memory is set to the last sequence
  // emitted, so that a later job's pipeline sync on the ring (WAIT_REG_MEM on this fence) does not wait for a job that died with the
  // queue.
  void force_completion();
  // Jobs the kernel itself put on the ring outside the CS schedulers (the 3D device's indirect buffers, AmdNavi4xGdRingQueue), counted
  // inside their submit_fenced() fill. The CS ring reads the count inside its own fill: a change means another context ran, so its
  // job switches context.
  void note_kernel_job() { __atomic_fetch_add(&kernel_jobs_, 1, __ATOMIC_RELAXED); }
  uint64_t kernel_jobs() const { return __atomic_load_n(&kernel_jobs_, __ATOMIC_RELAXED); }

  CpRingKind kind() const { return kind_; }
  uint32_t doorbell_index() const { return doorbell_index_; }
  uint32_t doorbell_dword() const { return doorbell::dword_index(doorbell_index_); }
  uint64_t gpu_address() const { return memory_.gpu_address(); }
  uint32_t dwords() const { return dwords_; }
  uint64_t aux_gpu(uint64_t offset) const { return memory_.gpu_address(ring_bytes() + offset); }
  uint64_t mqd_address() const { return aux_gpu(kMqdOffset); }
  uint64_t eop_address() const { return aux_gpu(kEopOffset); }
  uint64_t rptr_address() const { return ring_ ? ring_->slot_address(ring_->rptr_slot()) : 0; }
  uint64_t wptr_address() const { return ring_ ? ring_->slot_address(ring_->wptr_slot()) : 0; }
  uint64_t fence_address() const { return ring_ ? ring_->slot_address(ring_->fence_slot()) : 0; }
  amd_core::AmdCoreRing* ring() const { return ring_ ? ring_.get() : nullptr; }
  amd_core::AmdCoreFences* fences() const { return fences_ ? fences_.get() : nullptr; }
  ArrayView<uint32_t> ring_words() const;
  ByteView aux() const;

 private:
  uint64_t ring_bytes() const { return uint64_t{dwords_} * 4; }
  bool pm4() const { return kind_ != CpRingKind::kMes || !mes_frames_; }
  // Reserves `max_words` and the padding that follows them to the 256-dword granule (the lock held); `room` is both together.
  [[nodiscard]] CpStatus reserve(uint32_t max_words, uint32_t* start, uint32_t* room);
  // Writes the padding NOPs, cleans the packets for the device and commits; kBadConfig (nothing published) when the writer failed or
  // wrote more than `max_words`.
  [[nodiscard]] CpStatus finish(amd_core::AmdCorePm4Writer& writer, uint32_t start, uint32_t max_words);
  uint32_t load_slot() const;
  void store_slot(uint32_t value);
  void force_completion_locked();   // force_completion() with the lock held

  CpRingContext context_;
  CpRingKind kind_;
  uint32_t doorbell_index_;
  AmdNavi4xGartBuffer memory_;
  UniquePointer<amd_core::AmdCoreRing> ring_;
  UniquePointer<amd_core::AmdCoreFences> fences_;
  kernel::Mutex lock_;
  uint32_t dwords_ = 0;
  bool mes_frames_ = true;
  bool saved_ = false;
  uint64_t kernel_jobs_ = 0;
  // The descriptor as first built (10.3, 15.5: restored rather than rebuilt after a reset or a resume). Cold: read only on recovery.
  uint32_t saved_descriptor_[mqd_compute::kDwords] = {};
  static_assert(mqd_compute::kDwords == mqd_gfx::kDwords, "one saved copy holds either descriptor");
};

template <class Fill>
inline CpStatus AmdNavi4xCpRing::submit_fenced(uint32_t max_words, bool interrupt, uint64_t* sequence, Fill&& fill) {
  // RELEASE_MEM takes 8 dwords; the KIQ fence is a WRITE_DATA to memory (5) and, interrupting, one to CPC_INT_STATUS (5).
  const bool release_mem = kind_ == CpRingKind::kGfx || kind_ == CpRingKind::kCompute;
  const uint32_t fence_words = release_mem ? 8 : 10;
  kernel::ScopedMutex guard(lock_);
  if (max_words > dwords_ / 2) [[unlikely]] return CpStatus::kBadConfig;
  uint32_t start = 0, room = 0;
  const CpStatus reserved = reserve(max_words + fence_words, &start, &room);
  if (reserved != CpStatus::kOk) [[unlikely]] return reserved;
  const Optional<uint64_t> next = fences_->next();
  if (!next) [[unlikely]] {
    ring_->undo();
    return CpStatus::kFull;   // as many fences in flight as the ring has slots for
  }
  const uint64_t number = next.value();
  auto fence = [&](amd_core::AmdCorePm4Writer& w) {
    if (release_mem) {
      w.release_mem(fence_address(), static_cast<uint32_t>(number), interrupt ? amd_core::kFenceFlagInterrupt : 0u);
    } else {
      w.kiq_fence(fence_address(), static_cast<uint32_t>(number), interrupt, context_.mmio->word(reg::kCpcIntStatus));
    }
  };
  amd_core::AmdCorePm4Writer writer(ring_->words(), start, room, amd_core::CpGeneration::kGfx12);
  fill(writer);
  const bool filled = writer.ok() && writer.written() <= max_words;
  if (filled) fence(writer);
  if (filled && writer.ok()) {   // finish() cannot refuse now: the reservation holds the fence and the padding
    const CpStatus status = finish(writer, start, max_words + fence_words);
    if (status == CpStatus::kOk) *sequence = number;
    return status;
  }
  // The packets were refused, but the sequence number is taken: the fence alone goes out in their place, so that the timeline stays
  // whole and later waits do not stall on a number that was never sent.
  amd_core::AmdCorePm4Writer alone(ring_->words(), start, room, amd_core::CpGeneration::kGfx12);
  fence(alone);
  (void)finish(alone, start, max_words + fence_words);
  *sequence = number;
  return CpStatus::kBadConfig;
}

// --- 7.4 / 10.4 MES ----------------------------------------------------------------------------------------------------------------
struct MesStartConfig {
  bool unified = true;                    // the unified MES firmware (one image, KIQ pipe on MES frames)
  uint64_t start[kMesPipes] = {};         // RS64 start addresses (direct or backdoor load; ignored when `program_start` is false)
  bool program_start = true;              // false after a PSP load, where the firmware runs already
  uint32_t aggregated_doorbells[5] = {};  // dword indexes of the five priority-level doorbells (from the MES doorbell page)
  uint32_t first_compute_vmid = 8;        // the VMIDs MES may give user queues: first_compute_vmid..15 on both hubs
  uint32_t kernel_compute_rings = 4;      // kept out of the compute HQD masks
  bool limit_single_process = false;      // process isolation enforced at bring-up
  bool sriov = false, emulation = false;
};

class AmdNavi4xMes {
 public:
  AmdNavi4xMes(const CpRingContext& context, GrbmBanks& banks)
      : context_(context), banks_(banks), kiq_(context, CpRingKind::kMes, doorbell::kMesRing1),
        scheduler_(context, CpRingKind::kMes, doorbell::kMesRing0), pages_(*context.allocator, *context.gart) {}
  ~AmdNavi4xMes() { stop(); }
  AmdNavi4xMes(const AmdNavi4xMes&) = delete;
  AmdNavi4xMes& operator=(const AmdNavi4xMes&) = delete;

  // 7.4 in order: KIQ pipe (steps 1-6), scheduler pipe (steps 1-5). On any failure everything started is stopped again and the cause
  // returned; `failed_step()` names the step.
  [[nodiscard]] CpStatus start(const MesStartConfig& config);
  // Without the unified firmware the scheduler queue is stopped by registers first; then MES is disabled and every buffer given back.
  void stop();
  bool running() const { return running_; }
  const char* failed_step() const { return failed_step_; }

  // 7.3.2 step 7: maps a kernel ring (graphics or compute; its descriptor built) through ADD_QUEUE with map_legacy_kq on the scheduler
  // pipe, or without the unified firmware through MAP_QUEUES on the KIQ pipe.
  [[nodiscard]] CpStatus map_kernel_ring(AmdNavi4xCpRing& ring, uint32_t pipe, uint32_t queue);
  // The reverse: REMOVE_QUEUE with unmap_legacy_queue, or UNMAP_QUEUES (reset) on the KIQ pipe.
  [[nodiscard]] CpStatus unmap_kernel_ring(AmdNavi4xCpRing& ring, uint32_t pipe, uint32_t queue);
  // 15.4 "through MES": the RESET message of 10.4 for a kernel ring (graphics: reset_legacy_gfx with the pipe, queue, descriptor,
  // doorbell, write-pointer address and VMID 0; compute: reset_queue_only with the doorbell). kUnsupported when the scheduler firmware
  // is older than the gate of 8.1 (MES >= 0x8D).
  [[nodiscard]] CpStatus reset_kernel_ring(AmdNavi4xCpRing& ring, uint32_t pipe, uint32_t queue);
  // Liveness (7.4 scheduler step 5).
  [[nodiscard]] CpStatus query_status();

  // The scheduler pipe's commands (amd_core's MES; null until started).
  amd_core::AmdCoreMes* scheduler() const { return scheduler_mes_ ? scheduler_mes_.get() : nullptr; }
  amd_core::AmdCoreMes* kiq() const { return kiq_mes_ ? kiq_mes_.get() : nullptr; }
  // Without the unified firmware: the KIQ pipe's PM4 packets of 10.5 (SET_RESOURCES, MAP/UNMAP_QUEUES, QUERY_STATUS, INVALIDATE_TLBS).
  amd_core::AmdCoreKiq* kiq_packets() const { return kiq_pm4_ ? kiq_pm4_.get() : nullptr; }
  uint32_t version_word(uint32_t pipe) const { return pipe < kMesPipes ? versions_[pipe] : 0; }
  const AmdNavi4xCpRing& ring(uint32_t pipe) const { return pipe == kMesPipeKiq ? kiq_ : scheduler_; }
  // The per-pipe pages: scheduler context, query-status fence, SET_HW_RSRC_1 resource page (4 KiB each, pipe-major).
  static constexpr uint64_t kSchedulerContextPage = 0, kQueryFencePage = 1, kResourcePage = 2, kPagesPerPipe = 3;
  uint64_t page_address(uint32_t pipe, uint64_t page) const { return pages_.gpu_address((pipe * kPagesPerPipe + page) * kGpuPageBytes); }

 private:
  [[nodiscard]] CpStatus fail(const char* step, CpStatus status);
  [[nodiscard]] CpStatus start_pipe_rings();
  [[nodiscard]] CpStatus build_pipe_descriptor(AmdNavi4xCpRing& ring, uint32_t pipe);
  amd_core::MesHwResources resources(uint32_t pipe) const;
  static CpStatus from(amd_core::MesStatus status);
  static CpStatus from(amd_core::KiqStatus status);

  CpRingContext context_;
  GrbmBanks& banks_;
  AmdNavi4xCpRing kiq_, scheduler_;
  AmdNavi4xGartBuffer pages_;
  UniquePointer<amd_core::AmdCoreMes> kiq_mes_, scheduler_mes_;
  UniquePointer<amd_core::AmdCoreKiq> kiq_pm4_;
  MesStartConfig config_;
  uint32_t versions_[kMesPipes] = {};
  const char* failed_step_ = nullptr;
  bool running_ = false, enabled_ = false;
};

}  // namespace hardware::amd_navi4x
