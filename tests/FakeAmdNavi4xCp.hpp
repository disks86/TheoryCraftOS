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

// Host tests only: the engines behind the Navi 4x kernel rings (docs/Hardware/AMD/Navi4x.md 10.1, 10.2, 10.4, 10.5).
//
// - FakeNavi4xGartView: GPU (GART) addresses to host memory through the unit's own GART table, so the engines read and write exactly
//   what the device would. An address outside a mapped page, or a range that leaves the page run, is an error.
// - FakeNavi4xCpEngine: a command processor that runs a PM4 ring when its doorbell is written: NOP (both forms), SET_UCONFIG_REG,
//   WRITE_DATA to registers and memory, RELEASE_MEM (32- and 64-bit data), INDIRECT_BUFFER (one level), the job frame of 10.2 (COND_EXEC
//   on its slot, WAIT_REG_MEM on memory or a register and the write-then-wait form, decided at once since the engine runs in order;
//   PFP_SYNC_ME, CONTEXT_CONTROL, ACQUIRE_MEM, RUN_CLEANER_SHADER counted, FRAME_CONTROL recorded) and the KIQ packets MAP_QUEUES / UNMAP_QUEUES (recorded). It writes the read pointer back and checks that every commit ends on the 256-dword granule.
// - FakeNavi4xMesEngine: a MES pipe that takes 64-dword frames, writes each frame's completion value (or, for a chosen opcode, the
//   failure word of 10.4) and records the frames (SET_HW_RSRC(_1), ADD_QUEUE, REMOVE_QUEUE, RESET, MISC, INV_TLBS, QUERY_SCHEDULER_STATUS).
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"

namespace drivertest {

class FakeNavi4xGartView {
 public:
  explicit FakeNavi4xGartView(navi4x::AmdNavi4xMemory& memory) : find_([&memory] { return &memory; }) {}
  // A view of a memory object that exists only later (inside a device's engines): found again on every access.
  explicit FakeNavi4xGartView(std::function<navi4x::AmdNavi4xMemory*()> find) : find_(std::move(find)) {}
  // The host words for `bytes` at GPU address `gpu`, or null (and an error) when any page of it is unmapped or not contiguous.
  uint32_t* map(uint64_t gpu, uint64_t bytes, std::vector<std::string>& errors) {
    navi4x::AmdNavi4xMemory* found = find_();
    if (!found) {
      errors.push_back("no memory controller yet");
      return nullptr;
    }
    navi4x::AmdNavi4xMemory& memory_ = *found;
    const uint64_t start = memory_.plan().mc.gart_start;
    if (gpu < start || bytes == 0 || (gpu & 3) != 0) {
      errors.push_back("address outside the GART");
      return nullptr;
    }
    const uint64_t first = (gpu - start) / 4096, last = (gpu - start + bytes - 1) / 4096;
    const uint64_t base = memory_.gart().entry(first) & navi4x::AmdNavi4xPageFormat::kAddressMask;
    if (base == 0) {
      errors.push_back("unmapped GART page");
      return nullptr;
    }
    for (uint64_t page = first + 1; page <= last; ++page) {
      if ((memory_.gart().entry(page) & navi4x::AmdNavi4xPageFormat::kAddressMask) != base + (page - first) * 4096) {
        errors.push_back("GART range not contiguous");
        return nullptr;
      }
    }
    return reinterpret_cast<uint32_t*>(base + ((gpu - start) & 4095));
  }

 private:
  std::function<navi4x::AmdNavi4xMemory*()> find_;
};

class FakeNavi4xCpEngine {
 public:
  struct Mapped {
    uint32_t control, doorbell, mqd_lo, mqd_hi, wptr_lo, wptr_hi;
  };
  // `ring` gives the ring words and the GPU address of its read-pointer slot (both read when the doorbell rings).
  FakeNavi4xCpEngine(FakeNavi4xGpu& gpu, FakeNavi4xGartView& gart, std::function<ArrayView<uint32_t>()> ring_words,
                     std::function<uint64_t()> rptr_address)
      : gpu_(gpu), gart_(gart), ring_words_(std::move(ring_words)), rptr_address_(std::move(rptr_address)) {}

  bool running = true;
  bool drop_register_writes = false;
  std::vector<std::string> errors;
  std::vector<Mapped> mapped;
  std::vector<uint32_t> unmapped;   // UNMAP_QUEUES control words
  std::vector<uint32_t> opcodes;
  struct Wait {
    bool memory;
    uint64_t target;   // GPU address or register dword
    uint32_t reference, mask;
  };
  std::vector<Wait> waits;
  std::vector<uint32_t> frame_controls;   // FRAME_CONTROL body words
  uint64_t doorbells = 0, last_doorbell = 0, cond_execs = 0, cond_skips = 0, cleaner_runs = 0;
  // 11.x: the 3D device's packets inside an IB (register state and draws are accepted and counted, not rendered).
  uint64_t draws = 0, state_packets = 0;

  void rang(uint64_t wptr) {
    std::lock_guard<std::mutex> guard(mutex_);
    ++doorbells;
    last_doorbell = wptr;
    if ((wptr & 0xFF) != 0) errors.push_back("write pointer not on the 256-dword granule");
    if (!running) return;
    run_to(wptr);
  }
  // Runs what is pending (after the engine was stopped).
  void resume() {
    std::lock_guard<std::mutex> guard(mutex_);
    running = true;
    run_to(last_doorbell);
  }
  uint64_t rptr() const { return rptr_; }
  // The queue was set up again from its start (a new ring after MES was restarted).
  void restart() {
    std::lock_guard<std::mutex> guard(mutex_);
    rptr_ = last_doorbell = 0;
  }
  // The queue was reset and mapped again with its descriptor restored (15.4): it starts, running, at the driver's write pointer; what
  // was on the ring before is gone.
  void skip_to(uint64_t wptr) {
    std::lock_guard<std::mutex> guard(mutex_);
    rptr_ = last_doorbell = wptr;
    running = true;
  }

 private:
  void run_to(uint64_t target) {
    ArrayView<uint32_t> words = ring_words_();
    const uint64_t mask = words.size() - 1;
    while (rptr_ < target) {
      const uint64_t used = run(words, rptr_, mask, true);
      if (used == 0) return;
      rptr_ += used;
    }
    uint32_t* report = gart_.map(rptr_address_(), 8, errors);
    if (report) {
      __atomic_store_n(report, static_cast<uint32_t>(rptr_), __ATOMIC_RELEASE);
      __atomic_store_n(report + 1, static_cast<uint32_t>(rptr_ >> 32), __ATOMIC_RELEASE);
    }
  }
  void write_register(uint32_t dword, uint32_t value) {
    if (!drop_register_writes) gpu_.regs.poke(uint64_t{dword} * 4, value);
  }
  uint64_t run(ArrayView<uint32_t> words, uint64_t at, uint64_t mask, bool in_ring) {
    namespace g10 = hardware::amd_core::packet::pm4_gfx10;
    auto w = [&](uint64_t i) { return words[(at + i) & mask]; };
    const uint32_t header = w(0);
    if ((header >> 30) != 3) {
      errors.push_back("not a type-3 header");
      return 0;
    }
    const uint32_t count = (header >> 16) & 0x3FFF;
    const uint8_t opcode = static_cast<uint8_t>(header >> 8);
    if (opcode == g10::nop::kOpcode && count == 0x3FFF) return 1;
    const uint64_t length = uint64_t{count} + 2;
    opcodes.push_back(opcode);
    switch (opcode) {
      case g10::nop::kOpcode: return length;
      case g10::set_uconfig_reg::kOpcode:
        for (uint32_t i = 0; i + 1 < count + 1; ++i) write_register(g10::set_uconfig_reg::kStart + w(1) + i, w(2 + i));
        return length;
      case g10::write_data::kOpcode: {
        const uint32_t control = w(1), dst = g10::write_data::kDstSel.take(control);
        const uint32_t data = count + 1 - 3;
        if (dst == 0) {
          for (uint32_t i = 0; i < data; ++i) write_register(w(2) + (g10::write_data::kAddrIncr.take(control) ? 0 : i), w(4 + i));
        } else if (dst == 5) {
          uint32_t* target = gart_.map(w(2) | uint64_t{w(3)} << 32, uint64_t{data} * 4, errors);
          if (!target) return 0;
          for (uint32_t i = 0; i < data; ++i) __atomic_store_n(target + i, w(4 + i), __ATOMIC_RELEASE);
        } else {
          errors.push_back("WRITE_DATA destination " + std::to_string(dst));
        }
        return length;
      }
      case g10::release_mem::kOpcode: {
        if (count != 6) errors.push_back("RELEASE_MEM not 7 body dwords");
        const uint32_t data_sel = (w(2) >> g10::release_mem::kDataSelShift) & 7;
        const uint64_t address = w(3) | uint64_t{w(4)} << 32;
        uint32_t* target = gart_.map(address, data_sel == 2 ? 8 : 4, errors);
        if (!target) return 0;
        __atomic_store_n(target, w(5), __ATOMIC_RELEASE);
        if (data_sel == 2) __atomic_store_n(target + 1, w(6), __ATOMIC_RELEASE);
        if (data_sel != 1 && data_sel != 2) errors.push_back("RELEASE_MEM data select");
        return length;
      }
      case g10::indirect_buffer::kOpcode: {
        if (!in_ring) {
          errors.push_back("indirect buffer inside an indirect buffer");
          return 0;
        }
        const uint64_t address = w(1) | uint64_t{w(2)} << 32;
        const uint32_t size = w(3) & 0xFFFFF;
        if ((size & 0xFF) != 0) errors.push_back("indirect buffer not padded to 256 dwords");
        uint32_t* ib = gart_.map(address, uint64_t{size} * 4, errors);
        if (!ib) return 0;
        ArrayView<uint32_t> ib_words(ib, size);
        for (uint64_t i = 0; i < size;) {
          const uint64_t used = run(ib_words, i, ~uint64_t{0}, false);
          if (used == 0) return 0;
          i += used;
        }
        return length;
      }
      case g10::cond_exec::kOpcode: {
        // 10.2: the following exec_count dwords run only while the 32-bit slot reads non-zero.
        if (count != 3) errors.push_back("COND_EXEC not 4 body dwords");
        uint32_t* slot = gart_.map(w(1) | uint64_t{w(2)} << 32, 4, errors);
        if (!slot) return 0;
        const uint32_t skip = w(4) & 0x3FFF;
        if (skip == 0) errors.push_back("COND_EXEC count never patched");
        ++cond_execs;
        if (__atomic_load_n(slot, __ATOMIC_ACQUIRE) != 0) return length;
        ++cond_skips;
        return length + skip;
      }
      case g10::wait_reg_mem::kOpcode: {
        // The engine runs in order, so a wait is decided at once: one that would never end is an error.
        if (count != 5) errors.push_back("WAIT_REG_MEM not 6 body dwords");
        const uint32_t control = w(1);
        const uint32_t function = g10::wait_reg_mem::kFunction.take(control), operation = g10::wait_reg_mem::kOperation.take(control);
        const bool memory = g10::wait_reg_mem::kMemSpace.take(control) == 1;
        const uint32_t reference = w(4), mask = w(5);
        uint32_t value = 0;
        if (operation == 1) {   // write w(2) with the reference, then wait on register w(3)
          write_register(w(2), reference);
          waits.push_back({false, w(3), reference, mask});
          value = static_cast<uint32_t>(gpu_.regs.peek(uint64_t{w(3)} * 4));
        } else if (memory) {
          uint32_t* target = gart_.map(w(2) | uint64_t{w(3)} << 32, 4, errors);
          if (!target) return 0;
          waits.push_back({true, w(2) | uint64_t{w(3)} << 32, reference, mask});
          value = __atomic_load_n(target, __ATOMIC_ACQUIRE);
        } else {
          waits.push_back({false, w(2), reference, mask});
          value = static_cast<uint32_t>(gpu_.regs.peek(uint64_t{w(2)} * 4));
        }
        // The CP compares the masked value with the masked reference (the TLB flush's reference is the whole REQ word).
        const uint32_t v = value & mask, r = reference & mask;
        const bool met = function == 3 ? v == r : function == 5 ? v >= r : function == 0;
        if (!met) errors.push_back("WAIT_REG_MEM never satisfied");
        return length;
      }
      case g10::frame_control::kOpcode:
        frame_controls.push_back(w(1));
        return length;
      case g10::pfp_sync_me::kOpcode:
      case g10::context_control::kOpcode:
      case 0x58:   // ACQUIRE_MEM
        return length;
      case 0x76:   // SET_SH_REG
      case 0x69:   // SET_CONTEXT_REG
      case 0x7A:   // SET_UCONFIG_REG_INDEX
      case 0x2F:   // NUM_INSTANCES
      case 0x26:   // INDEX_BASE
      case 0x13:   // INDEX_BUFFER_SIZE
      case 0x46:   // EVENT_WRITE
        if (in_ring) errors.push_back("3D state packet on the ring itself");
        ++state_packets;
        return length;
      case 0x2D:   // DRAW_INDEX_AUTO
      case 0x27:   // DRAW_INDEX_2
        if (in_ring) errors.push_back("draw on the ring itself");
        ++draws;
        return length;
      case 0xD2:   // RUN_CLEANER_SHADER (10.2): one reserved dword
        if (count != 0 || w(1) != 0) errors.push_back("RUN_CLEANER_SHADER body");
        ++cleaner_runs;
        return length;
      case g10::map_queues::kOpcode:
        mapped.push_back({w(1), w(2), w(3), w(4), w(5), w(6)});
        return length;
      case g10::unmap_queues::kOpcode:
        unmapped.push_back(w(1));
        return length;
      default:
        errors.push_back("unknown opcode " + std::to_string(opcode));
        return 0;
    }
  }

  FakeNavi4xGpu& gpu_;
  FakeNavi4xGartView& gart_;
  std::function<ArrayView<uint32_t>()> ring_words_;
  std::function<uint64_t()> rptr_address_;
  std::mutex mutex_;
  uint64_t rptr_ = 0;
};

class FakeNavi4xMesEngine {
 public:
  struct Frame {
    uint32_t opcode;
    std::vector<uint32_t> words;
  };
  FakeNavi4xMesEngine(FakeNavi4xGartView& gart, std::function<ArrayView<uint32_t>()> ring_words,
                      std::function<uint64_t()> rptr_address)
      : gart_(gart), ring_words_(std::move(ring_words)), rptr_address_(std::move(rptr_address)) {}

  bool running = true;
  uint32_t fail_opcode = 0xFFFFFFFFu;   // this opcode completes with the failure word
  uint32_t fail_word = 0x81000000u | (7u << 0);
  std::vector<std::string> errors;
  std::vector<Frame> frames;            // every frame but the fence QUERY_SCHEDULER_STATUS that follows each command
  // Told of every command frame before it completes (opcode, words); runs under the engine's lock.
  std::function<void(uint32_t, const std::vector<uint32_t>&)> on_frame;

  const hardware::amd_core::mes::MesLayout& layout = hardware::amd_core::mes_layout(hardware::amd_core::MesGeneration::kMes12);

  // The pipe was started again with a new ring (MES stop and start, as on resume): the read pointer and the frame parity start over.
  void restart() {
    std::lock_guard<std::mutex> guard(mutex_);
    rptr_ = executed_ = 0;
  }
  void rang(uint64_t wptr) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!running) return;
    ArrayView<uint32_t> words = ring_words_();
    const uint64_t mask = words.size() - 1;
    while (rptr_ + 64 <= wptr) {
      std::vector<uint32_t> frame(64);
      for (uint32_t i = 0; i < 64; ++i) frame[i] = words[(rptr_ + i) & mask];
      execute(frame);
      rptr_ += 64;
    }
    if (rptr_ != wptr) errors.push_back("write pointer inside a frame");
    uint32_t* report = gart_.map(rptr_address_(), 8, errors);
    if (report) __atomic_store_n(report, static_cast<uint32_t>(rptr_), __ATOMIC_RELEASE);
  }
  // A field of a recorded frame.
  static uint64_t field(const std::vector<uint32_t>& frame, const hardware::amd_core::mes::MesField& f, uint32_t index = 0) {
    const uint32_t byte = f.offset + index * f.size;
    if (f.size == 8) return frame[byte / 4] | uint64_t{frame[byte / 4 + 1]} << 32;
    const uint32_t bits = f.width != 0 ? f.width : 8u * f.size;
    const uint32_t shift = 8 * (byte & 3) + f.lo;
    return (frame[byte / 4] >> shift) & ((uint64_t{1} << bits) - 1);
  }
  std::vector<uint32_t> opcodes() const {
    std::vector<uint32_t> out;
    for (const Frame& f : frames) out.push_back(f.opcode);
    return out;
  }

 private:
  void execute(const std::vector<uint32_t>& frame) {
    const uint32_t header = frame[0];
    const uint32_t opcode = (header >> 4) & 0xFF;
    if ((header & 0xF) != layout.api_type_scheduler || ((header >> 12) & 0xFF) != 64) errors.push_back("bad frame header");
    const hardware::amd_core::mes::MesField* addr = nullptr;
    const hardware::amd_core::mes::MesField* value = nullptr;
    if (opcode == layout.op_set_hw_resources) addr = &layout.set_hw_resources.status_addr, value = &layout.set_hw_resources.status_value;
    else if (opcode == layout.op_set_hw_resources_1) addr = &layout.set_hw_resources_1.status_addr, value = &layout.set_hw_resources_1.status_value;
    else if (opcode == layout.op_add_queue) addr = &layout.add_queue.status_addr, value = &layout.add_queue.status_value;
    else if (opcode == layout.op_remove_queue) addr = &layout.remove_queue.status_addr, value = &layout.remove_queue.status_value;
    else if (opcode == layout.op_query_status) addr = &layout.query_mes_status.status_addr, value = &layout.query_mes_status.status_value;
    else if (opcode == layout.op_reset) addr = &layout.reset.status_addr, value = &layout.reset.status_value;
    // MISC (the firmware's register write and wait of a TLB flush, 9.4) and INV_TLBS (flush by PASID): recorded and completed; the
    // register model's ACK registers already read as acknowledged.
    else if (opcode == layout.op_misc) addr = &layout.misc.status_addr, value = &layout.misc.status_value;
    else if (opcode == layout.op_inv_tlbs) addr = &layout.inv_tlbs.status_addr, value = &layout.inv_tlbs.status_value;
    if (!addr) {
      errors.push_back("unexpected MES opcode " + std::to_string(opcode));
      return;
    }
    const uint64_t address = field(frame, *addr), completion = field(frame, *value);
    // amd_core sends every command followed by a QUERY_SCHEDULER_STATUS whose completion is the ring fence: odd frames are fences.
    const bool fence = (executed_++ & 1) != 0;
    if (fence && opcode != layout.op_query_status) errors.push_back("a command not followed by its fence frame");
    if (!fence) frames.push_back({opcode, frame});
    if (!fence && on_frame) on_frame(opcode, frame);
    uint32_t* target = gart_.map(address, 8, errors);
    if (!target) return;
    if (opcode == fail_opcode && !fence) {
      __atomic_store_n(target, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(target + 1, fail_word | (opcode << 8), __ATOMIC_RELEASE);
      return;
    }
    __atomic_store_n(target, static_cast<uint32_t>(completion), __ATOMIC_RELEASE);
    __atomic_store_n(target + 1, static_cast<uint32_t>(completion >> 32), __ATOMIC_RELEASE);
  }

  FakeNavi4xGartView& gart_;
  std::function<ArrayView<uint32_t>()> ring_words_;
  std::function<uint64_t()> rptr_address_;
  std::mutex mutex_;
  uint64_t rptr_ = 0, executed_ = 0;
};

}  // namespace drivertest
