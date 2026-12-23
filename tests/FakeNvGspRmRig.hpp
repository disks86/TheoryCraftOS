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

// The rig the RM-object tests share: a real NvGspRpc over a real NvGspQueue, with the GSP-RM model of FakeNvGspRm.hpp answering every
// 50 us of driver waiting, and on top of it an object model written from docs/Hardware/Nvidia/GspRm.md 10.5: GSP_RM_ALLOC, GSP_RM_CONTROL
// and FREE decoded (handles, class or command, parameters) and logged, RM statuses and output parameters injected per class or command,
// and the other RPCs (ALLOC_MEMORY, UPDATE_BAR_PDE, ...) logged with their payloads. Also a fake of the family unit's GPU memory
// (INvGspGpuMemory) that hands out VRAM and VAs from bump allocators and checks every free and unmap against what it handed out.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvGspQueue.hpp"
#include "FakeNvGspRm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFifo.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using Bytes = std::vector<uint8_t>;

inline uint32_t rd32(const Bytes& b, size_t at) {
  uint32_t v = 0;
  if (at + 4 <= b.size()) memcpy(&v, b.data() + at, 4);
  return v;
}
inline uint64_t rd64(const Bytes& b, size_t at) {
  uint64_t v = 0;
  if (at + 8 <= b.size()) memcpy(&v, b.data() + at, 8);
  return v;
}
inline void wr32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4);
  memcpy(b.data() + at, &v, 4);
}
inline void wr64(Bytes& b, size_t at, uint64_t v) {
  if (b.size() < at + 8) b.resize(at + 8);
  memcpy(b.data() + at, &v, 8);
}

struct RmAlloc {
  uint32_t client = 0, parent = 0, object = 0, class_id = 0;
  Bytes params;
};
struct RmControl {
  uint32_t client = 0, object = 0, cmd = 0;
  Bytes params;
};
struct RmFree {
  uint32_t client = 0, object = 0;
};
struct RmOther {
  uint32_t function = 0, sequence = 0;
  Bytes payload;
};

class RmObjectModel {
 public:
  // Output parameters per control command (the hook edits the parameter bytes RM sends back).
  std::map<uint32_t, std::function<void(Bytes&)>> controls;
  std::map<uint32_t, uint32_t> control_status;   // cmd -> RM status
  std::map<uint32_t, uint32_t> alloc_status;     // class -> RM status
  std::map<uint32_t, uint32_t> free_status;      // object -> RM status
  std::map<uint32_t, uint32_t> rpc_result;       // function -> rpc_result
  std::set<uint32_t> no_reply;                   // functions left unanswered

  std::vector<RmAlloc> allocs;
  std::vector<RmControl> calls;
  std::vector<RmFree> frees;
  std::vector<RmOther> others;
  std::vector<std::string> order;   // "alloc 0x..", "control 0x..", "free 0x..", "rpc N"

  bool handle(const FakeNvGspRm::Command& c, Bytes& reply, uint32_t& result) {
    if (no_reply.count(c.function)) return false;
    if (rpc_result.count(c.function)) result = rpc_result[c.function];
    if (c.function == FakeNvGspRm::kAlloc) {
      RmAlloc a{rd32(c.payload, 0), rd32(c.payload, 4), rd32(c.payload, 8), rd32(c.payload, 12), {}};
      const uint32_t size = rd32(c.payload, 0x14);
      if (0x20 + size <= c.payload.size()) a.params.assign(c.payload.begin() + 0x20, c.payload.begin() + 0x20 + size);
      allocs.push_back(a);
      order.push_back(hex("alloc", a.object));
      if (alloc_status.count(a.class_id)) wr32(reply, 0x10, alloc_status[a.class_id]);
    } else if (c.function == FakeNvGspRm::kControl) {
      RmControl k{rd32(c.payload, 0), rd32(c.payload, 4), rd32(c.payload, 8), {}};
      const uint32_t size = rd32(c.payload, 0x10);
      if (0x18 + size <= c.payload.size()) k.params.assign(c.payload.begin() + 0x18, c.payload.begin() + 0x18 + size);
      calls.push_back(k);
      order.push_back(hex("control", k.cmd));
      if (controls.count(k.cmd)) {
        Bytes out = k.params;
        controls[k.cmd](out);
        out.resize(k.params.size());
        memcpy(reply.data() + 0x18, out.data(), out.size());
      }
      if (control_status.count(k.cmd)) wr32(reply, 0x0c, control_status[k.cmd]);
    } else if (c.function == FakeNvGspRm::kFree) {
      RmFree f{rd32(c.payload, 0), rd32(c.payload, 8)};
      frees.push_back(f);
      order.push_back(hex("free", f.object));
      if (free_status.count(f.object)) wr32(reply, 0x0c, free_status[f.object]);
    } else {
      others.push_back({c.function, c.sequence, c.payload});
      // The model answers ALLOC_MEMORY with its fixed part only: an echo of a page list longer than the message ring could not be posted.
      if (c.function == 4 && reply.size() > 0x38) reply.resize(0x38);
      order.push_back("rpc " + std::to_string(c.function));
    }
    return true;
  }
  const RmControl* last_control(uint32_t cmd) const {
    for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
      if (it->cmd == cmd) return &*it;
    }
    return nullptr;
  }
  const RmAlloc* find_alloc(uint32_t object) const {
    for (auto it = allocs.rbegin(); it != allocs.rend(); ++it) {
      if (it->object == object) return &*it;
    }
    return nullptr;
  }
  size_t count(const std::string& prefix) const {
    size_t n = 0;
    for (const std::string& s : order) n += s.rfind(prefix, 0) == 0;
    return n;
  }
  void clear_logs() {
    allocs.clear();
    calls.clear();
    frees.clear();
    others.clear();
    order.clear();
  }
  static std::string hex(const char* what, uint32_t v) {
    char text[48];
    snprintf(text, sizeof(text), "%s 0x%x", what, v);
    return text;
  }
};

struct RmRig {
  DmaArena arena;
  FakeDriverTime time;
  RegisterModel bar0{"bar0", 16u << 20};
  hardware::nv_gsp::NvGspVersion version;
  hardware::nv_gsp::NvGspQueue queue{arena};
  FakeNvGspQueue gsp_queue{nullptr, 0};
  FakeNvGspRm gsp_storage{gsp_queue};
  FakeNvGspRm* gsp = nullptr;
  hardware::nv_gsp::NvGspRpc rpc;
  RmObjectModel rm;
  bool responding = false;

  explicit RmRig(hardware::nv_gsp::NvGspVersion v = hardware::nv_gsp::NvGspVersion::R535) : version(v), rpc(arena, queue, v, bar0, time) {}
  ~RmRig() { responding = false; }
  bool up() {
    if (!queue.allocate(hardware::nv_gsp::nv_gsp_rpc_number(version, hardware::nv_gsp::Rpc::ContinuationRecord))) return false;
    gsp_queue = FakeNvGspQueue(queue.shared().data(), queue.geometry().shared_address);
    gsp_queue.init_status_queue();
    gsp_queue.hold_full_tail = true;   // ALLOC_MEMORY page lists longer than the ring
    gsp = &gsp_storage;
    gsp->hook = [this](const FakeNvGspRm::Command& c, Bytes& reply, uint32_t& result) { return rm.handle(c, reply, result); };
    responding = true;
    arm();
    return true;
  }
  void arm() {
    time.at(50, [this] {
      if (!responding) return;
      gsp->service();
      arm();
    });
  }
};

// The family unit's memory, faked: VRAM from 0x1000_0000 up, VAs from 0x20_0000_0000 up, both bump-allocated at the asked alignment.
class FakeGpuMemory final : public hardware::nv_gsp::INvGspGpuMemory {
 public:
  struct Block {
    uint64_t address, bytes, page_size;
  };
  struct Mapping {
    uint32_t vaspace;
    uint64_t address, bytes, page_size, alignment, va;
    bool read_only;
  };
  std::vector<Block> vram;          // live
  std::vector<Mapping> mappings;    // live
  std::vector<std::string> log;
  std::vector<std::string> errors;
  std::set<uint32_t> windows;       // VA spaces with RM's window reserved
  int fail_vram_after = -1;         // the n-th allocate_vram from now fails (-1: never)
  int fail_map_after = -1;
  bool fail_window = false;
  uint32_t window_levels = 3;

  bool allocate_vram(uint64_t bytes, uint64_t page_size, uint64_t* address) override {
    if (fail_vram_after == 0) return false;
    if (fail_vram_after > 0) --fail_vram_after;
    next_vram_ = (next_vram_ + page_size - 1) / page_size * page_size;
    *address = next_vram_;
    next_vram_ += (bytes + page_size - 1) / page_size * page_size;
    vram.push_back({*address, bytes, page_size});
    log.push_back("vram " + std::to_string(bytes));
    return true;
  }
  void free_vram(uint64_t address, uint64_t bytes) override {
    for (size_t i = 0; i < vram.size(); ++i) {
      if (vram[i].address == address) {
        if (vram[i].bytes != bytes) errors.push_back("free_vram size");
        vram.erase(vram.begin() + i);
        log.push_back("free " + std::to_string(bytes));
        return;
      }
    }
    errors.push_back("free_vram of unknown memory");
  }
  bool map(uint32_t vaspace, uint64_t address, uint64_t bytes, uint64_t page_size, uint64_t alignment, bool read_only, uint64_t* va) override {
    if (fail_map_after == 0) return false;
    if (fail_map_after > 0) --fail_map_after;
    bool known = false;
    for (const Block& b : vram) known |= address >= b.address && address + bytes <= b.address + ((b.bytes + b.page_size - 1) / b.page_size * b.page_size);
    if (!known) errors.push_back("map of memory not handed out");
    next_va_ = (next_va_ + alignment - 1) / alignment * alignment;
    *va = next_va_;
    next_va_ += bytes;
    mappings.push_back({vaspace, address, bytes, page_size, alignment, *va, read_only});
    log.push_back("map " + std::to_string(bytes));
    return true;
  }
  void unmap(uint32_t vaspace, uint64_t va, uint64_t bytes) override {
    for (size_t i = 0; i < mappings.size(); ++i) {
      if (mappings[i].va == va && mappings[i].vaspace == vaspace) {
        if (mappings[i].bytes != bytes) errors.push_back("unmap size");
        mappings.erase(mappings.begin() + i);
        log.push_back("unmap " + std::to_string(bytes));
        return;
      }
    }
    errors.push_back("unmap of unknown mapping");
  }
  bool reserve_rm_window(uint32_t vaspace, hardware::nv_gsp::NvGspPdeLevel* levels, uint32_t* count) override {
    if (fail_window) return false;
    for (uint32_t i = 0; i < window_levels; ++i) levels[i] = {0x7000000ull + i * 0x1000, 0x1000u >> i, 47u - 9u * i};
    *count = window_levels;
    windows.insert(vaspace);
    log.push_back("window " + std::to_string(vaspace));
    return true;
  }
  void release_vaspace(uint32_t vaspace) override {
    if (!windows.erase(vaspace)) errors.push_back("release of a VA space without a window");
    log.push_back("release " + std::to_string(vaspace));
  }

 private:
  uint64_t next_vram_ = 0x10000000ull;
  uint64_t next_va_ = 0x2000000000ull;
};

}  // namespace drivertest
