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

// Host tests only: a model of the GC 10.3 command processor with several queues, written from docs/Hardware/AMD/Navi2x.md 7.7, 10.1,
// 10.2 and Navi1x.md 7.9, 10.2 to 10.6 (the payload words as the documents give them, not the unit's encoders):
//   - GPU memory at kGpuBase (one flat array);
//   - the KIQ comes alive when CP_HQD_ACTIVE is written 1: its ring, size, read-pointer report address and doorbell are taken from the
//     queue registers the driver wrote (CP_HQD_PQ_BASE/_HI, CP_HQD_PQ_CONTROL.QUEUE_SIZE, CP_HQD_PQ_RPTR_REPORT_ADDR/_HI,
//     CP_HQD_PQ_DOORBELL_CONTROL.DOORBELL_OFFSET);
//   - MAP_QUEUES on the KIQ reads the MQD from memory (Navi2x.Packets.md 3.1 / 3.3 words) and attaches that queue to its doorbell;
//   - a legacy graphics ring comes alive when CP_RB_ACTIVE / CP_RB1_ACTIVE is written 1, from CP_RBn_BASE, CP_RBn_CNTL.RB_BUFSZ,
//     CP_RBn_RPTR_ADDR and CP_RB_DOORBELL_CONTROL (or, without a doorbell, from writes of CP_RBn_WPTR);
//   - a doorbell write runs the queue from its read pointer to the written write pointer and writes the read pointer back.
// Packets: padding and NOP, SET_UCONFIG_REG, SET_CONTEXT_REG, PREAMBLE_CNTL, CONTEXT_CONTROL, CLEAR_STATE, SET_BASE, WRITE_DATA (register
// and memory), COPY_DATA, WAIT_REG_MEM, RELEASE_MEM, INDIRECT_BUFFER, PFP_SYNC_ME, the KIQ packets. Every packet is recorded per queue;
// anything unknown is an error.
#pragma once
#include <stdint.h>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace navi2xtest {

class FakeAmdNavi2xCp {
 public:
  static constexpr uint64_t kGpuBase = 0x0000004000000000ull;
  static constexpr uint32_t kMemWords = 0x40000;   // 1 MiB

  struct Packet {
    uint8_t opcode;
    std::vector<uint32_t> body;
  };
  struct Queue {
    std::string name;
    uint64_t ring_gpu = 0;
    uint32_t words = 0;
    uint64_t rptr_gpu = 0;
    uint64_t rptr = 0;
    uint32_t doorbell_slot = 0;
    bool hung = false;
    std::vector<Packet> packets;
  };
  struct Mapping {
    uint32_t dword1, doorbell_dword;
    uint64_t mqd, wptr;
  };

  FakeAmdNavi2xCp(drivertest::RegisterModel& bar, drivertest::RegisterModel& doorbells) : memory(kMemWords, 0), bar_(bar), doorbells_(doorbells) {
    bar_.define(kCpHqdActive * 4).on_write([this](uint64_t v) {
      if ((v & 1) && !kiq_ready) start_kiq();
    });
    bar_.define(kCpRbActive * 4).on_write([this](uint64_t v) {
      if (v & 1) start_legacy(0);
    });
    bar_.define(kCpRb1Active * 4).on_write([this](uint64_t v) {
      if (v & 1) start_legacy(1);
    });
    bar_.define(kCpRb0Wptr * 4).on_write([this](uint64_t v) {
      run_legacy_register(0, v);
    });
    bar_.define(kCpRb1Wptr * 4).on_write([this](uint64_t v) {
      run_legacy_register(1, v);
    });
  }

  uint32_t* host(uint64_t gpu) {
    if (translate) return (gpu & 3) != 0 ? nullptr : translate(gpu);
    if (gpu < kGpuBase || (gpu & 3) != 0 || (gpu - kGpuBase) / 4 >= kMemWords) return nullptr;
    return memory.data() + (gpu - kGpuBase) / 4;
  }
  uint32_t read_mem(uint64_t gpu) {
    uint32_t* p = host(gpu);
    return p ? __atomic_load_n(p, __ATOMIC_ACQUIRE) : 0xFFFFFFFFu;
  }
  static uint64_t gpu_of(uint32_t word) { return kGpuBase + 4ull * word; }

  Queue* queue(const std::string& name) {
    for (Queue& q : queues_) if (q.name == name) return &q;
    return nullptr;
  }
  std::vector<std::string> opcodes(const std::string& name) {
    std::vector<std::string> out;
    if (Queue* q = queue(name))
      for (const Packet& p : q->packets) out.push_back(opcode_name(p.opcode));
    return out;
  }

  // The GFX power domain lost its state (S3): every queue and the KIQ are gone, the queue registers read their reset value, and the next
  // CP_HQD_ACTIVE = 1 starts the KIQ again. The packet records of the earlier queues go with them; the event list is kept.
  void power_cycle() {
    queues_.clear();
    kiq_ready = false;
    bar_.poke(uint64_t{kCpHqdActive} * 4, 0);
    bar_.poke(uint64_t{kCpRbActive} * 4, 0);
    bar_.poke(uint64_t{kCpRb1Active} * 4, 0);
  }

  // Where GPU addresses live when the test's memory is not the flat array (a GART and VRAM window): set, it replaces the flat array.
  std::function<uint32_t*(uint64_t)> translate;

  // The state the model keeps.
  std::vector<uint32_t> memory;
  bool kiq_ready = false;
  std::vector<std::string> hang;     // queues ("kiq", "gfx1", "compute2", ...) that ignore their doorbell from the start
  bool ignore_ib_writes = false;     // an IB's WRITE_DATA to memory is dropped (the IB test must see it)
  bool ignore_fences = false;        // RELEASE_MEM writes nothing
  bool unmap_writes_fence = true;    // UNMAP_QUEUES action 3 writes its fence
  bool max_context_before_clear = false;   // CP_MAX_CONTEXT = 7 and CP_DEVICE_ID = 1 were set when CLEAR_STATE ran on graphics ring 0
  std::vector<uint64_t> set_resources;     // dwords 1..6 of each SET_RESOURCES
  std::vector<uint32_t> set_resources_words;
  std::vector<Mapping> mapped;
  std::vector<std::vector<uint32_t>> unmapped;
  std::vector<std::string> events;   // "MAP compute", "UNMAP", ... in order, and what the tests push
  std::map<uint32_t, uint32_t> context_registers;   // from SET_CONTEXT_REG
  std::vector<std::string> errors;

  // Register words the model watches (default GC bases).
  static constexpr uint32_t kCpHqdActive = 0x1260 + 0x1FAB, kCpHqdPqBase = 0x1260 + 0x1FB1, kCpHqdPqBaseHi = 0x1260 + 0x1FB2;
  static constexpr uint32_t kCpHqdPqControl = 0x1260 + 0x1FBA, kCpHqdPqRptrReportAddr = 0x1260 + 0x1FB4;
  static constexpr uint32_t kCpHqdPqRptrReportAddrHi = 0x1260 + 0x1FB5, kCpHqdPqDoorbellControl = 0x1260 + 0x1FB8;
  static constexpr uint32_t kCpRbActive = 0x1260 + 0x1F40, kCpRb1Active = 0x1260 + 0x1F41;
  static constexpr uint32_t kCpRb0Base = 0x1260 + 0x1DE0, kCpRb0Cntl = 0x1260 + 0x1DE1, kCpRb0RptrAddr = 0x1260 + 0x1DE3;
  static constexpr uint32_t kCpRb0RptrAddrHi = 0x1260 + 0x1DE4, kCpRb0BaseHi = 0x1260 + 0x1E51, kCpRb0Wptr = 0x1260 + 0x1DF4;
  static constexpr uint32_t kCpRb1Base = 0x1260 + 0x1E00, kCpRb1Cntl = 0x1260 + 0x1E01, kCpRb1RptrAddr = 0x1260 + 0x1E02;
  static constexpr uint32_t kCpRb1RptrAddrHi = 0x1260 + 0x1E03, kCpRb1BaseHi = 0x1260 + 0x1E52, kCpRb1Wptr = 0x1260 + 0x1DF6;
  static constexpr uint32_t kCpRbDoorbellControl = 0x1260 + 0x1E8D;
  static constexpr uint32_t kCpMaxContext = 0x1260 + 0x1E4E, kCpDeviceId = 0x1260 + 0x1DEB;

  static const char* opcode_name(uint8_t op) {
    switch (op) {
      case 0x10: return "NOP";
      case 0x11: return "SET_BASE";
      case 0x12: return "CLEAR_STATE";
      case 0x28: return "CONTEXT_CONTROL";
      case 0x37: return "WRITE_DATA";
      case 0x3C: return "WAIT_REG_MEM";
      case 0x3F: return "INDIRECT_BUFFER";
      case 0x40: return "COPY_DATA";
      case 0x42: return "PFP_SYNC_ME";
      case 0x49: return "RELEASE_MEM";
      case 0x4A: return "PREAMBLE_CNTL";
      case 0x69: return "SET_CONTEXT_REG";
      case 0x79: return "SET_UCONFIG_REG";
      case 0xA0: return "SET_RESOURCES";
      case 0xA2: return "MAP_QUEUES";
      case 0xA3: return "UNMAP_QUEUES";
      case 0xA4: return "QUERY_STATUS";
      default: return "?";
    }
  }

 private:
  uint32_t reg(uint32_t word) { return static_cast<uint32_t>(bar_.peek(uint64_t{word} * 4)); }
  static uint64_t join(uint32_t lo, uint32_t hi) { return uint64_t{lo} | uint64_t{hi} << 32; }

  Queue& add_queue(const std::string& name, uint64_t ring_gpu, uint32_t words, uint64_t rptr_gpu, uint32_t slot, bool doorbell) {
    bool hung = false;
    for (const std::string& h : hang) hung = hung || h == name;
    queues_.push_back(Queue{name, ring_gpu, words, rptr_gpu, 0, slot, hung, {}});
    if (doorbell) {
      const uint64_t offset = uint64_t{slot} * 4;
      doorbells_.define(offset).width(8).on_write([this, name](uint64_t v) { run(name, v); });
    }
    return queues_.back();
  }

  void start_kiq() {
    kiq_ready = true;
    const uint32_t control = reg(kCpHqdPqControl);
    const uint32_t words = 1u << ((control & 0x3F) + 1);   // QUEUE_SIZE = log2(words) - 1
    const uint64_t base = join(reg(kCpHqdPqBase), reg(kCpHqdPqBaseHi)) << 8;
    const uint64_t rptr = join(reg(kCpHqdPqRptrReportAddr) & ~3u, reg(kCpHqdPqRptrReportAddrHi));
    const uint32_t slot = (reg(kCpHqdPqDoorbellControl) >> 2) & 0x3FFFFFF;
    add_queue("kiq", base, words, rptr, slot, (reg(kCpHqdPqDoorbellControl) >> 30) & 1);
  }
  void start_legacy(uint32_t pipe) {
    const uint32_t cntl = reg(pipe ? kCpRb1Cntl : kCpRb0Cntl);
    const uint32_t words = 1u << ((cntl & 0x3F) + 1);   // RB_BUFSZ = log2(bytes / 8) = log2(words) - 1
    const uint64_t base = join(reg(pipe ? kCpRb1Base : kCpRb0Base), reg(pipe ? kCpRb1BaseHi : kCpRb0BaseHi)) << 8;
    const uint64_t rptr = join(reg(pipe ? kCpRb1RptrAddr : kCpRb0RptrAddr) & ~3u, reg(pipe ? kCpRb1RptrAddrHi : kCpRb0RptrAddrHi));
    const uint32_t doorbell = reg(kCpRbDoorbellControl);
    add_queue(pipe ? "gfx1" : "gfx0", base, words, rptr, (doorbell >> 2) & 0x3FFFFFF, (doorbell >> 30) & 1);
  }
  void run_legacy_register(uint32_t pipe, uint64_t value) {
    Queue* q = queue(pipe ? "gfx1" : "gfx0");
    if (q != nullptr && ((reg(kCpRbDoorbellControl) >> 30) & 1) == 0) run(q->name, value);
  }

  void map_queue(const std::vector<uint32_t>& w) {
    mapped.push_back(Mapping{w[0], w[1], join(w[2], w[3]), join(w[4], w[5])});
    const uint32_t engine = (w[0] >> 26) & 7, pipe = (w[0] >> 16) & 3;
    const uint32_t slot = (w[1] >> 2) & 0x3FFFFFF;
    const uint64_t mqd = join(w[2], w[3]);
    const uint32_t* m = host(mqd);
    if (m == nullptr) {
      errors.push_back("MAP_QUEUES: MQD not in memory");
      return;
    }
    // Both MQDs keep the ring base at words 136/137, the read-pointer address at 139/140 and the doorbell control at 143 (3.1, 3.3);
    // the size is QUEUE_SIZE / RB_BUFSZ of word 145, log2(words) - 1 in both.
    const uint32_t words = 1u << ((m[145] & 0x3F) + 1);
    const uint64_t base = join(m[136], m[137]) << 8;
    const uint64_t rptr = join(m[139] & ~3u, m[140]);
    if (((m[143] >> 2) & 0x3FFFFFF) != slot) errors.push_back("MAP_QUEUES: doorbell differs from the MQD's");
    std::string name = engine == 4 ? "gfx" + std::to_string(pipe) : "compute" + std::to_string(slot / 2 - 3);
    events.push_back("MAP " + name);
    add_queue(name, base, words, rptr, slot, true);
  }

  void run(const std::string& name, uint64_t wptr) {
    Queue* q = queue(name);
    if (q == nullptr || q->hung) return;
    while (q->rptr < wptr && errors.empty()) {
      const uint32_t used = ring_packet(*q);
      if (used == 0) break;
      q->rptr += used;
    }
    if (uint32_t* p = host(q->rptr_gpu)) __atomic_store_n(p, static_cast<uint32_t>(q->rptr), __ATOMIC_RELEASE);
  }
  uint32_t ring_word(Queue& q, uint64_t index) { return read_mem(q.ring_gpu + 4 * (index & (q.words - 1))); }
  uint32_t ring_packet(Queue& q) {
    const uint32_t header = ring_word(q, q.rptr);
    if (header == 0xFFFF1000u) return 1;   // the one-word padding NOP
    if ((header >> 30) != 3) {
      errors.push_back(q.name + ": not a type-3 header");
      return 0;
    }
    const uint32_t count = (header >> 16) & 0x3FFF;
    std::vector<uint32_t> body;
    for (uint32_t i = 0; i <= count; ++i) body.push_back(ring_word(q, q.rptr + 1 + i));
    execute(q, static_cast<uint8_t>(header >> 8), body, false);
    return count + 2;
  }
  void write_mem(uint64_t gpu, uint32_t value) {
    if (uint32_t* p = host(gpu)) {
      __atomic_store_n(p, value, __ATOMIC_RELEASE);
    } else {
      errors.push_back("write to unmapped GPU address");
    }
  }
  void execute(Queue& q, uint8_t op, const std::vector<uint32_t>& w, bool in_ib) {
    q.packets.push_back(Packet{op, w});
    switch (op) {
      case 0x10: case 0x28: case 0x4A: case 0x11: case 0x42: return;
      case 0x12:
        if (q.name == "gfx0") max_context_before_clear = reg(kCpMaxContext) == 7 && reg(kCpDeviceId) == 1;
        return;
      case 0x69:
        for (size_t i = 1; i < w.size(); ++i) context_registers[0xA000 + w[0] + static_cast<uint32_t>(i - 1)] = w[i];
        return;
      case 0x79:
        for (size_t i = 1; i < w.size(); ++i) bar_.write(uint64_t{0xC000 + w[0] + static_cast<uint32_t>(i - 1)} * 4, 4, w[i]);
        return;
      case 0x37: {
        const uint32_t dst = (w[0] >> 8) & 0xF;
        if (dst == 0) {
          bar_.write(uint64_t{w[1]} * 4, 4, w[3]);
        } else if (dst == 5) {
          if (in_ib && ignore_ib_writes) return;
          for (size_t i = 3; i < w.size(); ++i) write_mem(join(w[1], w[2]) + 4 * (i - 3), w[i]);
        } else {
          errors.push_back("WRITE_DATA destination");
        }
        return;
      }
      case 0x40:
        write_mem(join(w[3], w[4]), static_cast<uint32_t>(bar_.read(uint64_t{w[1]} * 4, 4)));
        return;
      case 0x3C: {
        const uint32_t operation = (w[0] >> 6) & 3;
        if (operation == 1) bar_.write(uint64_t{w[1]} * 4, 4, w[3]);
        return;
      }
      case 0x49:
        if (ignore_fences) return;
        write_mem(join(w[2], w[3]), w[4]);
        if ((w[1] >> 29) == 2) write_mem(join(w[2], w[3]) + 4, w[5]);
        return;
      case 0x3F: {
        const uint64_t ib = join(w[0], w[1]) & ~uint64_t{3};
        const uint32_t size = w[2] & 0xFFFFF;
        uint32_t i = 0;
        while (i < size && errors.empty()) {
          const uint32_t header = read_mem(ib + 4ull * i);
          if (header == 0xFFFF1000u) {
            ++i;
            continue;
          }
          const uint32_t count = (header >> 16) & 0x3FFF;
          std::vector<uint32_t> body;
          for (uint32_t k = 0; k <= count; ++k) body.push_back(read_mem(ib + 4ull * (i + 1 + k)));
          execute(q, static_cast<uint8_t>(header >> 8), body, true);
          i += count + 2;
        }
        return;
      }
      case 0xA0:
        events.push_back("SET_RESOURCES");
        set_resources_words = w;
        return;
      case 0xA2: map_queue(w); return;
      case 0xA3:
        events.push_back("UNMAP " + std::to_string(w[0] & 3));
        unmapped.push_back(w);
        if ((w[0] & 3) == 3 && unmap_writes_fence) write_mem(join(w[2], w[3]), w[4]);
        return;
      case 0xA4:
        write_mem(join(w[2], w[3]), w[4]);
        return;
      default: errors.push_back(q.name + ": unknown opcode " + std::to_string(op)); return;
    }
  }

  drivertest::RegisterModel& bar_;
  drivertest::RegisterModel& doorbells_;
  std::deque<Queue> queues_;   // a deque: queues added while another runs (MAP_QUEUES) keep the running one's address
};

}  // namespace navi2xtest
