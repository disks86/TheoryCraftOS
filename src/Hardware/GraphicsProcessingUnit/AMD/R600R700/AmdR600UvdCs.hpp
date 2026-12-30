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

// Ring 3 (UVD) submissions from user space on an R600/R700 (docs/Hardware/AMD/R600R700.md 13.2 and 17, RadeonKmsCore.md 13.1): the
// stream check of RadeonKmsCore (uvd_cs_check: IB rules, relocations with their sizes and 256 MiB segments, the messages with the
// stream types these chips take and the DPB minimum, the session handles of each client) over this chip's VCPU buffer and its ten
// sessions; the decode clocks raised for the work (VCLK 53300, DCLK 40000) and switched off after 1 s without a UVD fence; and the
// destroy messages for the streams a client leaves open when it closes.
//
// The CS ioctl itself (chunks, buffer lookup, scheduling) is RadeonKmsCore's: after check() returned Ok the caller schedules the
// relocated IB on RingIndex::Uvd.
//
// Threads: check(), close_client() and idle() may come from any thread; the clock state is under one lock (the clock change sleeps,
// so the lock is a kernel::Mutex), the sessions have their own.
//
// Why an interface (as AmdR600UvdBlock.hpp): RadeonKmsCore's AmdRadeonUvdCs.hpp includes AmdRadeonUvd.hpp, which cannot share a
// translation unit with AmdR600Reset.hpp (status file, integration request R3). This header names none of its types; the
// implementation (AmdR600UvdCs.cpp) adapts them, and make_uvd_submissions() builds it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

// 13.1: the firmware of these chips has 10 sessions (no header with the 30-session limit). RadeonKmsCore 13.1: 1 s idle.
inline constexpr uint32_t kUvdSessions = 10;
inline constexpr uint64_t kUvdIdleUs = 1'000'000;

enum class AmdR600UvdCsStatus : uint8_t {
  Ok,
  NotRunning,    // the UVD block is not started (UVD off, suspended): the ring does not work
  ClockFailed,   // the decode clocks could not be set
  Refused,       // the stream check refused the IB (`error` says how: Invalid, NotFound, Fault)
};

// A relocated buffer of the submission (the GEM object, already placed) as the stream check sees it: RadeonKmsCore's
// IAmdRadeonUvdCsBuffers in this unit's terms.
struct AmdR600UvdCsBuffer {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
};
class IAmdR600UvdCsBuffers {
 public:
  // The buffer of relocation number `index`; false: no such buffer (NotFound).
  [[nodiscard]] virtual bool buffer(uint32_t index, AmdR600UvdCsBuffer* out) = 0;
  // Copies out.size() bytes at `offset` of that buffer (the message); false: unreadable (Fault).
  [[nodiscard]] virtual bool read(uint32_t index, uint64_t offset, ByteView out) = 0;

 protected:
  IAmdR600UvdCsBuffers() = default;
  ~IAmdR600UvdCsBuffers() = default;
};

class IAmdR600UvdSubmissions {
 public:
  // One ring-3 IB of `client` (the kernel's copy of the IB chunk, `relocs` the relocation chunk; `has_relocs` whether the submission
  // had one): the decode clocks raised, then checked and relocated in place. Ok: schedule it on RingIndex::Uvd. `*error` is the stream
  // check's answer on Refused.
  [[nodiscard]] virtual AmdR600UvdCsStatus check(ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, bool has_relocs,
                                                 IAmdR600UvdCsBuffers& buffers, uint64_t client, amd_radeon::CsError* error) = 0;
  // The client closed: a destroy message for each handle it holds (with the decode clocks), the handles freed whatever happened.
  // NotStarted when UVD is not started (the handles are freed: the firmware lost its sessions anyway).
  [[nodiscard]] virtual AmdR600UvdStatus close_client(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                                      uint64_t client) = 0;
  // The idle check (from the instance's service thread, or a poll): the clocks go off once no UVD fence has been outstanding for
  // kUvdIdleUs since the last use. Returns whether the clocks are up afterwards.
  virtual bool idle() = 0;
  // The block stopped (suspend, recovery, teardown): the sessions are gone with the firmware state, the clocks are already off. Called
  // by the driver instance while no client call runs (it holds client calls off around power transitions).
  virtual void block_stopped() = 0;
  virtual bool clocks_up() const = 0;
  virtual uint32_t session_count() const = 0;
  // Whether `client` holds `handle`.
  virtual bool holds(uint32_t handle, uint64_t client) const = 0;

 protected:
  IAmdR600UvdSubmissions() = default;
  ~IAmdR600UvdSubmissions() = default;
};

// The submissions of one UVD block. Null when the allocation failed.
[[nodiscard]] UniquePointer<IAmdR600UvdSubmissions> make_uvd_submissions(allocators::IAllocator& allocator, const AmdR600Chip& chip,
                                                                         IAmdR600UvdBlock& block, IAmdR600UvdClocks& clocks,
                                                                         driver::ITimeSource& time);

}  // namespace hardware::amd_r600
