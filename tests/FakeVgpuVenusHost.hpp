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

// A Venus host for tests/FakeVgpuDevice.hpp, written from docs/Hardware/Virtual/VirtioGpu.md section 10 "Venus (capset 4)" (the ring layout
// and protocol steps 1-9 as the host sees them) and VirtioGpu.Venus.md ("Stream framing", "Encoding rules", the Venus commands, "Ring checks
// and host error handling"), not from the unit's code. Every command type and field offset below is written from the companion's tables.
//
// It attaches to the device model's assumption-16 hooks and to the test clock:
//  - SUBMIT_3D streams of a capset-4 context are decoded command by command: vkCreateRingMESA (with checks 2-6 and its pNext chain),
//    vkDestroyRingMESA, vkNotifyRingMESA, vkWriteRingExtraMESA, vkSubmitVirtqueueSeqnoMESA, vkWaitRingSeqnoMESA (an unsatisfiable wait sets
//    FATAL), and a vkAllocateMemory whose VkMemoryAllocateInfo has an empty pNext (its memory ID becomes an allocation of the context, so the
//    following CREATE_BLOB with that blob_id is accepted). Anything else, or a decode failure, makes the context fatal.
//  - The "host thread" runs every `period` microseconds of the test clock (FakeDriverTime::at): each ring's commands between head and tail
//    are copied out (wrapping), decoded, and head stored after each one. In a ring the host runs vkSetReplyCommandStreamMESA,
//    vkSeekReplyCommandStreamMESA, vkExecuteCommandStreamsMESA (the named blobs are decoded the same way), vkWaitVirtqueueSeqnoMESA (the ring
//    stalls until the matching vkSubmitVirtqueueSeqnoMESA), vkEnumerateInstanceVersion, vkDeviceWaitIdle, vkQueueSubmit with no submits,
//    vkGetMemoryResourcePropertiesMESA, vkCopyImageToMemoryMESA and vkCopyMemoryToImageMESA, writing replies where GENERATE_REPLY asks.
//    The SUBMIT_3D-only commands, unknown types and decode failures inside a ring set FATAL in status and stop the ring.
//  - After `idle_after_us` with no new tail the ring sets IDLE and sleeps until vkNotifyRingMESA. With a monitor the host sets ALIVE on every
//    run (unless `monitor_dead`).
// Everything the guest does that the protocol forbids is recorded in violations(); what makes the context fatal is in fatal_reasons().
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeVgpuDevice.hpp"

namespace drivertest {

class FakeVgpuVenusHost {
 public:
  // Companion values (VirtioGpu.Venus.md, "Command types" and "Venus structures").
  static constexpr uint32_t kQueueSubmit = 18, kDeviceWaitIdle = 20, kAllocateMemory = 21, kEnumerateInstanceVersion = 137;
  static constexpr uint32_t kSetReply = 178, kSeekReply = 179, kExecuteStreams = 180, kCreateRing = 188, kDestroyRing = 189, kNotifyRing = 190,
                            kWriteRingExtra = 191, kGetMemoryResourceProperties = 192, kSubmitVirtqueueSeqno = 251, kWaitVirtqueueSeqno = 252,
                            kWaitRingSeqno = 253, kCopyImageToMemory = 297, kCopyMemoryToImage = 298;
  static constexpr int32_t kRingCreateInfo = 1000384000, kMemoryResourceProperties = 1000384001, kAllocationSize = 1000384003,
                           kRingMonitor = 1000384006, kRingPriority = 1000384007, kCopyImageToMemoryInfo = 1000384008,
                           kMemoryToImageCopy = 1000384009, kCopyMemoryToImageInfo = 1000384010;
  static constexpr uint32_t kIdle = 1, kFatal = 2, kAlive = 4;
  static constexpr uint32_t kApiVersion = 0x00403000;

  struct Ring {
    uint64_t id = 0;
    uint32_t resource = 0;
    uint64_t offset = 0, size = 0, idle_ns = 0, head = 0, tail = 0, status = 0, buffer = 0, buffer_size = 0, extra = 0, extra_size = 0;
    uint32_t monitor_us = 0;
    bool has_priority = false;
    int32_t priority = 0;
    bool idle = false, stopped = false;
    uint64_t idle_since_us = 0;
    uint32_t last_tail = 0;
    uint64_t virtqueue_seqno = 0;        // the last vkSubmitVirtqueueSeqnoMESA
    uint32_t reply_resource = 0;
    uint64_t reply_offset = 0, reply_size = 0, reply_position = 0;
    uint32_t notifies = 0;
  };

  FakeVgpuVenusHost(FakeVgpuDevice& device, FakeDriverTime& time, uint64_t period_us = 100) : device_(device), time_(time), period_(period_us) {
    device.on_submit = [this](uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>& allocations) {
      submit(ctx, capset, s, allocations);
    };
    arm();
  }
  ~FakeVgpuVenusHost() {
    *alive_ = false;
    device_.on_submit = nullptr;
  }

  // Knobs.
  // (Threaded tests: set the knobs before the threads start. The host state is guarded by one mutex; the rings' memory is shared with the
  // guest without it, as on a real host.)
  bool running = true;                 // false: the host thread does nothing (a host that stalls)
  uint64_t idle_after_us = 2'000;      // no new tail this long: IDLE (0: never)
  bool monitor_dead = false;           // the monitor never sets ALIVE

  // Host-side view (call between guest operations).
  const std::map<uint64_t, Ring>& rings() const { return rings_; }
  const Ring* ring(uint64_t id) const {
    auto it = rings_.find(id);
    return it == rings_.end() ? nullptr : &it->second;
  }
  bool fatal() const { return fatal_; }
  std::vector<std::string> fatal_reasons() const { return fatal_reasons_; }
  std::vector<std::string> violations() const { return violations_; }
  std::vector<uint32_t> executed() const { return executed_; }           // ring commands, in order
  std::vector<uint32_t> submit_commands() const { return submitted_; }   // SUBMIT_3D commands, in order
  std::vector<std::vector<uint8_t>> copies_to_image() const { return copies_; }
  uint32_t ring_count() const { return static_cast<uint32_t>(rings_.size()); }
  // Runs the host thread once now.
  void run() { process(); }
  // Puts a ring to sleep (IDLE) as the idle timeout would.
  void sleep(uint64_t id) {
    auto it = rings_.find(id);
    if (it == rings_.end()) return;
    it->second.idle = true;
    or_status(it->second, kIdle);
  }

 private:
  // ---- a little-endian reader with sticky failure (the host decoder)
  struct Reader {
    const uint8_t* p;
    size_t n, at = 0;
    bool ok = true;
    uint64_t take(size_t bytes) {
      if (!ok || bytes > n - at) {
        ok = false;
        return 0;
      }
      uint64_t v = 0;
      memcpy(&v, p + at, bytes);
      at += bytes;
      return v;
    }
    uint32_t u32() { return static_cast<uint32_t>(take(4)); }
    int32_t i32() { return static_cast<int32_t>(take(4)); }
    uint64_t u64() { return take(8); }
    void skip(size_t bytes) {
      if (!ok || bytes > n - at) ok = false;
      else at += bytes;
    }
  };
  static void put32(std::vector<uint8_t>& v, uint32_t x) {
    const size_t at = v.size();
    v.resize(at + 4);
    memcpy(&v[at], &x, 4);
  }
  static void put64(std::vector<uint8_t>& v, uint64_t x) {
    const size_t at = v.size();
    v.resize(at + 8);
    memcpy(&v[at], &x, 8);
  }

  void arm() {
    std::shared_ptr<bool> alive = alive_;
    time_.at(period_, [this, alive] {
      if (!*alive) return;
      process();
      arm();
    });
  }
  void make_fatal(const std::string& why) {
    fatal_ = true;
    fatal_reasons_.push_back(why);
    for (auto& [id, r] : rings_) {
      r.stopped = true;
      or_status(r, kFatal);
    }
  }
  uint8_t* memory(const Ring& r, uint64_t* size) {
    uint8_t* base = device_.blob_storage_locked(r.resource, size);
    if (!base || r.offset > *size) return nullptr;
    *size -= r.offset;
    return base + r.offset;
  }
  uint32_t word(const Ring& r, uint64_t at) {
    uint64_t size = 0;
    uint8_t* m = memory(r, &size);
    if (!m || at + 4 > size) return 0;
    // The ring's words are shared with the guest: acquire loads and release stores, as the protocol orders them (the commands before the
    // tail, the consumed bytes before head). The words are 4-byte aligned (check 3) in page-aligned memory.
    return __atomic_load_n(reinterpret_cast<uint32_t*>(m + at), __ATOMIC_ACQUIRE);
  }
  void set_word(const Ring& r, uint64_t at, uint32_t v) {
    uint64_t size = 0;
    uint8_t* m = memory(r, &size);
    if (m && at + 4 <= size) __atomic_store_n(reinterpret_cast<uint32_t*>(m + at), v, __ATOMIC_RELEASE);
  }
  uint32_t status_of(const Ring& r) { return word(r, r.status); }
  void set_status(const Ring& r, uint32_t v) { set_word(r, r.status, v); }
  void or_status(const Ring& r, uint32_t bits) {
    uint64_t size = 0;
    uint8_t* m = memory(r, &size);
    if (m && r.status + 4 <= size) __atomic_fetch_or(reinterpret_cast<uint32_t*>(m + r.status), bits, __ATOMIC_ACQ_REL);
  }
  void clear_status(const Ring& r, uint32_t bits) {
    uint64_t size = 0;
    uint8_t* m = memory(r, &size);
    if (m && r.status + 4 <= size) __atomic_fetch_and(reinterpret_cast<uint32_t*>(m + r.status), ~bits, __ATOMIC_ACQ_REL);
  }

  // ---- SUBMIT_3D
  bool parse_ring_chain(Reader& in, Ring& r) {
    const uint64_t n = in.u64();
    if (!in.ok || n > 1) return false;
    if (n == 0) return true;
    const int32_t st = in.i32();
    if (!parse_ring_chain(in, r)) return false;   // nested: the structure's own chain comes before its members
    if (st == kRingMonitor) {
      r.monitor_us = in.u32();
      if (r.monitor_us == 0) return false;   // check 6
    } else if (st == kRingPriority) {
      r.has_priority = true;
      r.priority = in.i32();
    } else {
      return false;
    }
    return in.ok;
  }
  bool create_ring(Reader& in, uint32_t ctx) {
    Ring r;
    r.id = in.u64();
    if (in.u64() != 1 || in.i32() != kRingCreateInfo || !parse_ring_chain(in, r)) return false;
    if (in.u32() != 0) return false;   // flags
    r.resource = in.u32();
    r.offset = in.u64();
    r.size = in.u64();
    r.idle_ns = in.u64();
    r.head = in.u64();
    r.tail = in.u64();
    r.status = in.u64();
    r.buffer = in.u64();
    r.buffer_size = in.u64();
    r.extra = in.u64();
    r.extra_size = in.u64();
    if (!in.ok || rings_.count(r.id)) return false;
    (void)ctx;
    // Check 1 (a host blob with a mapping) and 2.
    uint64_t blob_size = 0;
    if (!device_.blob_storage_locked(r.resource, &blob_size) || r.offset > blob_size || r.size > blob_size - r.offset) return false;
    // Check 3.
    const std::pair<uint64_t, uint64_t> regions[5] = {{r.head, 4}, {r.tail, 4}, {r.status, 4}, {r.buffer, r.buffer_size}, {r.extra, r.extra_size}};
    for (auto [at, bytes] : regions)
      if (at > r.size || bytes > r.size - at || (at % 4) || (bytes % 4)) return false;
    for (int i = 0; i < 5; ++i)
      for (int j = i + 1; j < 5; ++j) {
        auto [a, n] = regions[i];
        auto [b, m] = regions[j];
        if (n && m && a < b + m && b < a + n) return false;
      }
    // Check 4.
    if (r.buffer_size == 0 || (r.buffer_size & (r.buffer_size - 1)) || r.buffer_size > (16u << 20)) return false;
    // Check 5.
    if (word(r, r.head) != 0 || word(r, r.status) != 0) return false;
    r.idle_since_us = time_.now_us();
    rings_[r.id] = r;
    return true;
  }
  void submit(uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>& allocations) {
    if (capset != 4) return;
    std::lock_guard<std::mutex> one_host_thread(host_mutex_);   // (device lock, then this: process() never takes the device lock)
    if (fatal_) {
      violations_.push_back("SUBMIT_3D on a fatal context");
      return;
    }
    Reader in{s.stream.data(), s.stream.size()};
    while (in.ok && in.at < in.n) {
      const uint32_t type = in.u32();
      const uint32_t flags = in.u32();
      if (!in.ok) break;
      submitted_.push_back(type);
      if (flags & ~1u) return make_fatal("unknown command flags");
      switch (type) {
        case kCreateRing:
          if (!create_ring(in, ctx)) return make_fatal("vkCreateRingMESA refused");
          break;
        case kDestroyRing: {
          const uint64_t id = in.u64();
          if (!in.ok || !rings_.erase(id)) return make_fatal("vkDestroyRingMESA of an unknown ring");
          break;
        }
        case kNotifyRing: {
          const uint64_t id = in.u64();
          (void)in.u32();
          const uint32_t nflags = in.u32();
          auto it = rings_.find(id);
          if (!in.ok || it == rings_.end() || nflags != 0) return make_fatal("vkNotifyRingMESA refused");
          ++it->second.notifies;
          if (it->second.idle) {
            it->second.idle = false;
            clear_status(it->second, kIdle);
            it->second.idle_since_us = time_.now_us();
          }
          break;
        }
        case kWriteRingExtra: {
          const uint64_t id = in.u64();
          const uint64_t offset = in.u64();
          const uint32_t value = in.u32();
          auto it = rings_.find(id);
          if (!in.ok || it == rings_.end() || offset > it->second.extra_size || 4 > it->second.extra_size - offset)
            return make_fatal("vkWriteRingExtraMESA refused");
          set_word(it->second, it->second.extra + offset, value);
          break;
        }
        case kSubmitVirtqueueSeqno: {
          const uint64_t id = in.u64();
          const uint64_t seqno = in.u64();
          auto it = rings_.find(id);
          if (!in.ok || it == rings_.end()) return make_fatal("vkSubmitVirtqueueSeqnoMESA of an unknown ring");
          it->second.virtqueue_seqno = seqno;
          break;
        }
        case kWaitRingSeqno: {
          const uint64_t id = in.u64();
          const uint32_t seqno = static_cast<uint32_t>(in.u64());
          auto it = rings_.find(id);
          if (!in.ok || it == rings_.end()) return make_fatal("vkWaitRingSeqnoMESA of an unknown ring");
          process_ring(it->second);   // the host waits for the ring
          Ring& r = it->second;
          const uint32_t head = word(r, r.head), tail = word(r, r.tail);
          const bool passed = static_cast<int32_t>(seqno - head) <= 0;
          if (!passed && static_cast<int32_t>(seqno - tail) > 0) return make_fatal("vkWaitRingSeqnoMESA for a seqno the ring never reached");
          if (!passed) waits_pending_++;
          break;
        }
        case kAllocateMemory: {
          (void)in.u64();   // device
          if (in.u64() != 1 || in.i32() != 5 /* VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO */ || in.u64() != 0) return make_fatal("bad vkAllocateMemory");
          (void)in.u64();   // allocationSize
          (void)in.u32();   // memoryTypeIndex
          if (in.u64() != 0) return make_fatal("bad vkAllocateMemory allocator");
          if (in.u64() != 1) return make_fatal("bad vkAllocateMemory pMemory");
          const uint64_t id = in.u64();
          if (!in.ok || id == 0) return make_fatal("bad vkAllocateMemory id");
          allocations.push_back(id);
          break;
        }
        default:
          return make_fatal("unknown command " + std::to_string(type) + " in SUBMIT_3D");
      }
    }
    if (!in.ok) make_fatal("truncated SUBMIT_3D stream");
  }

  // ---- the host thread
  void process() {
    if (!running) return;
    // One host thread at a time: the clock runs this from whichever test thread waits; a second caller skips the round.
    std::unique_lock<std::mutex> one_host_thread(host_mutex_, std::try_to_lock);
    if (!one_host_thread.owns_lock()) return;
    for (auto& [id, r] : rings_) process_ring(r);
  }
  void reply(Ring& r, const std::vector<uint8_t>& bytes) {
    uint64_t size = 0;
    uint8_t* m = device_.blob_storage_locked(r.reply_resource, &size);
    if (!m || r.reply_offset + r.reply_position + bytes.size() > size || r.reply_position + bytes.size() > r.reply_size) {
      make_fatal("reply does not fit the reply stream");
      return;
    }
    memcpy(m + r.reply_offset + r.reply_position, bytes.data(), bytes.size());
    r.reply_position += bytes.size();
  }
  // One command at in.at; false: fatal (stop); *stall: the ring must wait (not consumed).
  bool run_command(Ring& r, Reader& in, bool* stall) {
    const uint32_t type = in.u32();
    const uint32_t flags = in.u32();
    if (!in.ok || (flags & ~1u)) return false;
    const bool want_reply = flags & 1u;
    std::vector<uint8_t> out;
    switch (type) {
      case kSetReply:
        if (in.u64() != 1) return false;
        r.reply_resource = in.u32();
        r.reply_offset = in.u64();
        r.reply_size = in.u64();
        r.reply_position = 0;
        break;
      case kSeekReply:
        r.reply_position = in.u64();
        break;
      case kExecuteStreams: {
        const uint32_t count = in.u32();
        if (in.u64() != count) return false;
        std::vector<std::tuple<uint32_t, uint64_t, uint64_t>> streams;
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t res = in.u32();
          const uint64_t off = in.u64();
          const uint64_t size = in.u64();
          streams.emplace_back(res, off, size);
        }
        const uint64_t replies = in.u64();
        if (replies != 0 && replies != count) return false;
        for (uint64_t i = 0; i < replies; ++i) (void)in.u64();
        const uint32_t deps = in.u32();
        if (in.u64() != deps) return false;
        for (uint32_t i = 0; i < deps; ++i) (void)in.u64();
        if (in.u32() != 0 || !in.ok) return false;
        for (auto [res, off, size] : streams) {
          uint64_t blob = 0;
          uint8_t* m = device_.blob_storage_locked(res, &blob);
          if (!m || off > blob || size > blob - off) return false;
          std::vector<uint8_t> copy(m + off, m + off + size);
          Reader inner{copy.data(), copy.size()};
          while (inner.at < inner.n) {
            bool inner_stall = false;
            if (!run_command(r, inner, &inner_stall) || inner_stall) return false;
          }
        }
        ++indirect_;
        break;
      }
      case kWaitVirtqueueSeqno: {
        const uint64_t seqno = in.u64();
        if (!in.ok) return false;
        if (r.virtqueue_seqno < seqno) {
          *stall = true;
          return true;
        }
        break;
      }
      case kEnumerateInstanceVersion:
        if (in.u64() != 1) return false;   // pApiVersion: its count only
        if (want_reply) {
          put32(out, type);
          put32(out, 0);
          put64(out, 1);
          put32(out, kApiVersion);
        }
        break;
      case kDeviceWaitIdle:
        handles_.push_back(in.u64());
        if (want_reply) {
          put32(out, type);
          put32(out, 0);
        }
        break;
      case kQueueSubmit:
        (void)in.u64();
        if (in.u32() != 0 || in.u64() != 0) return false;
        (void)in.u64();
        break;
      case kGetMemoryResourceProperties: {
        (void)in.u64();
        const uint32_t res = in.u32();
        if (in.u64() != 1 || in.i32() != kMemoryResourceProperties) return false;
        const uint64_t chained = in.u64();
        if (chained == 1 && (in.i32() != kAllocationSize || in.u64() != 0)) return false;
        if (chained > 1) return false;
        if (want_reply) {
          put32(out, type);
          put32(out, 0);
          put64(out, 1);
          put32(out, static_cast<uint32_t>(kMemoryResourceProperties));
          if (chained) {
            put64(out, 1);
            put32(out, static_cast<uint32_t>(kAllocationSize));
            put64(out, 0);
            put64(out, 0x10000ull + res);
          } else {
            put64(out, 0);
          }
          put32(out, 0x7);
        }
        break;
      }
      case kCopyImageToMemory: {
        (void)in.u64();
        if (in.u64() != 1 || in.i32() != kCopyImageToMemoryInfo || in.u64() != 0) return false;
        in.skip(4 + 8 + 4 + 12 * 4);   // flags, srcImage, layout, the region
        const uint64_t data_size = in.u64();
        if (in.u64() != data_size || !in.ok) return false;
        if (want_reply) {
          put32(out, type);
          put32(out, 0);
          put64(out, data_size);
          for (uint64_t i = 0; i < data_size; ++i) out.push_back(static_cast<uint8_t>(0xA0 + i));
          while (out.size() % 4) out.push_back(0);
        }
        break;
      }
      case kCopyMemoryToImage: {
        (void)in.u64();
        if (in.u64() != 1 || in.i32() != kCopyMemoryToImageInfo || in.u64() != 0) return false;
        in.skip(4 + 8 + 4);
        const uint32_t regions = in.u32();
        if (in.u64() != regions) return false;
        for (uint32_t i = 0; i < regions; ++i) {
          if (in.i32() != kMemoryToImageCopy || in.u64() != 0) return false;
          const uint64_t data_size = in.u64();
          if (in.u64() != data_size || data_size > in.n - in.at) return false;
          copies_.emplace_back(in.p + in.at, in.p + in.at + data_size);
          in.skip((data_size + 3) & ~uint64_t{3});
          in.skip(12 * 4);
        }
        if (want_reply) {
          put32(out, type);
          put32(out, 0);
        }
        break;
      }
      default:
        return false;   // unknown, or accepted only from SUBMIT_3D
    }
    if (!in.ok) return false;
    executed_.push_back(type);
    if (!out.empty()) reply(r, out);
    return !fatal_;
  }
  void process_ring(Ring& r) {
    if (r.stopped || r.idle) return;
    uint64_t size = 0;
    uint8_t* m = memory(r, &size);
    if (!m) return;
    if (r.monitor_us && !monitor_dead) or_status(r, kAlive);
    const uint32_t tail = word(r, r.tail);
    uint32_t head = word(r, r.head);
    if (tail == head) {
      if (tail != r.last_tail) r.idle_since_us = time_.now_us();
      r.last_tail = tail;
      if (idle_after_us && time_.now_us() - r.idle_since_us >= idle_after_us) {
        r.idle = true;
        or_status(r, kIdle);
      }
      return;
    }
    r.last_tail = tail;
    r.idle_since_us = time_.now_us();
    const uint32_t bytes = tail - head;
    if (bytes > r.buffer_size) return make_fatal("tail beyond the buffer");
    // Copied out before decoding (the guest may not change it underneath).
    std::vector<uint8_t> copy(bytes);
    for (uint32_t i = 0; i < bytes; ++i) copy[i] = m[r.buffer + ((head + i) & (r.buffer_size - 1))];
    Reader in{copy.data(), copy.size()};
    while (in.at < in.n) {
      const size_t start = in.at;
      bool stall = false;
      if (!run_command(r, in, &stall)) return make_fatal("decode failure in ring " + std::to_string(r.id));
      if (stall) return;
      head += static_cast<uint32_t>(in.at - start);
      set_word(r, r.head, head);   // after every decoded command
    }
  }

  FakeVgpuDevice& device_;
  FakeDriverTime& time_;
  uint64_t period_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::map<uint64_t, Ring> rings_;
  bool fatal_ = false;
  std::vector<std::string> fatal_reasons_;
  std::vector<std::string> violations_;
  std::vector<uint32_t> executed_;
  std::vector<uint32_t> submitted_;
  std::vector<std::vector<uint8_t>> copies_;
  uint32_t waits_pending_ = 0;
  std::vector<uint64_t> handles_;   // the device handle of every vkDeviceWaitIdle run
  std::mutex host_mutex_;
  uint32_t indirect_ = 0;

 public:
  uint32_t indirect_streams() const { return indirect_; }
  std::vector<uint64_t> wait_idle_handles() const { return handles_; }
  uint32_t waits_pending() const { return waits_pending_; }
};

}  // namespace drivertest
