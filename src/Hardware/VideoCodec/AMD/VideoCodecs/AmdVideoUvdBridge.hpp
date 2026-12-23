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

// The decode job of the existing UVD decoders, carried to the unit's UVD decode ring (docs/Hardware/AMD/VideoCodecs.md sections 10.2,
// 10.4 and 11).
//
// The H.264, H.265, MPEG-2, VC-1 and MPEG-4 sessions in VideoCodec/AMD (AmdUvd6*Decoder) build their ruvd_msg messages themselves and
// hand every picture to an AmdUvd6Ring: the buffers by GPCOM command, written as a UVD decode IB in the pre-SOC15 register numbers of the
// 10.4 table (CMD byte 0xEF0C, DATA0 0xEF10, DATA1 0xEF14, ENGINE_CNTL 0xEF18, NO_OP dword 0x3BFF), in the order of section 11 for
// Polaris and later (session context first). Those files are not the unit's and are used unchanged: AmdVideoUvdDecodeBridge is the
// register space and memory such an AmdUvd6Ring is built on, a UVD 6 decode ring that exists only for the CPU, exactly as
// AmdVideoDecodeBridge is for AmdVcn1Ring:
//
// - when AmdUvd6Ring moves the write pointer, the bridge reads the ring words it framed (10.2: IB with VMID 0, fence, trap, NO_OP padding),
//   reads its IB, takes the buffers out of it and writes the job again in the form of the engine:
//   - physical mode (UVD 3.1, 4.2, 5.0, and UVD 6.x before Polaris): the session context buffer is left out (section 11 names it for
//     Polaris and later only; the older firmware keeps session contexts in the VCPU buffer, 9.2), the IB is written in the pre-SOC15
//     numbers and then goes through the unit's 10.4 checker (uvd_check_ib): register whitelist, buffer minimums worked out from the
//     message, the 256 MB segment rules of UVD 3.1 / 4.2, the session handles, and the relocation of every buffer to the address the
//     engine reaches it at (the IIbResolver of the configuration: the work memory);
//   - VM mode (UVD 6.x of Polaris 10/11/12 and VegaM, and UVD 7.x): the IB is passed on as it is, in the pre-SOC15 numbers or, on UVD 7,
//     in the SOC15 numbers of the 10.4 table (CMD byte 0x2070C, DATA0 0x20710, DATA1 0x20714, ENGINE_CNTL 0x20718, NO_OP 0x207FC); the
//     VCN-only commands (probability table, subsample, write memory) are refused;
// - it submits that IB on the unit's AmdVideoRing (the instance's decode ring, which frames, pads and fences it for that UVD version)
//   and waits for its fence through the ITimeSource; only then does it write the sequence number into the fence word AmdUvd6Ring polls.
//   A refused or unfinished job writes nothing, so AmdUvd6Ring reports TimedOut and stays wedged, as it does on its own hardware, and
//   clock() makes its wait end at once (AmdVideoBridgeClock).
//
// AmdUvd6Ring's own ring test (test(): UVD_CONTEXT_ID written through the ring) runs against the bridge's register file: a ring of
// register writes alone is executed by the bridge itself and proves nothing about the engine. The engine's ring test is the unit's
// AmdVideoRing::ring_test, which the family unit runs when it starts the instance; the device does not call AmdUvd6Ring::test().
//
// Thread safety: write() (the whole job) runs under the bridge's kernel::Mutex; the counters and the clock are atomics. One AmdUvd6Ring
// per bridge. The checker's session table has its own lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Mmio.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6Ring.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoChecker.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

// The decode IB numbers of 10.4 for a UVD version: the pre-SOC15 row for UVD 3.1 to 6.x, the UVD 7 / VCN 1.0 row for UVD 7.x (DATA2 0: no
// write memory on UVD). False for any other model.
[[nodiscard]] bool uvd_decode_ib_regs(UvdModel model, DecodeIbRegs* out);

// Whether a chip runs its UVD decode IBs in VM mode (no kernel parse): Polaris 10/11/12 and VegaM, and every UVD 7 chip. The document
// states the chip rule for VCE (8.3) and the Polaris-only session context for UVD (11); the UVD rule is taken to be the same (status
// file, open gaps).
bool uvd_vm_mode(Chip chip);

// An IIbResolver over one window of device memory that is mapped for the CPU as a whole: `gpu_base` .. + `bytes` is what the engine reaches
// (in physical mode the MC address is the device address), `cpu` its CPU mapping. Anything outside the window is unmapped.
class AmdVideoWindowResolver final : public IIbResolver {
 public:
  AmdVideoWindowResolver() = default;
  AmdVideoWindowResolver(uint64_t gpu_base, const MmioRegion& cpu) : gpu_base_(gpu_base), cpu_(cpu) {}
  [[nodiscard]] bool resolve(uint64_t address, IbBuffer* out) override;

 private:
  uint64_t gpu_base_ = 0;
  MmioRegion cpu_;
};

struct AmdVideoUvdBridgeConfig {
  UvdModel model = UvdModel::None;   // UVD 3.1 to 7.x
  bool vm_mode = false;              // uvd_vm_mode(chip); must be true on UVD 7
  AmdVideoRing* ring = nullptr;      // the instance's decode ring (flavor Decode), attached
  // Physical mode only: the checker's view of the engine and the buffers.
  uint64_t vcpu_buffer = 0;          // the VCPU buffer's address (the 256 MB segment rule of UVD 3.1 / 4.2)
  bool context_buffer = false;       // the firmware has the H.264-perf context buffer (8.3)
  uint32_t max_sessions = 10;        // 10 or 40 (8.3)
  IIbResolver* resolver = nullptr;   // where the sessions' buffers are
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
};

class AmdVideoUvdDecodeBridge final : public IVcnRegisters {
 public:
  // The registers AmdUvd6Ring writes and reads (the UVD 6 MMIO dwords).
  static constexpr uint32_t kRptrRegister = reg::uvd60::kUvdRbcRbRptr.dword;
  static constexpr uint32_t kWptrRegister = reg::uvd60::kUvdRbcRbWptr.dword;
  static constexpr uint32_t kContextIdRegister = reg::uvd60::kUvdContextId.dword;
  static constexpr uint32_t kRingDwords = AmdUvd6Ring::kRingDwords;
  static constexpr uint32_t kIbDwords = AmdUvd6Ring::kIndirectBufferBytes / 4;

  explicit AmdVideoUvdDecodeBridge(driver::ITimeSource& time) : time_(time), clock_(time) {}
  AmdVideoUvdDecodeBridge(const AmdVideoUvdDecodeBridge&) = delete;
  AmdVideoUvdDecodeBridge& operator=(const AmdVideoUvdDecodeBridge&) = delete;

  // Allocates the CPU ring, IB and fence word, and the DMA IB the engine reads (below 4 GiB, 64-byte aligned: UVD 3.1 / 4.2 fetch IBs
  // only there). BadConfig: a model without a decode ring, no ring or one of another flavor, UVD 7 outside VM mode, physical mode without
  // a resolver or with a session count other than 10 or 40, a zero timeout, or a second init.
  [[nodiscard]] BridgeStatus init(allocators::IAllocator& allocator, const AmdVideoUvdBridgeConfig& config);

  const AmdUvd6Ring::Memory& ring_memory() const { return memory_; }
  const IClock& clock() const { return clock_; }

  // IVcnRegisters: the read pointer of the CPU ring and UVD_CONTEXT_ID (the bridge's register file); every other register reads 0 and
  // ignores writes (the HDP flush AmdUvd6Ring writes has nothing to flush in CPU memory). The write pointer runs the job.
  uint32_t read(uint32_t dword) override;
  void write(uint32_t dword, uint32_t value) override;

  uint64_t jobs_done() const { return __atomic_load_n(&done_, __ATOMIC_RELAXED); }
  uint64_t jobs_failed() const { return __atomic_load_n(&failed_, __ATOMIC_RELAXED); }
  enum class Failure : uint8_t { None, RingMalformed, IbRefused, CheckRefused, SubmitRefused, Timeout, JobFailed };
  Failure last_failure() const { return static_cast<Failure>(__atomic_load_n(&last_failure_, __ATOMIC_RELAXED)); }
  DecodeIbError last_ib_error() const { return static_cast<DecodeIbError>(__atomic_load_n(&last_ib_error_, __ATOMIC_RELAXED)); }
  CheckStatus last_check_status() const { return static_cast<CheckStatus>(__atomic_load_n(&last_check_, __ATOMIC_RELAXED)); }
  RingStatus last_ring_status() const { return static_cast<RingStatus>(__atomic_load_n(&last_ring_status_, __ATOMIC_RELAXED)); }
  // The last failed job was refused by the bridge itself (its ring words, its IB or the 10.4 checker): nothing of it reached the engine,
  // which is as it was. False after a failure of the engine path (a timeout, a failed fence, the unit's ring refusing the submission).
  bool last_failure_refused() const {
    const Failure f = last_failure();
    return f == Failure::RingMalformed || f == Failure::IbRefused || f == Failure::CheckRefused;
  }
  // Physical mode: frees every handle the checker holds for the bridge's sessions (after their AmdUvd6Ring was wedged by a refusal, the
  // destroy messages of its sessions never reached the checker). Only with no session open.
  void release_sessions() {
    if (sessions_) sessions_->release_owner(kOwner);
  }
  // Physical mode: the UVD sessions the checker holds open.
  uint32_t live_sessions() const { return sessions_ ? sessions_->live() : 0; }

 private:
  // What one write-pointer move asked for: a job (one IB, one fence) or register writes alone.
  struct RingJob {
    bool has_ib = false;
    uint64_t ib_address = 0;
    uint32_t ib_dwords = 0;
    uint64_t fence_address = 0;
    uint32_t sequence = 0;
    bool has_context = false;   // the last UVD_CONTEXT_ID value of a ring of register writes
    uint32_t context = 0;
  };
  [[nodiscard]] bool parse_ring(uint32_t from, uint32_t to, RingJob* out) const;
  [[nodiscard]] DecodeIbError translate(const DecodeIbJob& in, uint32_t* dwords);
  void run(uint32_t wptr);
  void fail(Failure why);

  // The bridge's ownership value in the checker's session table (one process for every session made through this bridge).
  static constexpr uint64_t kOwner = 1;

  driver::ITimeSource& time_;
  AmdVideoBridgeClock clock_;
  AmdVideoUvdBridgeConfig config_;
  DecodeIbRegs source_regs_;     // the pre-SOC15 numbers AmdUvd6Ring writes in its IB
  DecodeIbRegs target_regs_;     // and those of the engine
  DecodeRingRegs ring_regs_;     // the UVD 6 ring numbers AmdUvd6Ring frames with
  UvdCheckConfig check_;
  UniquePointer<UvdSessionTable> sessions_;   // physical mode
  driver::DmaBuffer cpu_ring_, cpu_ib_, cpu_fence_, engine_ib_;
  ArrayView<uint32_t> ring_words_, ib_words_, engine_words_;
  AmdUvd6Ring::Memory memory_;
  bool initialized_ = false;

  kernel::Mutex mutex_;
  uint32_t rptr_ = 0;            // dwords of the CPU ring consumed (mutex_)
  uint32_t context_id_ = 0;      // UVD_CONTEXT_ID of the bridge's register file (mutex_)
  uint64_t done_ = 0, failed_ = 0;
  uint8_t last_failure_ = 0, last_ib_error_ = 0, last_check_ = 0, last_ring_status_ = 0;
};

}  // namespace hardware::amd_video
