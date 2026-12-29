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

// MSM PERFCNTR_CONFIG on the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoCommandStream.md 17.6; the counters are those of AdrenoA6xx.md 5 and
// AdrenoA6xxPerfCounters.hpp): the device-wide counter state that every render-node file of one GPU shares.
//
// A counter of a group is free, reserved by one or more files for counting inside their own command streams (a configuration without the
// STREAM flag: many files may reserve the same counters, since each programs and samples them within its own submits), or taken by the one
// global sample stream (STREAM flag, perfmon capability). The stream takes its counters from the end of the group (user space allocates from
// the start), programs their selects through the ring and is sampled every period into a power-of-two FIFO that the stream's file descriptor
// reads. The kernel's groups are the counter groups without RBBM, and without CP counter 0 and SP counter 0, which stay with the kernel (CP
// counter 0 counts PERF_CP_ALWAYS_COUNT for every submit's cycle stamps, 10.2): CP offers counters 1-13 and SP 1-23 (status file, "Open gaps":
// these facts come from Linux's counter description, not the hardware document).
//
// The ioctl (configure()), in Linux's order of checks:
//   - flags other than STREAM | UPDATE, groups without a stride, more groups than exist, groups without a pointer: Inval;
//   - STREAM: no perfmon capability Perm; no group, a zero period or a buffer over 128 MiB (bufsz_shift > 27) Inval. Without STREAM, a period
//     or a buffer size is Inval;
//   - STREAM while a stream is open: Busy;
//   - per group (min(group_stride, 32) bytes read, the rest zero): Fault when unreadable; a non-zero pad, a name that is no group, a group
//     named twice, more countables than the group has counters: Inval; STREAM with countables but no pointer, or without STREAM a countables
//     pointer: Inval. More countables than are available (for STREAM: not reserved by any file; without it: not taken by the stream) is TooBig,
//     reported after every group was looked at; with UPDATE each such group's nr_countables is written back with the available count;
//   - STREAM: the countables are read (Fault), then a buffer that cannot hold one sample period (2^bufsz_shift <= 16 + 8 per countable) is
//     Inval; the FIFO is allocated (NoMem) and the file descriptor made through IAdrenoA6xxSync::open_perf_stream. The ioctl's value is the
//     descriptor.
//   - without STREAM: the file's reservation becomes the groups named (any other group is no longer reserved by it). The value is 0.
//
// Samples (17.6): u64 timestamp (the GPU always-on counter, as MSM_PARAM_TIMESTAMP), u32 sequence number (+1 per sample, 0 after a
// discontinuity), u32 zero, then one u64 per countable in the order of the ioctl. A sample is taken only once the CP has run the select
// programming (memptrs.perfcntr_fence equals the stream's select fence, 9.2), and only while the GPU is powered. Each power-up (start, resume,
// recovery) writes the selects again with a new select fence; a power-down or a full FIFO is a discontinuity (the next sample has sequence
// number 0). While the stream exists, the page-table switch keeps the counters (no RBBM_PERFCTR_SRAM_INIT_CMD, 10.4).
//
// Sampling. With a thread (kernel::spawn) the stream's thread waits one period at a time and asks the device for a sample; without one (early
// boot, the host tests' stubs) every read() and readable() takes the sample that is due. A period below 1 us is sampled every microsecond (the
// time source's resolution).
//
// Locking: one kernel::Mutex for the counter state, the reservations and the stream. Lock order: the device's lock (AdrenoA6xxGpu), then this one.
// configure() and release_stream() never call the device while holding it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a6xx {

class AdrenoA6xxPerfcntrs;
class IAdrenoA6xxUserMemory;   // AdrenoA6xxFile.hpp
class IAdrenoA6xxSync;

namespace perfcntr {
inline constexpr uint32_t kFlagStream = 1, kFlagUpdate = 2;
inline constexpr uint32_t kMaxBufferShift = 27;                        // 128 MiB
inline constexpr uint64_t kConfigBytes = 32, kGroupBytes = 32;
inline constexpr uint64_t kSampleHeaderBytes = 16;                     // timestamp, sequence number, zero
inline constexpr uint32_t kKernelGroups = kPerfGroupCount - 1;         // every group but RBBM
inline constexpr adreno_cs::uapi::Err kNoDevice = static_cast<adreno_cs::uapi::Err>(6);    // ENXIO
inline constexpr adreno_cs::uapi::Err kAgain = static_cast<adreno_cs::uapi::Err>(11);      // EAGAIN: nothing to read (non-blocking)
}  // namespace perfcntr

// One counter group as the kernel offers it: the table group and the counters of it that the kernel hands out (first..first+count-1).
struct PerfKernelGroup {
  perf::GroupId id = perf::GroupId::Cp;
  uint8_t first = 0;
  uint8_t count = 0;
};
// The kernel's group `index` (0 .. kKernelGroups-1), or null.
const PerfKernelGroup* perf_kernel_group(uint32_t index);
// The kernel group named `name` (as user space passes it: up to 16 bytes, compared up to the first NUL). Empty when none.
[[nodiscard]] Optional<uint32_t> perf_kernel_group_by_name(ArrayView<const char> name);

// What the counter state needs of the device: implemented by AdrenoA6xxGpu (tests use a model).
class IAdrenoA6xxPerfDevice {
 public:
  // The stream changed: write its select programming to the ring now if the GPU is powered (otherwise the next power-up does).
  virtual void perf_reprogram() = 0;
  // Takes one sample if the GPU is powered: calls AdrenoA6xxPerfcntrs::sample_locked with the device lock held.
  virtual void perf_sample() = 0;
  virtual driver::ITimeSource& perf_time() = 0;

 protected:
  ~IAdrenoA6xxPerfDevice() = default;
};

class AdrenoA6xxPerfcntrs {
 public:
  AdrenoA6xxPerfcntrs(allocators::IAllocator& allocator, IAdrenoA6xxPerfDevice& device);
  AdrenoA6xxPerfcntrs(const AdrenoA6xxPerfcntrs&) = delete;
  AdrenoA6xxPerfcntrs& operator=(const AdrenoA6xxPerfcntrs&) = delete;
  // The stream must have been released (its descriptor closed) before; a stream still open is ended here.
  ~AdrenoA6xxPerfcntrs();

  // The ioctl for the file `context_id` (never 0). `args` is the drm_msm_perfcntr_config the caller copied in (32 bytes); `user` reads and writes
  // what it points to; `sync` makes the stream's descriptor (null: no descriptor can be made, EMFILE as an exhausted descriptor table). `value`:
  // the descriptor for STREAM, otherwise 0.
  [[nodiscard]] adreno_cs::uapi::Err configure(uint32_t context_id, ConstByteView args, bool perfmon_capable, IAdrenoA6xxUserMemory& user,
                                               IAdrenoA6xxSync* sync, int32_t* value);
  // postclose of a file: its reservation goes.
  void release_file(uint32_t context_id);

  // --- the stream's descriptor (the render-node layer's file operations; `stream` is the id open_perf_stream was given) ---
  // read(): up to out.size() bytes of samples, as Linux one contiguous run of the FIFO (a sample may be split across reads). Blocks until there is
  // something unless `nonblock` (then kAgain). Inval for a stream that is not open.
  [[nodiscard]] adreno_cs::uapi::Err stream_read(uint64_t stream, ByteView out, bool nonblock, uint64_t* bytes);
  // poll(): readable when a sample is waiting.
  [[nodiscard]] bool stream_readable(uint64_t stream);
  // release(): ends the stream and frees its counters. Called once no read of the descriptor is in progress (its last reference went).
  void stream_release(uint64_t stream);

  // --- for the device (its lock held) ---
  // A power-up finished: appends the select programming (per group, one type-4 write of its countables to its select registers from the stream's
  // first counter; then CP_MEM_WRITE of a new select fence to memptrs.perfcntr_fence at `fence_address`) to `out`. False (nothing appended) when no
  // stream is open.
  [[nodiscard]] bool emit_selects_locked(List<uint32_t>& out, uint64_t fence_address);
  // The GPU is about to lose power (suspend, recovery, stop): samples stop until the next programming; the next one starts a new sequence.
  void power_lost_locked();
  // One sample: `gpu` the GPU registers, `timestamp` the always-on counter now, `fence` memptrs.perfcntr_fence as the CP wrote it.
  void sample_locked(driver::IRegisterSpace& gpu, uint64_t timestamp, uint32_t fence);
  // While a stream is open the page-table switch keeps the counters (10.4).
  bool keep_counters() const { return __atomic_load_n(&stream_open_, __ATOMIC_ACQUIRE); }

  // --- state, for the tests ---
  uint32_t stream_counters(uint32_t kernel_group) const;     // counters the stream holds in the group
  uint32_t reserved_counters(uint32_t kernel_group) const;   // the largest reservation of any file
  uint32_t sequence() const;                                 // the next sample's sequence number
  uint64_t stream_id() const;                                // 0: none

 private:
  struct Reservation {
    uint32_t context_id = 0;
    uint8_t counters[perfcntr::kKernelGroups] = {};
  };
  // The stream (allocated by configure, freed by release).
  struct Stream {
    Stream(allocators::IAllocator& allocator, AdrenoA6xxPerfcntrs& owner) : owner(owner), fifo(allocator), order(allocator), countables(allocator) {}
    AdrenoA6xxPerfcntrs& owner;      // (the sampling thread's way back)
    uint64_t id = 0;
    ByteBuffer fifo;                 // 2^bufsz_shift bytes
    uint64_t head = 0, tail = 0;     // byte offsets, masked by fifo.size() - 1
    uint64_t period_ns = 0;
    uint64_t period_bytes = 0;       // one sample
    uint64_t next_due_us = 0;        // polled sampling
    uint32_t sel_fence = 0;
    uint32_t seqno = 0;
    List<uint8_t> order;             // kernel group per position of the ioctl
    List<uint32_t> countables;       // in ioctl order, group after group
    uint8_t counters[perfcntr::kKernelGroups] = {};
    kernel::Thread* thread = nullptr;
    kernel::Event stop{false};
    kernel::ConditionVariable readable;
  };

  [[nodiscard]] uint32_t available_locked(uint32_t group, bool stream) const;
  uint64_t fifo_count_locked() const;
  void end_stream(UniquePointer<Stream>& stream);
  void pump_polled();
  static void thread_main(void* context);   // context: the Stream

  allocators::IAllocator& allocator_;
  IAdrenoA6xxPerfDevice& device_;
  mutable kernel::Mutex mutex_;
  List<Reservation> reservations_;
  UniquePointer<Stream> stream_;
  uint64_t next_stream_id_ = 1;
  uint32_t sel_seqno_ = 0;
  bool stream_open_ = false;
};

}  // namespace hardware::adreno_a6xx
