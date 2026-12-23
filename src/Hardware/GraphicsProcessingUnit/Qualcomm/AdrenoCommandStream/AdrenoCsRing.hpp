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

// The kernel's ring buffer and its per-ring memory block (docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.2, 6, 9.4, 10.1, 10.5).
//
// Ring: a power-of-two circular buffer of dwords. Pointers count dwords from the ring start and wrap at the ring size; one dword is always left free
// so that RPTR == WPTR means empty. Packets are written whole (waiting for space per packet), may wrap around the end, and become visible to the CP
// when commit() has made them reach memory and the caller writes the returned WPTR to the CP (the fenced write is the CP's business: AdrenoCsCp).
//
// memptrs: the 2080-byte block per ring that the CP writes (read pointer shadow, fences, statistics, the page table in use).
//
// Locking: a Ring is not synchronized; the submission path that owns it serializes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_cs {

// --- CP_RB_CNTL (5.2) ---
inline constexpr driver::RegisterField kRbCntlBufSz{0, 6};
inline constexpr driver::RegisterField kRbCntlBlkSz{8, 6};
inline constexpr driver::RegisterField kRbCntlBufSwap{16, 2};
inline constexpr uint32_t kRbCntlPollEn = 1u << 20;    // named only; always left 0
inline constexpr uint32_t kRbCntlNoUpdate = 1u << 27;
inline constexpr uint32_t kRbCntlRptrWrEn = 1u << 31;

inline constexpr uint32_t kRingBytes = 32 * 1024;       // the Linux ring
inline constexpr uint32_t kRingDwords = kRingBytes / 4;
inline constexpr uint32_t kRptrBlockBytes = 32;         // RPTR shadow update block
inline constexpr uint64_t kRingWaitTimeoutUs = 1'000'000;
inline constexpr uint64_t kRingPollIntervalUs = 10;

// CP_RB_CNTL for a ring of `ring_bytes` and an RPTR update block of `block_bytes` (both powers of two, at least 8), with NO_UPDATE unless the hardware
// shadow is used. False for sizes the fields cannot express (BUFSZ and BLKSZ are log2(bytes / 8) in 6 bits).
[[nodiscard]] bool rb_cntl_value(uint32_t ring_bytes, uint32_t block_bytes, bool hardware_shadow, uint32_t* out);

// How the host learns RPTR (5.2, 6, 10.5).
enum class RptrSource : uint8_t {
  Mmio,             // read CP_RB_RPTR (the GPU must be powered)
  HardwareShadow,   // the CP writes RPTR to CP_RB_RPTR_ADDR every block (chips with APRIV)
  WhereAmI,         // the ring asks with CP_WHERE_AM_I before every flush and every 32 IBs (A5xx/A6xx firmware that has it, no APRIV)
};
struct RptrPolicy {
  RptrSource source = RptrSource::Mmio;
  bool no_update = true;      // CP_RB_CNTL.NO_UPDATE
  bool shadow_buffer = false; // a shadow dword exists: CP_RB_RPTR_ADDR is programmed and the dword zeroed
  bool privileged_buffers = false;   // ring, memptrs and the shadow are mapped privileged-only (APRIV, 9.4)
};
// `firmware_where_am_i`: the loaded firmware supports CP_WHERE_AM_I (AdrenoCsFirmware.hpp).
RptrPolicy rptr_policy(Generation generation, bool has_apriv, bool firmware_where_am_i);

// --- memptrs (9.4) ---
inline constexpr uint32_t kMemptrsBytes = 2080;
inline constexpr uint32_t kMemptrsRptr = 0, kMemptrsFence = 4, kMemptrsBvRptr = 8, kMemptrsBvFence = 12, kMemptrsStats = 16;
inline constexpr uint32_t kMemptrsStatsCount = 64, kMemptrsStatBytes = 32;
inline constexpr uint32_t kStatCpCyclesStart = 0, kStatCpCyclesEnd = 8, kStatAlwaysOnStart = 16, kStatAlwaysOnEnd = 24;
inline constexpr uint32_t kMemptrsTtbr0 = 2064, kMemptrsContextId = 2072, kMemptrsPerfcounterFence = 2076;
static_assert(kMemptrsStats + kMemptrsStatsCount * kMemptrsStatBytes == kMemptrsTtbr0);
static_assert(kMemptrsPerfcounterFence + 4 == kMemptrsBytes);

// The byte offset in memptrs of one statistic of submit `seqno` (slot seqno mod 64).
constexpr uint32_t memptrs_stat_offset(uint32_t seqno, uint32_t which) { return kMemptrsStats + (seqno % kMemptrsStatsCount) * kMemptrsStatBytes + which; }

// One ring's memptrs block over the memory the CP writes. Reads are of what the device wrote: invalidate() first on a non-coherent machine.
class Memptrs {
 public:
  Memptrs() = default;
  // False when `block` is not exactly kMemptrsBytes or not 8-byte aligned.
  [[nodiscard]] bool attach(ByteView block, uint64_t gpu_address);
  bool valid() const { return !block_.empty(); }
  uint64_t gpu_address() const { return gpu_address_; }
  uint64_t address_of(uint32_t offset) const { return gpu_address_ + offset; }

  uint32_t rptr() const { return load32(kMemptrsRptr); }
  uint32_t fence() const { return load32(kMemptrsFence); }
  uint32_t bv_rptr() const { return load32(kMemptrsBvRptr); }
  uint32_t bv_fence() const { return load32(kMemptrsBvFence); }
  uint64_t ttbr0() const { return load64(kMemptrsTtbr0); }
  uint32_t context_id() const { return load32(kMemptrsContextId); }
  uint64_t stat(uint32_t seqno, uint32_t which) const { return load64(memptrs_stat_offset(seqno, which)); }
  void set_rptr(uint32_t value) { store32(kMemptrsRptr, value); }
  void set_fence(uint32_t value) { store32(kMemptrsFence, value); }
  void set_bv_rptr(uint32_t value) { store32(kMemptrsBvRptr, value); }
  void set_bv_fence(uint32_t value) { store32(kMemptrsBvFence, value); }
  void set_ttbr0(uint64_t value) { store64(kMemptrsTtbr0, value); }
  void set_context_id(uint32_t value) { store32(kMemptrsContextId, value); }
  // Device-visible: clean after the CPU wrote, invalidate before the CPU reads what the CP wrote.
  void clean() const;
  void invalidate() const;

 private:
  uint32_t load32(uint32_t offset) const;
  uint64_t load64(uint32_t offset) const;
  void store32(uint32_t offset, uint32_t value);
  void store64(uint32_t offset, uint64_t value);
  ByteView block_;
  uint64_t gpu_address_ = 0;
};

// --- Fences (10.5) ---
// Sequence numbers wrap: a is before b when (int32)(a - b) < 0.
constexpr bool fence_before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }
// Has `fence` completed, given the last completed value the CP wrote?
constexpr bool fence_passed(uint32_t completed, uint32_t fence) { return !fence_before(completed, fence); }

// --- The ring ---
// Where the ring reads RPTR from while it waits for space.
class IRptrReader {
 public:
  virtual uint32_t read_rptr() = 0;

 protected:
  ~IRptrReader() = default;
};

enum class RingStatus : uint8_t {
  Ok,
  NoSpace,      // RPTR did not move far enough within the wait (1000 ms): the CP is stuck
  TooLarge,     // the packet is larger than the ring can ever hold (size - 1 dwords)
  BadStream,    // a header in a stream given to write_stream() is not well formed, or a packet runs past its end
  BadRptr,      // the RPTR read back lies outside the ring (a dead GPU reads all-ones)
  NotReady,     // no memory attached
};
const char* ring_status_name(RingStatus status);

class Ring {
 public:
  Ring() = default;
  // `memory` is the ring (its size a power of two of at least 64 bytes, dword aligned), `gpu_address` where the CP sees it.
  [[nodiscard]] bool attach(ByteView memory, uint64_t gpu_address);
  bool ready() const { return !memory_.empty(); }
  uint32_t size_dwords() const { return size_dwords_; }
  uint64_t gpu_address() const { return gpu_address_; }
  ByteView memory() const { return memory_; }

  // Back to an empty ring at the start (initialization step 3 and recovery).
  void reset();
  // The write position (dwords from the start, not yet committed) and the last committed one (what WPTR holds).
  uint32_t write_position() const { return write_; }
  uint32_t committed() const { return committed_; }
  // Free dwords as the document defines them, with `rptr` the CP's read pointer: (RPTR + N - 1 - WPTR) mod N, WPTR being the write position.
  uint32_t free_dwords(uint32_t rptr) const { return (rptr + size_dwords_ - 1 - write_) & (size_dwords_ - 1); }

  // Waits until `dwords` dwords are free, reading RPTR through `rptr` every 10 us for up to `timeout_us`.
  [[nodiscard]] RingStatus reserve(uint32_t dwords, IRptrReader& rptr, driver::ITimeSource& time, uint64_t timeout_us = kRingWaitTimeoutUs);
  // Appends one packet (space reserved first). The packet may wrap around the end of the ring.
  [[nodiscard]] RingStatus write_packet(ArrayView<const uint32_t> packet, IRptrReader& rptr, driver::ITimeSource& time,
                                        uint64_t timeout_us = kRingWaitTimeoutUs);
  // Appends a whole stream, packet by packet as the headers of `generation` divide it, reserving space per packet as Linux does.
  [[nodiscard]] RingStatus write_stream(Generation generation, ArrayView<const uint32_t> stream, IRptrReader& rptr, driver::ITimeSource& time,
                                        uint64_t timeout_us = kRingWaitTimeoutUs);
  // Makes everything written since the last commit reach memory (cache clean and a full barrier) and returns the new WPTR to write to the CP:
  // (write position) mod N.
  uint32_t commit();
  // The GPU address of a ring position.
  uint64_t address_of(uint32_t position) const { return gpu_address_ + uint64_t{position & (size_dwords_ - 1)} * 4; }
  // The dword at a ring position (for dumps and tests).
  uint32_t dword_at(uint32_t position) const;

 private:
  void put(uint32_t value);
  ByteView memory_;
  uint64_t gpu_address_ = 0;
  uint32_t size_dwords_ = 0;
  uint32_t write_ = 0;
  uint32_t committed_ = 0;
};

// RPTR from the CP register (5.1), as a dword offset of `cp_registers().rb_rptr`.
class MmioRptrReader final : public IRptrReader {
 public:
  MmioRptrReader(driver::IRegisterSpace& registers, uint32_t rb_rptr) : registers_(registers), rb_rptr_(rb_rptr) {}
  uint32_t read_rptr() override { return registers_.read32(reg_byte(rb_rptr_)); }

 private:
  driver::IRegisterSpace& registers_;
  uint32_t rb_rptr_;
};

// RPTR from the shadow the CP writes (hardware shadow or CP_WHERE_AM_I): memptrs.rptr.
class ShadowRptrReader final : public IRptrReader {
 public:
  explicit ShadowRptrReader(Memptrs& memptrs) : memptrs_(memptrs) {}
  uint32_t read_rptr() override {
    memptrs_.invalidate();
    return memptrs_.rptr();
  }

 private:
  Memptrs& memptrs_;
};

}  // namespace hardware::adreno_cs
