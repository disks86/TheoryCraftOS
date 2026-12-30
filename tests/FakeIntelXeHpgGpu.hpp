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

// Host tests only: the command streamer of an Xe-HPG / Xe-LPG engine, as far as the kernel's own work and the user batches of the
// submission tests need it. Written from docs/Hardware/Intel/XeHPG.md (9.3 GGTT entries, 9.4 PPGTT entries, 9.7 flat CCS and the
// blitter commands, 10.4 the ring commands) and XeHPG.Commands.md (field positions), not from the driver.
//
// FakeXeHpgExeclists (FakeIntelXeHpgExeclist.hpp) hands each loaded context to run_ring(): the ring from HEAD to TAIL is executed and
// HEAD moves on. Commands executed:
//  - MI_NOOP, MI_ARB_CHECK, MI_ARB_ON_OFF, MI_USER_INTERRUPT (counted), MI_BATCH_BUFFER_END (ends a batch);
//  - MI_BATCH_BUFFER_START (GGTT or, with bit 8, the context's PPGTT): runs the batch, then returns to the ring (first level only: a
//    chained batch replaces the current one);
//  - MI_STORE_DATA_IMM (GGTT with bit 22, else PPGTT; Store Qword bit 21), MI_FLUSH_DW and PIPE_CONTROL with their "write immediate"
//    post-sync operation (GGTT / PPGTT by the address-type bit, the context's PPHWSP with Store Data Index), MI_FLUSH_DW's TLB
//    invalidation (counted);
//  - MI_LOAD_REGISTER_IMM (logged);
//  - XY_FAST_COLOR_BLT and XY_FAST_COPY_BLT on linear surfaces, XY_CTRL_SURF_COPY_BLT between CCS bytes (direct) and the CCS of local
//    memory pages (indirect), with a CCS store of 256 bytes per 64 KiB page of local memory;
//  - everything else is skipped by its length.
// The PPGTT is walked from PDP0 of the context image (four levels, 2 MiB and 1 GiB leaves, null pages, local memory by bit 11); a
// translation that is not present is a page fault: the context stops there (it hangs: no completion is reported) and the fault is logged.
// So does a ring or batch that runs more than kCommandLimit commands (a batch that jumps to itself).
//
// Assumptions: GGTT and PPGTT addresses of system memory are host addresses (DmaArena); local memory is this model's own store (64 KiB
// pages created on first touch, filled with 0xA5: what the memory held before), not the BAR 2 windows of the board; MI_SEMAPHORE_WAIT
// is taken as satisfied at once (the aux-table invalidation of Meteor Lake completes at once); a non-linear blit target, a colour depth
// without a code or a fault inside a blit stops the context like a page fault; MI_LOAD_REGISTER_MEM / REG, MI_MATH, MI_ATOMIC and 3D state
// are not executed.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace xehpgtest {

class FakeXeHpgGpu {
 public:
  static constexpr uint64_t kLocalPage = 64 * 1024;
  static constexpr uint64_t kCcsBlock = 256;
  static constexpr uint32_t kCommandLimit = 1u << 16;

  struct Fault {
    uint32_t engine = 0;
    uint64_t address = 0;
    bool ppgtt = false;
  };
  struct EngineStats {
    uint32_t user_interrupts = 0;
    uint32_t tlb_invalidations = 0;
    uint32_t batches = 0;
    uint32_t blits = 0;
    uint32_t ccs_copies = 0;
    std::vector<uint64_t> batch_addresses;
  };

  explicit FakeXeHpgGpu(drivertest::RegisterModel& gtt) : gtt_(gtt) {}

  // What one loaded context gives the model: the engine's BAR 0 base, the PPHWSP's GGTT address, PDP0 (the PML4's address), and the ring.
  struct Context {
    uint32_t engine = 0;
    uint64_t pphwsp = 0;
    uint64_t pml4 = 0;
    uint64_t ring = 0;      // GGTT
    uint32_t ring_bytes = 0;
  };
  // Runs [head, tail) of the ring. True when it reached the tail (`*head` = tail); false when the context hung (`*head` at the command).
  bool run_ring(const Context& c, uint32_t* head, uint32_t tail) {
    std::lock_guard<std::mutex> g(m_);
    uint32_t executed = 0;
    uint32_t at = *head;
    while (at != tail) {
      Cursor cur{c, false, c.ring + at, at};
      uint32_t length = 0;
      uint64_t batch = 0;
      bool batch_ppgtt = false;
      const Result r = step(cur, &length, &batch, &batch_ppgtt);
      if (r == Result::Hang || ++executed > kCommandLimit) {
        *head = at;
        return false;
      }
      if (r == Result::BatchStart) {
        if (!run_batch(c, batch, batch_ppgtt, &executed)) {
          *head = at;
          return false;
        }
      }
      at = (at + length * 4) % c.ring_bytes;
    }
    *head = tail;
    return true;
  }

  // ---- what the tests read and set
  EngineStats& stats(uint32_t engine) {
    std::lock_guard<std::mutex> g(m_);
    return stats_[engine];
  }
  std::vector<Fault> faults() {
    std::lock_guard<std::mutex> g(m_);
    return faults_;
  }
  std::vector<std::pair<uint32_t, uint32_t>> loads(uint32_t engine) {
    std::lock_guard<std::mutex> g(m_);
    return loads_[engine];
  }
  // Local memory as the GPU sees it.
  uint8_t local_byte(uint64_t offset) {
    std::lock_guard<std::mutex> g(m_);
    return *local(offset);
  }
  void set_local_byte(uint64_t offset, uint8_t value) {
    std::lock_guard<std::mutex> g(m_);
    *local(offset) = value;
  }
  // The CCS bytes of the 64 KiB local page at `offset` (256 bytes; created with 0x5A on first touch: stale state of a former owner).
  std::vector<uint8_t>& ccs(uint64_t offset) {
    std::lock_guard<std::mutex> g(m_);
    return ccs_locked(offset);
  }
  // A local page made "compressed": its CCS bytes set to `value`.
  void set_ccs(uint64_t offset, uint8_t value) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<uint8_t>& c = ccs_locked(offset);
    for (auto& b : c) b = value;
  }

 private:
  enum class Result { Next, BatchStart, BatchEnd, Hang };
  struct Cursor {
    const Context& context;
    bool ppgtt;          // the address space of the commands' source (ring: GGTT; a batch: its own)
    uint64_t address;    // of the command
    uint32_t ring_at;
  };

  std::vector<uint8_t>& ccs_locked(uint64_t offset) {
    std::vector<uint8_t>& c = ccs_[offset / kLocalPage];
    if (c.empty()) c.assign(kCcsBlock, 0x5A);
    return c;
  }
  uint8_t* local(uint64_t offset) {
    std::vector<uint8_t>& page = local_[offset / kLocalPage];
    if (page.empty()) page.assign(kLocalPage, 0xA5);
    return &page[offset % kLocalPage];
  }

  // A resolved byte address: a host pointer, a local-memory offset, or a null page.
  struct Where {
    bool ok = false;
    bool local = false;
    bool null = false;
    uint64_t address = 0;
  };
  Where ggtt(uint64_t address) const {
    Where w;
    if (address >= (1ull << 32)) return w;
    const uint64_t entry = gtt_.peek((address >> 12) * 8);
    if ((entry & 1u) == 0) return w;
    w.ok = true;
    w.local = (entry & 2u) != 0;
    w.address = (entry & 0x00003FFFFFFFF000ull) + (address & 0xFFF);
    return w;
  }
  static uint64_t table_word(uint64_t table, uint32_t index) {
    uint64_t v = 0;
    memcpy(&v, reinterpret_cast<const void*>(table + index * 8ull), 8);   // test-only: page tables live in DmaArena memory
    return v;
  }
  Where ppgtt(uint64_t pml4, uint64_t va) const {
    Where w;
    if (va >= (1ull << 48) || pml4 == 0) return w;
    uint64_t table = pml4;
    for (int level = 3; level >= 0; --level) {
      const uint32_t index = static_cast<uint32_t>(va >> (12 + 9 * level)) & 511;
      const uint64_t e = table_word(table, index);
      if ((e & 1u) == 0) return w;
      const bool leaf = level == 0 || ((level == 1 || level == 2) && (e & (1u << 7)) != 0);
      if (leaf) {
        w.ok = true;
        w.null = (e & (1u << 9)) != 0;
        w.local = (e & (1u << 11)) != 0;
        const uint64_t span = 1ull << (12 + 9 * level);
        w.address = (e & 0x000FFFFFFFFFF000ull & ~(span - 1)) + (va & (span - 1));
        return w;
      }
      if ((e & (1u << 11)) != 0) return w;   // tables in local memory: not modelled (the unit keeps them in system memory)
      table = e & 0x000FFFFFFFFFF000ull;
    }
    return w;
  }
  Where resolve(const Context& c, bool ppgtt_space, uint64_t address) const { return ppgtt_space ? ppgtt(c.pml4, address) : ggtt(address); }

  bool read(const Context& c, bool space, uint64_t address, void* out, uint64_t bytes) {
    uint8_t* o = static_cast<uint8_t*>(out);
    while (bytes > 0) {
      const uint64_t chunk = std::min<uint64_t>(bytes, 4096 - (address & 0xFFF));
      const Where w = resolve(c, space, address);
      if (!w.ok) return fault(c, address, space);
      if (w.null) memset(o, 0, chunk);
      else if (w.local) for (uint64_t i = 0; i < chunk; ++i) o[i] = *local(w.address + i);
      else memcpy(o, reinterpret_cast<const void*>(w.address), chunk);
      o += chunk;
      address += chunk;
      bytes -= chunk;
    }
    return true;
  }
  bool write(const Context& c, bool space, uint64_t address, const void* in, uint64_t bytes) {
    const uint8_t* s = static_cast<const uint8_t*>(in);
    while (bytes > 0) {
      const uint64_t chunk = std::min<uint64_t>(bytes, 4096 - (address & 0xFFF));
      const Where w = resolve(c, space, address);
      if (!w.ok) return fault(c, address, space);
      if (w.null) {
      } else if (w.local) {
        for (uint64_t i = 0; i < chunk; ++i) *local(w.address + i) = s[i];
      } else {
        memcpy(reinterpret_cast<void*>(w.address), s, chunk);
      }
      s += chunk;
      address += chunk;
      bytes -= chunk;
    }
    return true;
  }
  bool fault(const Context& c, uint64_t address, bool space) {
    faults_.push_back({c.engine, address, space});
    return false;
  }
  bool dword(const Cursor& cur, uint32_t index, uint32_t* out) {
    if (!cur.ppgtt && cur.ring_at != UINT32_MAX) {
      const uint32_t at = (cur.ring_at + index * 4) % cur.context.ring_bytes;
      return read(cur.context, false, cur.context.ring + at, out, 4);
    }
    return read(cur.context, cur.ppgtt, cur.address + index * 4ull, out, 4);
  }
  bool post_sync(const Context& c, bool ggtt_space, bool index, uint64_t address, uint64_t data, bool qword) {
    if (index) return write(c, false, c.pphwsp + (address & 0xFFF), &data, qword ? 8 : 4);
    return write(c, !ggtt_space, address, &data, qword ? 8 : 4);
  }

  static uint64_t addr(uint32_t low, uint32_t high, uint32_t high_bits) {
    return (uint64_t{high & ((1u << high_bits) - 1)} << 32) | low;
  }

  // One command at the cursor. `*length` its dwords.
  Result step(Cursor& cur, uint32_t* length, uint64_t* batch, bool* batch_ppgtt) {
    uint32_t h = 0;
    if (!dword(cur, 0, &h)) return Result::Hang;
    const uint32_t type = h >> 29;
    EngineStats& st = stats_[cur.context.engine];
    if (type == 0) {
      const uint32_t opcode = (h >> 23) & 0x3F;
      *length = opcode < 0x10 ? 1 : (opcode == 0x20 ? (h & 0x3FF) + 2 : (h & 0xFF) + 2);
      if (opcode == 0x26) *length = (h & 0x3F) + 2;
      uint32_t d[6] = {};
      for (uint32_t i = 1; i < *length && i < 6; ++i)
        if (!dword(cur, i, &d[i])) return Result::Hang;
      switch (opcode) {
        case 0x02: ++st.user_interrupts; return Result::Next;
        case 0x0A: return Result::BatchEnd;
        case 0x20: {   // MI_STORE_DATA_IMM
          const bool ggtt_space = (h & (1u << 22)) != 0, qword = (h & (1u << 21)) != 0;
          const uint64_t a = addr(d[1] & ~3u, d[2], 16);
          const uint64_t data = d[3] | (uint64_t{d[4]} << 32);
          return write(cur.context, !ggtt_space, a, &data, qword ? 8 : 4) ? Result::Next : Result::Hang;
        }
        case 0x22:     // MI_LOAD_REGISTER_IMM
          for (uint32_t k = 1; k + 1 < *length; k += 2) {
            uint32_t o = 0, v = 0;
            if (!dword(cur, k, &o) || !dword(cur, k + 1, &v)) return Result::Hang;
            loads_[cur.context.engine].emplace_back(o, v);
          }
          return Result::Next;
        case 0x26: {   // MI_FLUSH_DW
          if ((h & (1u << 18)) != 0) ++st.tlb_invalidations;
          if (((h >> 14) & 3) == 1) {
            const bool ggtt_space = (d[1] & 4u) != 0;
            const uint64_t a = addr(d[1] & ~7u, d[2], 16);
            const uint64_t data = d[3] | (uint64_t{d[4]} << 32);
            if (!post_sync(cur.context, ggtt_space, (h & (1u << 21)) != 0, a, data, (h & 0x3F) == 3)) return Result::Hang;
          }
          return Result::Next;
        }
        case 0x31:     // MI_BATCH_BUFFER_START
          *batch = addr(d[1] & ~3u, d[2], 16);
          *batch_ppgtt = (h & (1u << 8)) != 0;
          return Result::BatchStart;
        default:
          return Result::Next;
      }
    }
    *length = (h & 0xFF) + 2;
    if (type == 3 && ((h >> 27) & 3) == 3 && ((h >> 24) & 7) == 2 && ((h >> 16) & 0xFF) == 0) {   // PIPE_CONTROL
      uint32_t d[6] = {};
      for (uint32_t i = 1; i < 6; ++i)
        if (!dword(cur, i, &d[i])) return Result::Hang;
      if ((d[1] & (1u << 18)) != 0) ++st.tlb_invalidations;
      if (((d[1] >> 14) & 3) == 1) {
        const uint64_t a = addr(d[2] & ~3u, d[3], 16);
        const uint64_t data = d[4] | (uint64_t{d[5]} << 32);
        if (!post_sync(cur.context, (d[1] & (1u << 24)) != 0, (d[1] & (1u << 21)) != 0, a, data, true)) return Result::Hang;
      }
      return Result::Next;
    }
    if (type == 2) {
      const uint32_t opcode = (h >> 22) & 0x7F;
      std::vector<uint32_t> d(*length);
      for (uint32_t i = 0; i < *length; ++i)
        if (!dword(cur, i, &d[i])) return Result::Hang;
      if (opcode == 0x44) return fast_color(cur.context, d) ? Result::Next : Result::Hang;
      if (opcode == 0x42) return fast_copy(cur.context, d) ? Result::Next : Result::Hang;
      if (opcode == 0x48) return ctrl_surf(cur.context, d) ? Result::Next : Result::Hang;
    }
    return Result::Next;
  }

  bool run_batch(const Context& c, uint64_t batch, bool ppgtt_space, uint32_t* executed) {
    EngineStats& st = stats_[c.engine];
    ++st.batches;
    st.batch_addresses.push_back(batch);
    uint64_t at = batch;
    while (true) {
      if (++*executed > kCommandLimit) return false;
      Cursor cur{c, ppgtt_space, at, UINT32_MAX};
      uint32_t length = 0;
      uint64_t next = 0;
      bool next_ppgtt = false;
      const Result r = step(cur, &length, &next, &next_ppgtt);
      if (r == Result::Hang) return false;
      if (r == Result::BatchEnd) return true;
      if (r == Result::BatchStart) {   // a chained first-level batch replaces this one
        at = next;
        ppgtt_space = next_ppgtt;
        continue;
      }
      at += length * 4ull;
    }
  }

  static uint32_t color_bytes(uint32_t code) {
    static constexpr uint32_t kBytes[6] = {1, 2, 4, 8, 12, 16};
    return code < 6 ? kBytes[code] : 0;
  }

  // XY_FAST_COLOR_BLT (9.7, XeHPG.Commands.md): linear targets only.
  bool fast_color(const Context& c, const std::vector<uint32_t>& d) {
    if (d.size() < 16) return false;
    const uint32_t bpp = color_bytes((d[0] >> 19) & 7);
    const uint32_t tiling = (d[1] >> 30) & 3;
    if (bpp == 0 || tiling != 0) return false;
    const uint32_t pitch = (d[1] & 0x3FFFF) + 1;
    const int32_t x1 = d[2] & 0xFFFF, y1 = d[2] >> 16, x2 = d[3] & 0xFFFF, y2 = d[3] >> 16;
    const uint64_t base = addr(d[4], d[5], 16);
    std::vector<uint8_t> row(static_cast<size_t>(x2 - x1) * bpp);
    for (size_t i = 0; i < row.size(); ++i) row[i] = reinterpret_cast<const uint8_t*>(&d[7])[i % bpp];
    for (int32_t y = y1; y < y2; ++y)
      if (!write(c, true, base + uint64_t(y) * pitch + uint64_t(x1) * bpp, row.data(), row.size())) return false;
    ++stats_[c.engine].blits;
    return true;
  }

  // XY_FAST_COPY_BLT (9.7): linear source and destination.
  bool fast_copy(const Context& c, const std::vector<uint32_t>& d) {
    if (d.size() < 10) return false;
    if (((d[0] >> 20) & 3) != 0 || ((d[0] >> 13) & 3) != 0) return false;
    static constexpr uint32_t kDepth[8] = {1, 2, 0, 4, 8, 16, 0, 0};
    const uint32_t bpp = kDepth[(d[1] >> 24) & 7];
    if (bpp == 0) return false;
    const uint32_t dpitch = d[1] & 0xFFFF, spitch = d[7] & 0xFFFF;
    const int32_t dx1 = int16_t(d[2] & 0xFFFF), dy1 = int16_t(d[2] >> 16), dx2 = int16_t(d[3] & 0xFFFF), dy2 = int16_t(d[3] >> 16);
    const int32_t sx = int16_t(d[6] & 0xFFFF), sy = int16_t(d[6] >> 16);
    const uint64_t dst = addr(d[4], d[5], 16), src = addr(d[8], d[9], 16);
    std::vector<uint8_t> row(static_cast<size_t>(dx2 - dx1) * bpp);
    for (int32_t y = 0; y < dy2 - dy1; ++y) {
      if (!read(c, true, src + uint64_t(sy + y) * spitch + uint64_t(sx) * bpp, row.data(), row.size())) return false;
      if (!write(c, true, dst + uint64_t(dy1 + y) * dpitch + uint64_t(dx1) * bpp, row.data(), row.size())) return false;
    }
    ++stats_[c.engine].blits;
    return true;
  }

  // XY_CTRL_SURF_COPY_BLT (9.7).
  bool ctrl_surf(const Context& c, const std::vector<uint32_t>& d) {
    if (d.size() < 5) return false;
    const bool src_direct = (d[0] & (1u << 21)) != 0, dst_direct = (d[0] & (1u << 20)) != 0;
    const uint32_t blocks = ((d[0] >> 8) & 0x3FF) + 1;
    const uint64_t src = addr(d[1], d[2], 25), dst = addr(d[3], d[4], 25);
    for (uint32_t b = 0; b < blocks; ++b) {
      uint8_t bytes[kCcsBlock];
      if (src_direct) {
        if (!read(c, true, src + b * kCcsBlock, bytes, kCcsBlock)) return false;
      } else {
        const Where w = ppgtt(c.pml4, src + b * kLocalPage);
        if (!w.ok || !w.local) return fault(c, src + b * kLocalPage, true);
        memcpy(bytes, ccs_locked(w.address).data(), kCcsBlock);
      }
      if (dst_direct) {
        if (!write(c, true, dst + b * kCcsBlock, bytes, kCcsBlock)) return false;
      } else {
        const Where w = ppgtt(c.pml4, dst + b * kLocalPage);
        if (!w.ok || !w.local) return fault(c, dst + b * kLocalPage, true);
        memcpy(ccs_locked(w.address).data(), bytes, kCcsBlock);
      }
    }
    ++stats_[c.engine].ccs_copies;
    return true;
  }

  drivertest::RegisterModel& gtt_;
  std::mutex m_;
  std::map<uint32_t, EngineStats> stats_;
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> loads_;
  std::vector<Fault> faults_;
  std::map<uint64_t, std::vector<uint8_t>> local_;
  std::map<uint64_t, std::vector<uint8_t>> ccs_;
};

}  // namespace xehpgtest
