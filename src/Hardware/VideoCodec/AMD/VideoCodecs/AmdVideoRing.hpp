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

// The rings of the AMD video engines as objects (docs/Hardware/AMD/VideoCodecs.md sections 10.1, 10.10, 15.5, 18.6 to 18.8, and
// AmdgpuCore.md 10.6 and 10.10): one AmdVideoRing per hardware ring (UVD / VCN 1-3 decode, VCE, UVD-ENC, VCN encode, VCN 4+ unified,
// JPEG 2.0+, JPEG 1.0), owning
//
// - the ring buffer in device memory below 4 GiB (every address rule of 9.1 holds there: UVD's 40 bits, VCE's 4 GiB), a power of two
//   from 256 bytes to 8 MiB, JPEG 1.0 with the 256 extra bytes of its patch area;
// - one 32-bit fence slot in device memory, which every job's fence packet overwrites with the low 32 bits of the job's fence number;
// - a driver::FenceTimeline: a job is "fence n" of its ring; process_fences() (the thread half of the ring's interrupt, or a poll when
//   there is no interrupt) signals every job whose sequence the slot has passed;
// - the jobs in flight (at most kMaxInFlight), kept so that hang recovery can fail the guilty one and emit the others again.
//
// Where the pointers live is an AmdVideoRingPort: a register pair, a doorbell, or the VCN 1.0 / 2.0 / 2.5 / 3.0 decode ring whose engine
// object writes the DPG shadows (UVD_SCRATCH2, fw_shared rb) with the pointer. Write pointers are dword offsets inside the ring; every
// submission is padded with the ring's NOP to its alignment (10.1) before the pointer moves.
//
// A submission is framed as the reference driver frames it: decode on VCN (packet start, VM flush, IB, fence + trap, packet end); decode
// on UVD (VM flush, IB, fence + trap); VCE (IB or IB_VM, fence + trap + END); UVD-ENC (UPDATE_PTB / FLUSH_TLB, IB_VM, fence + trap); VCN
// encode and unified (VM flush, IB, fence + trap); JPEG (submission start, VM flush, IB, fence + trap, submission end).
//
// Locks: one kernel::Mutex per ring (`mutex_`) for the write pointer, the in-flight jobs and the buffer contents; the FenceTimeline's own
// mutex is taken inside it (signal) and never the other way round. AmdVideoRingUse::begin_use() is called before `mutex_` is taken and
// end_use() after it is released, so a power manager may lock its own mutex there and read any ring's lock-free counters.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg10Ring.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

class AmdVideoVcn;
class AmdVideoVcn25;
struct AmdVideoVcn25Config;

// The packet language of a ring.
enum class RingFlavor : uint8_t {
  Decode,      // UVD 3.1-7.x and VCN 1.0-3.x decode: PACKET0 (DecodeRingRegs.vcn_commands selects the VCN commands and packet start/end)
  Vce,         // VCE 1.0-3.x physical mode: IB, FENCE + TRAP + END
  VceVm,       // VCE 3.x VM mode (UPDATE_PTB / FLUSH_TLB) and VCE 4.x (register-write flush): IB_VM, FENCE + TRAP + END
  UvdEncode,   // UVD-ENC of UVD 6.x / 7.x: IB_VM, FENCE + TRAP; UVD 6 flushes with UPDATE_PTB / FLUSH_TLB, UVD 7 with register writes
  VcnEncode,   // VCN 1.0-3.x encode and the VCN 4+ unified ring: IB (vmid), FENCE + TRAP
  Jpeg,        // JPEG 2.0 to 5.3 (JpegRingRegs)
  Jpeg10,      // JPEG 1.0 (Raven), absolute registers and the patch area
};

enum class RingStatus : uint8_t {
  Ok,
  BadConfig,       // the setup or the job cannot be expressed (size, alignment, VMID, a packet the flavor lacks): nothing was written
  NoMemory,        // the ring or fence memory could not be allocated
  NotReady,        // no port attached (the engine is not started), or the ring was stopped for recovery
  Full,            // no room: kMaxInFlight jobs are in flight or the hardware has not read far enough; wait for the oldest fence
  RegisterFault,   // a pointer register could not be read or written
  PowerFailed,     // the ring's AmdVideoRingUse could not power the engine up (or pause DPG) for the submission
  TestFailed,      // a ring test or IB test did not see its result in time
};
const char* ring_status_name(RingStatus status);

// Where a ring's pointers are read and written. read_rptr() answers the hardware read pointer in dwords, all-ones when it cannot be read.
class AmdVideoRingPort {
 public:
  virtual uint32_t read_rptr() = 0;
  // The write pointer in dwords (already reduced to the ring). False: the write could not be made (nothing moved).
  [[nodiscard]] virtual bool write_wptr(uint32_t wptr) = 0;

 protected:
  AmdVideoRingPort() = default;
  ~AmdVideoRingPort() = default;
};

// The pointer registers of 10.1 (UVD_RBC_RB_RPTR/WPTR, UVD_RB_RPTR/WPTR(2,3,4), VCE_RB_RPTR/WPTR(2,3), UVD_JRBC_RB_RPTR/WPTR).
class AmdVideoRegisterPort final : public AmdVideoRingPort {
 public:
  AmdVideoRegisterPort(AmdVideoRegisters& regs, reg::Reg rptr, reg::Reg wptr) : regs_(regs), rptr_(rptr), wptr_(wptr) {}
  uint32_t read_rptr() override;
  [[nodiscard]] bool write_wptr(uint32_t wptr) override;

 private:
  AmdVideoRegisters& regs_;
  reg::Reg rptr_, wptr_;
};

// A doorbell ring (4.2: VCN 2.0 and later): the read pointer from its register, the write pointer as one 32-bit doorbell write to the
// index of the catalog's doorbell table.
class AmdVideoDoorbellPort final : public AmdVideoRingPort {
 public:
  AmdVideoDoorbellPort(AmdVideoRegisters& regs, reg::Reg rptr, AmdVideoDoorbells& doorbells, uint32_t index)
      : regs_(regs), rptr_(rptr), doorbells_(doorbells), index_(index) {}
  uint32_t read_rptr() override;
  [[nodiscard]] bool write_wptr(uint32_t wptr) override;

 private:
  AmdVideoRegisters& regs_;
  reg::Reg rptr_;
  AmdVideoDoorbells& doorbells_;
  uint32_t index_;
};

// The VCN 1.0 / 2.0 decode ring: AmdVideoVcn::set_decode_wptr writes UVD_SCRATCH2 = wptr | 0x80000000 first when DPG is on (quirk 18).
class AmdVideoVcnDecodePort final : public AmdVideoRingPort {
 public:
  AmdVideoVcnDecodePort(AmdVideoRegisters& regs, reg::Reg rptr, AmdVideoVcn& vcn, VcnModel model)
      : regs_(regs), rptr_(rptr), vcn_(vcn), model_(model) {}
  uint32_t read_rptr() override;
  [[nodiscard]] bool write_wptr(uint32_t wptr) override;

 private:
  AmdVideoRegisters& regs_;
  reg::Reg rptr_;
  AmdVideoVcn& vcn_;
  VcnModel model_;
};

// The VCN 2.5 / 2.6 / 3.0 decode ring of one instance: AmdVideoVcn25::set_decode_wptr (3.0 in DPG: fw_shared rb.wptr and UVD_SCRATCH2
// first). `config` must outlive the port.
class AmdVideoVcn25DecodePort final : public AmdVideoRingPort {
 public:
  AmdVideoVcn25DecodePort(AmdVideoRegisters& regs, reg::Reg rptr, AmdVideoVcn25& vcn, const AmdVideoVcn25Config& config)
      : regs_(regs), rptr_(rptr), vcn_(vcn), config_(config) {}
  uint32_t read_rptr() override;
  [[nodiscard]] bool write_wptr(uint32_t wptr) override;

 private:
  AmdVideoRegisters& regs_;
  reg::Reg rptr_;
  AmdVideoVcn25& vcn_;
  const AmdVideoVcn25Config& config_;
};

// Told about every submission (the power manager of R3, AmdVideoPower.hpp). begin_use() runs before the ring writes anything and may
// power the engine up or change its DPG pause; a failure refuses the submission. end_use() follows every begin_use(), also a refused one.
class AmdVideoRingUse {
 public:
  [[nodiscard]] virtual bool begin_use(RingKind kind) = 0;
  virtual void end_use(RingKind kind) = 0;

 protected:
  AmdVideoRingUse() = default;
  ~AmdVideoRingUse() = default;
};

struct AmdVideoRingSetup {
  RingFlavor flavor = RingFlavor::Decode;
  RingKind kind = RingKind::Decode;   // what the interrupt routing and the power manager call this ring
  uint32_t ring_bytes = 4096;         // a power of two, 256 bytes to 8 MiB (ring_order)
  bool vce4 = false;                  // VCE 4.x: 64-dword alignment, register-write codes 0x109 / 0x10a
  bool uvd_encode_ptb = false;        // UvdEncode on UVD 6.x: the VM flush is UPDATE_PTB / FLUSH_TLB (UVD 7: register writes)
  DecodeRingRegs decode;              // Decode
  JpegRingRegs jpeg;                  // Jpeg
  Jpeg10RingRegs jpeg10;              // Jpeg10
  // Jpeg10: where the patch area goes, in ring dwords (jpeg10_patch_position(0, max_dw, hw_submission)): at most the ring's dwords, so
  // that the 64 dwords fit in the 256 extra bytes.
  uint32_t jpeg10_patch_at = 0;
  // Ring tests (18.6): the register the CPU seeds and reads back (decode: the instance's UVD_SCRATCH9; JPEG: UVD_JPEG_PITCH) and, for
  // the decode ring, the offset its PACKET0 names (decode_scratch9: the internal 0xc01d on VCN 2.0+, the MMIO offset on VCN 1.0 / UVD).
  bool has_test_register = false;
  reg::Reg test_register{};
  uint32_t test_packet_reg = 0;
};

// One IB of a job, and the VM flush that goes before it (the VMID's page directory changed).
struct AmdVideoRingJob {
  uint64_t ib_address = 0;
  uint32_t ib_dwords = 0;
  uint32_t vmid = 0;
  bool flush = false;
  VmHubRegs hub;
  uint64_t page_directory = 0;
};

class AmdVideoRing {
 public:
  static constexpr uint32_t kMaxInFlight = 64;
  static constexpr uint32_t kMaxSubmissionDwords = 192;
  static constexpr uint32_t kJpeg10PatchBytes = 256;
  static constexpr uint64_t kJobTimeoutUs = 2'000'000;        // AmdgpuCore 10.6: the default job timeout of every engine
  static constexpr uint32_t kTestReads = 100'000;             // AmdgpuCore 10.10: ring tests read every 1 us for up to 100 ms
  static constexpr uint64_t kIbTestTimeoutUs = 1'000'000;     // IB test fence wait; 8000 ms on a VF (AmdgpuCore 10.10)
  static constexpr uint64_t kIbTestTimeoutVfUs = 8'000'000;

  AmdVideoRing() = default;
  AmdVideoRing(const AmdVideoRing&) = delete;
  AmdVideoRing& operator=(const AmdVideoRing&) = delete;

  // Allocates the ring and the fence slot and checks the setup (BadConfig: nothing allocated). JPEG 1.0 writes its patch area here.
  [[nodiscard]] RingStatus init(allocators::IAllocator& allocator, const AmdVideoRingSetup& setup);
  // The ring as the engine's start sequence programs it (base, size in bytes, start write pointer).
  uint64_t bus() const { return ring_.bus(); }
  uint32_t bytes() const { return ring_bytes_; }
  uint32_t dwords() const { return ring_bytes_ / 4; }
  uint64_t fence_bus() const { return fence_.bus(); }
  RingKind kind() const { return setup_.kind; }
  RingFlavor flavor() const { return setup_.flavor; }
  // The software write pointer in dwords: the value the engine's start sequence gives as `wptr` after a restart.
  uint32_t wptr() const { return __atomic_load_n(&wptr_, __ATOMIC_ACQUIRE); }

  // After the engine started with this ring at `wptr` (its RPTR and WPTR there): submissions go through `port`. `use` may be null.
  void attach(AmdVideoRingPort* port, AmdVideoRingUse* use);
  // Before the engine is stopped (suspend, recovery, idle power-down): submissions answer NotReady until attach() again. The jobs in
  // flight stay; the write pointer is kept.
  void detach();
  bool attached() const;

  // Emits the job (VM flush, IB, fence, framing), pads, and moves the write pointer. `*fence` is the job's number on the timeline.
  [[nodiscard]] RingStatus submit(const AmdVideoRingJob& job, uint64_t now_us, uint64_t* fence);

  // Reads the fence slot and signals every job it has passed; returns how many finished. From the interrupt's thread half or a poll.
  uint32_t process_fences();
  driver::FenceTimeline& timeline() { return timeline_; }
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us) { return timeline_.wait(fence, timeout_us); }
  // Without an interrupt: process_fences() every `interval_us` until the fence is signalled or `timeout_us` passed.
  [[nodiscard]] driver::FenceStatus poll_wait(uint64_t fence, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us = 1000);
  // Jobs submitted and not yet signalled (lock-free).
  uint64_t outstanding() const { return timeline_.last_created() - timeline_.last_signalled(); }
  // True when the oldest job in flight was submitted kJobTimeoutUs or longer before `now_us` (the scheduler's job timeout).
  bool timed_out(uint64_t now_us);

  // Hang recovery (15.5), with the ring detached and the engine restarted at wptr(): the oldest job in flight (the one the engine hung
  // on) is signalled failed; with `resubmit` the others are emitted again in order with their own fence numbers, otherwise they fail
  // too; the jobs emitted again count their job timeout from `now_us`. Returns the number of jobs failed. The port must be attached
  // again first when resubmitting (NotReady otherwise).
  [[nodiscard]] RingStatus recover(bool resubmit, uint64_t now_us, uint32_t* failed);
  // After a restart of the instance for another ring's hang (15.5: one engine reset affects all its rings): every job in flight is
  // emitted again, none failed. A job that cannot be emitted fails with every job still in flight (`*failed`).
  [[nodiscard]] RingStatus resubmit_pending(uint64_t now_us, uint32_t* failed);
  // Every job in flight signalled failed (device lost, a full GPU reset, a resume that lost the sessions). Returns how many.
  uint32_t abandon_all();
  // The write pointer the next start programs (after a stop the hardware pointers restart there). The jobs in flight are unchanged.
  void set_wptr(uint32_t wptr);

  // 18.6 ring test (attached ring, no other submission in flight on it): decode and JPEG seed test_register with 0xCAFEDEAD through
  // `regs`, emit the test packet and read the register for 100 000 x 1 us; the encode-style rings note the read pointer, emit END and
  // wait for it to move.
  [[nodiscard]] RingStatus ring_test(AmdVideoRegisters& regs, driver::ITimeSource& time);
  // 18.8 IB test: submits the IB (one of AmdVideoTestIbs) and waits for its fence by polling (1000 ms, 8000 ms on a VF).
  [[nodiscard]] RingStatus ib_test(const AmdVideoRingJob& job, driver::ITimeSource& time, bool virtual_function);

  // The ring's dwords as the device sees them (tests and the hang dump).
  ArrayView<const uint32_t> contents() const { return ring_words_; }

 private:
  struct PendingJob {
    uint64_t fence = 0;
    uint64_t submitted_us = 0;
    AmdVideoRingJob job;
  };

  [[nodiscard]] bool emit_job(DwordWriter& w, const AmdVideoRingJob& job, uint32_t sequence) const;
  [[nodiscard]] bool emit_flush(DwordWriter& w, const AmdVideoRingJob& job) const;
  [[nodiscard]] bool emit_fence(DwordWriter& w, uint32_t sequence) const;
  [[nodiscard]] bool pad(DwordWriter& w) const;
  // Copies the staged dwords at the write pointer (wrapping), cleans them, writes the pointer. mutex_ held.
  [[nodiscard]] RingStatus commit_locked(ArrayView<const uint32_t> words);
  [[nodiscard]] RingStatus submit_locked(const AmdVideoRingJob& job, uint64_t fence, uint64_t now_us);
  [[nodiscard]] RingStatus resubmit_locked(bool resubmit, uint64_t now_us, uint32_t* failed);
  uint32_t read_fence_slot() const;
  uint32_t align_mask() const;

  AmdVideoRingSetup setup_;
  driver::DmaBuffer ring_, fence_;
  ArrayView<uint32_t> ring_words_;
  uint32_t ring_bytes_ = 0;

  kernel::Mutex mutex_;
  AmdVideoRingPort* port_ = nullptr;
  AmdVideoRingUse* use_ = nullptr;
  uint32_t wptr_ = 0;
  PendingJob pending_[kMaxInFlight];
  uint32_t pending_head_ = 0, pending_count_ = 0;
  uint32_t staging_[kMaxSubmissionDwords] = {};

  driver::FenceTimeline timeline_;
};

}  // namespace hardware::amd_video
