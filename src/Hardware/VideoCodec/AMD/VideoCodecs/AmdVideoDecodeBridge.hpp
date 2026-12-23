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

// The decode job of the existing VCN decoders, carried to the unit's own rings (docs/Hardware/AMD/VideoCodecs.md sections 10.2, 10.4,
// 10.7, 10.9 and VideoCodecs.DecodeMessages.md, the RDECODE_CMD_* and RDECODE_CMDBUF_FLAGS_* constants).
//
// The H.264, H.265, VP9, AV1, MPEG-2 and VC-1 sessions in VideoCodec/AMD (AmdVcn*Decoder) build their messages themselves and hand every
// picture to an AmdVcn1Ring: the buffers by GPCOM command, written as the VCN 1.0 decode IB (Mesa's UVD 7 / VCN 1.0 register numbers) and
// framed on the VCN 1.0 decode ring. Those files are not the unit's, so they are used unchanged: AmdVideoDecodeBridge is the register space
// and the memory such an AmdVcn1Ring is built on. It is a VCN 1.0 decode ring that exists only for the CPU:
//
// - the ring, the IB and the fence word are CPU memory of the bridge; the GPU addresses AmdVcn1Ring is given are their bus addresses, used
//   only as names;
// - when AmdVcn1Ring moves the write pointer, the bridge reads the new ring words (start, IB, fence, trap, end, padding, exactly as 10.2
//   frames them), reads the IB, takes the buffers out of it (parse_decode_ib) and writes them again in the form of the real engine
//   (write_decode_ib: the GPCOM registers of VCN 1.0, 2.0 or 2.5 / 2.6 / 3.x from the table of 10.4, or the VCN 4+ unified decode package
//   of 10.7) into an IB in DMA memory, submits that IB on the unit's AmdVideoRing of the instance (which frames, pads, flushes, powers up
//   and fences it for that engine), and waits for its fence through the ITimeSource;
// - only when the unit's fence has signalled does the bridge write the sequence number into the fence word AmdVcn1Ring polls. A job the
//   bridge refuses or the engine never finishes writes nothing: AmdVcn1Ring then reports TimedOut and stays wedged, as it does on its own
//   hardware.
//
// AmdVcn1Ring waits for its fence by reading an IClock in a loop that never sleeps, with the deadline taken right after the write-pointer
// write. By then the bridge has already waited for the job (up to AmdVideoRing::kJobTimeoutUs through the ITimeSource), so its clock()
// makes that loop end at once after a failed job: the first read after the failure is the deadline, the second is past any deadline
// (the clock jumps forward by more than the longest wait AmdVcn1Ring can ask for, 2^32 - 1 ms). The clock never goes backwards.
//
// VCN 3.0 and 4.0 run some jobs only on instance 0 (10.9); the bridge is built on instance 0's ring of those versions, and refuses others.
//
// Thread safety: write() (the whole job) runs under the bridge's kernel::Mutex; the counters and the clock are atomics. One AmdVcn1Ring
// per bridge (its write pointer is the bridge's ring state).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1Ring.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodePackage.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

// --- 10.4: the registers a decode IB names (PACKET0 takes the dword: Mesa's byte address >> 2)

struct DecodeIbRegs {
  uint32_t cmd = 0, data0 = 0, data1 = 0, engine_cntl = 0;
  uint32_t data2 = 0;        // write memory only; VCN 1.0 has none (0)
  uint32_t no_op = 0;        // the padding register of the version's decode ring (10.2)
};
// VCN 1.0 (UVD 7 numbers: byte 0x2070C..0x20718), VCN 2.0 (dwords 0x503..0x506, DATA2 0x54C), VCN 2.5, 2.6, 3.x (internal bytes 0x3C,
// 0x40, 0x44, DATA2 0x1A0, ENGINE_CNTL 0x9B4). False for any other version (VCN 4+ takes the unified package, 10.7).
[[nodiscard]] bool decode_ib_regs(VcnModel model, DecodeIbRegs* out);

// The GPCOM buffer commands (RDECODE_CMD_*).
namespace dec_cmd {
inline constexpr uint32_t kMessage = 0x0, kDpb = 0x1, kTarget = 0x2, kFeedback = 0x3, kProbTable = 0x4, kSessionContext = 0x5,
                          kBitstream = 0x100, kItScaling = 0x204, kContext = 0x206, kSubsample = 0x700, kWriteMemory = 0x800;
}

// One decode job as the firmware sees it: its buffers in the order they were named, and whether the engine is started (a decode) or not (a
// message that only creates or destroys a session).
struct DecodeIbBuffer {
  uint32_t command = 0;
  uint64_t address = 0;
};
struct DecodeIbJob {
  static constexpr uint32_t kMaxBuffers = 16;   // every command of the table once, and room to spare
  DecodeIbBuffer buffers[kMaxBuffers];
  uint32_t count = 0;
  bool start = false;
};

enum class DecodeIbError : uint8_t {
  None,
  Malformed,        // a packet other than type 0 with one value, a register the form does not name, a command word with bit 0 set,
                    // ENGINE_CNTL with another value than 1, or anything after the start
  TooManyBuffers,   // more than DecodeIbJob::kMaxBuffers
  UnknownCommand,   // a command outside the table (write memory included: no form here carries its DATA2 value)
  DuplicateBuffer,  // the same command twice (the unified package has one slot per buffer)
  NoMessage,        // no message buffer (Mesa names the session context first on VCN, so the order is not checked)
  TooLong,          // the IB does not fit the output view
  BadAddress,       // a buffer address the target form cannot carry (unified: not a canonical 48-bit address)
};
const char* decode_ib_error_name(DecodeIbError error);

// Reads a decode IB of GPCOM register writes in the numbers of `regs`: DATA0 / DATA1 hold the address, CMD names the buffer (cmd << 1),
// ENGINE_CNTL = 1 starts the engine, NO_OP pairs and type-2 fillers are padding.
[[nodiscard]] DecodeIbError parse_decode_ib(ArrayView<const uint32_t> ib, const DecodeIbRegs& regs, DecodeIbJob* out);

// Writes the job in the form of `model`: VCN 1.0 to 3.x as GPCOM register writes (address low, high, command per buffer, then ENGINE_CNTL =
// 1 for a start) padded with PACKET0(NO_OP), 0 to the 64-byte IB size alignment of 17; VCN 4+ as the unified decode IB of 10.7 (with the
// signature packet when `signature`), each command in its rvcn_decode_buffer_t slot. `*dwords` is the IB's length.
[[nodiscard]] DecodeIbError write_decode_ib(ArrayView<uint32_t> out, VcnModel model, const DecodeIbJob& job, bool signature, uint32_t* dwords);

// The GPCOM form alone, in the numbers of `regs` (any engine of the 10.4 table): address low, high and command per buffer, ENGINE_CNTL = 1
// for a start, PACKET0(NO_OP), 0 pairs to the 64-byte IB size alignment. Commands are not checked against an engine here.
[[nodiscard]] DecodeIbError write_gpcom_decode_ib(ArrayView<uint32_t> out, const DecodeIbRegs& regs, const DecodeIbJob& job, uint32_t* dwords);

// --- helpers shared by the bridges

// The dwords of a bridge's DMA buffer, and the buffer as the MmioRegion an existing ring reads and writes its memory through.
ArrayView<uint32_t> bridge_dwords(const driver::DmaBuffer& buffer);
MmioRegion bridge_region(const driver::DmaBuffer& buffer);

// One IB on the unit's ring: submitted (a full ring is waited on, its earlier fences polled), then its fence polled, all within
// `timeout_us` through the ITimeSource. Refused: `*refused` says why the ring took nothing.
enum class RingJobOutcome : uint8_t { Done, Refused, Timeout, Failed };
[[nodiscard]] RingJobOutcome run_ring_job(AmdVideoRing& ring, driver::ITimeSource& time, const AmdVideoRingJob& job, uint64_t timeout_us,
                                          RingStatus* refused);

// --- the clock of a CPU-side ring

// The IClock a bridge hands to the existing ring it serves (AmdVcn1Ring, AmdUvd6Ring). Those rings wait for their fence by reading an
// IClock in a loop that never sleeps, with the deadline taken right after their write-pointer write. By then the bridge has already
// waited for the job through the ITimeSource, so after a failed job (arm()) this clock makes that loop end at once: the first read after
// arm() is the deadline, the second is past any deadline (the clock jumps forward by more than the longest wait either ring can ask for,
// 2^32 - 1 ms). The clock never goes backwards. Lock-free: the state and the jump are atomics.
class AmdVideoBridgeClock final : public IClock {
 public:
  explicit AmdVideoBridgeClock(driver::ITimeSource& time) : time_(time) {}
  uint64_t now_us() const override;
  const char* name() const override { return "AMD video decode bridge clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  // A job failed: the ring's wait for it is to end at the next two reads.
  void arm() { __atomic_store_n(&state_, kArmed, __ATOMIC_RELEASE); }

  static constexpr uint64_t kJumpUs = (uint64_t{0xFFFFFFFFu} + 1) * 1000;

 private:
  // Idle, Armed (a job failed: the next read is the ring's deadline), Jump (the read after it jumps).
  static constexpr uint32_t kIdle = 0, kArmed = 1, kJump = 2;
  driver::ITimeSource& time_;
  mutable uint32_t state_ = kIdle;
  mutable uint64_t skip_ = 0;
};

// --- the bridge

struct AmdVideoDecodeBridgeConfig {
  VcnModel model = VcnModel::None;   // the engine the jobs run on
  uint32_t instance = 0;             // its VCN instance (0 on VCN 3.0 / 4.0, 10.9)
  AmdVideoRing* ring = nullptr;      // the instance's decode ring (VCN 1-3, flavor Decode) or unified ring (VCN 4+, flavor VcnEncode), attached
  bool signature = false;            // VCN 4+: the unified IB carries the signature packet
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
};

enum class BridgeStatus : uint8_t { Ok, BadConfig, NoMemory };

class AmdVideoDecodeBridge final : public IVcnRegisters {
 public:
  // The registers AmdVcn1Ring writes (VCN 1.0 / Raven: segment 1 at 0x7E00, AmdVcn1Ring's own base).
  static constexpr uint32_t kVcn10Segment1 = 0x7E00;
  static constexpr uint32_t kRptrRegister = kVcn10Segment1 + reg::vcn10::kUvdRbcRbRptr.dword;
  static constexpr uint32_t kWptrRegister = kVcn10Segment1 + reg::vcn10::kUvdRbcRbWptr.dword;
  static constexpr uint32_t kRingDwords = AmdVcn1Ring::kRingDwords;
  static constexpr uint32_t kIbDwords = AmdVcn1Ring::kIndirectBufferBytes / 4;

  explicit AmdVideoDecodeBridge(driver::ITimeSource& time) : time_(time), clock_(time) {}
  AmdVideoDecodeBridge(const AmdVideoDecodeBridge&) = delete;
  AmdVideoDecodeBridge& operator=(const AmdVideoDecodeBridge&) = delete;

  // Allocates the CPU ring, IB and fence word, and the DMA IB the engine reads. BadConfig: a model without a decode path, no ring, a ring of
  // the wrong flavor for the model, an instance other than 0 on VCN 3.0 / 4.0, or a second init.
  [[nodiscard]] BridgeStatus init(allocators::IAllocator& allocator, const AmdVideoDecodeBridgeConfig& config);

  // What AmdVcn1Ring is built on: this register space, clock() and ring_memory().
  const AmdVcn1Ring::Memory& ring_memory() const { return memory_; }
  const IClock& clock() const { return clock_; }

  // IVcnRegisters: the read pointer of the CPU ring (0 for every other register), and the write pointer that runs the job.
  uint32_t read(uint32_t dword) override;
  void write(uint32_t dword, uint32_t value) override;

  uint64_t jobs_done() const { return __atomic_load_n(&done_, __ATOMIC_RELAXED); }
  uint64_t jobs_failed() const { return __atomic_load_n(&failed_, __ATOMIC_RELAXED); }
  // Why the last failed job failed: a refused ring or IB (its DecodeIbError), or the ring's status / the fence.
  enum class Failure : uint8_t { None, RingMalformed, IbRefused, SubmitRefused, Timeout, JobFailed };
  Failure last_failure() const { return static_cast<Failure>(__atomic_load_n(&last_failure_, __ATOMIC_RELAXED)); }
  DecodeIbError last_ib_error() const { return static_cast<DecodeIbError>(__atomic_load_n(&last_ib_error_, __ATOMIC_RELAXED)); }
  RingStatus last_ring_status() const { return static_cast<RingStatus>(__atomic_load_n(&last_ring_status_, __ATOMIC_RELAXED)); }

 private:
  struct RingJob {
    uint64_t ib_address = 0;
    uint32_t ib_dwords = 0;
    uint64_t fence_address = 0;
    uint32_t sequence = 0;
  };
  [[nodiscard]] bool parse_ring(uint32_t from, uint32_t to, RingJob* out) const;
  void run(uint32_t wptr);
  void fail(Failure why);

  driver::ITimeSource& time_;
  AmdVideoBridgeClock clock_;
  AmdVideoDecodeBridgeConfig config_;
  DecodeIbRegs source_regs_;     // the VCN 1.0 numbers AmdVcn1Ring writes in its IB
  DecodeRingRegs ring_regs_;     // and on its ring
  driver::DmaBuffer cpu_ring_, cpu_ib_, cpu_fence_, engine_ib_;
  ArrayView<uint32_t> ring_words_, ib_words_, engine_words_;
  AmdVcn1Ring::Memory memory_;
  bool initialized_ = false;

  kernel::Mutex mutex_;
  uint32_t rptr_ = 0;            // dwords of the CPU ring consumed (mutex_)
  uint64_t done_ = 0, failed_ = 0;
  // The enums above as their underlying bytes (atomics take integers only).
  uint8_t last_failure_ = 0, last_ib_error_ = 0, last_ring_status_ = 0;
};

}  // namespace hardware::amd_video
