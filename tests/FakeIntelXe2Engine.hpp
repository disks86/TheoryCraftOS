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

// The GuC's scheduler and the engines' command streamers of an Xe2 GT, for the submission backend's tests (IntelXe2SubmissionTest).
// Written from the documents, not from the unit's headers: the H2G actions and their dwords of GuCHuC.md 10.2 and 10.3, the context
// layout of Xe2Xe3.md 10.2 and 10.3 (descriptor bits 31:12 = the per-process status page, the image one page after it, the image
// dwords RING_HEAD 0x5, RING_TAIL 0x7, RING_START 0x9, RING_CTL 0xB, BB_PER_CTX_PTR 0x13, RING_CTL = size - 4 KiB in bits 20:12),
// and the command encodings of Xe2Xe3.Commands.md.
//
// What it does, inside the CT model's on_message (so under that model's lock: it never posts by itself, it returns its replies):
//   - REGISTER_CONTEXT (0x4502): records guc_id, class, submit mask and descriptor (hxg[2], [3], [4], [10] | [11] << 32);
//   - SCHED_CONTEXT_MODE_SET (0x1001): enable runs the context, disable switches it out; both answered with 0x1002 {id, state} unless
//     held. A disable of a hung context resets the engine and reports CONTEXT_RESET_NOTIFICATION (0x1008 {id}) first, as the GuC does
//     when the context does not preempt within its (1 us) timeout;
//   - SCHED_CONTEXT (0x1000): runs the context;
//   - DEREGISTER_CONTEXT (0x4503): answered with 0x4600 {id} unless held.
//   - REGISTER_CONTEXT_MULTI_LRC (0x4601, GuCHuC.md 10.2 and 10.4): a parallel context: the work-queue descriptor, ring and size and the
//     N descriptors, parent first. Scheduling it reads the work items between the descriptor's head (byte 0) and tail (byte 4) while
//     its status (byte 12) is 1: no-op items (type 4) are skipped, a multi-LRC item (type 5, length N + 2) must name the parent's
//     descriptor and id; its tails (in qwords: the parent's in bits 28:18 of dword 2, the children's from dword 4) go into the images,
//     the head moves past it, and the N contexts then run together: each until its tail, an MI_SEMAPHORE_WAIT that is not satisfied
//     yet parks a context, and the others run until none can move. Contexts that stay parked without a hang are a protocol error.
//   - REGISTER_CONTEXT_MULTI_QUEUE (0x4602, 10.8): flags, primary id, class, mask, 0, the group page's address; answered with the
//     sync-done event 0x4604 {id} unless held, after reading the page. MULTI_QUEUE_CONTEXT_CGP_SYNC (0x4603 {id}) reads it again. The
//     page must have version 1 in dword 0 bits 15:8; every position set in the bitmap (dwords 16, 17) gives its descriptor low (dword
//     32 + 2p; bit 0 clear removes the position) and the primary's id (33 + 2p, checked). Scheduling the primary runs every position.
//   MI_SEMAPHORE_WAIT (opcode 0x1C, 5 dwords: data, address low, high, token) compares the dword at the (GGTT) address with the data by
//   bits 14:12 (0 >, 1 >=, 2 <, 3 <=, 4 ==, 5 !=) and stops the context there while it does not hold.
//   Running a context: its workaround batch first (BB_PER_CTX_PTR), then its ring from the image's head to its tail. Commands:
//   MI commands with opcode below 0x10 are one dword; others carry their length in bits 7:0 (MI_STORE_DATA_IMM 9:0, MI_FLUSH_DW 5:0) and
//   are length + 2 dwords; type 2 and type 3 commands are bits 7:0 + 2. MI_STORE_DATA_IMM (GGTT bit 22, qword bit 21), MI_FLUSH_DW and
//   PIPE_CONTROL post-sync immediate writes (GGTT, PPGTT, or the status page's index) go to GGTT memory or are recorded as PPGTT writes;
//   MI_BATCH_BUFFER_START of a GGTT batch runs it to MI_BATCH_BUFFER_END, of a PPGTT batch records it (and hangs at `hang_batch`);
//   MI_LOAD_REGISTER_IMM pairs are recorded; MI_USER_INTERRUPT calls `on_interrupt`. When the context switches out the head goes back
//   into the image, and kSavedMarker | id into the status page at kMarkerOffset (so that a copy of a saved context is recognised).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"

namespace drivertest {

class FakeIntelXe2Engine {
 public:
  using Message = FakeIntelUcCtGuc::Message;
  struct Context {
    uint32_t guc_class = 0, mask = 0;
    uint64_t descriptor = 0;
    bool enabled = false, hung = false;
    uint32_t runs = 0, loads = 0;
    // A parallel context.
    uint32_t width = 1;
    uint64_t wq_desc = 0, wq_base = 0;
    uint32_t wq_size = 0;
    std::vector<uint64_t> lrcs;            // descriptors, parent first
    // A multi-queue primary.
    bool group = false;
    uint64_t cgp = 0;
    std::map<uint32_t, Context> members;   // position -> the queue (its descriptor low)
  };
  struct Write {
    uint64_t address = 0, value = 0;
  };
  static constexpr uint32_t kSavedMarker = 0x5A5E0000u, kMarkerOffset = 0xF00;

  FakeIntelUcGgtt& ggtt;
  std::mutex mutex;
  std::map<uint32_t, Context> contexts;
  std::vector<std::vector<uint32_t>> messages;
  std::vector<Write> ppgtt_writes;
  std::vector<uint64_t> ppgtt_batches;
  std::vector<std::pair<uint32_t, uint32_t>> lri;   // register, value
  std::vector<std::string> errors;
  uint64_t hang_batch = 0;       // a PPGTT batch at this address never finishes
  bool paused = false;           // schedule requests are accepted but nothing runs
  bool hold_mode_done = false, hold_dereg = false, drop_reset_notification = false, hold_cgp_sync = false;
  uint32_t wq_items = 0, cgp_syncs = 0, semaphore_waits = 0;
  std::function<void(uint32_t guc_class)> on_interrupt;
  // Called (with the engine's mutex held) for every PPGTT batch started, before the hang check: the 3D model of the graphics-device
  // test runs the batch here.
  std::function<void(uint64_t address)> on_ppgtt_batch;

  explicit FakeIntelXe2Engine(FakeIntelUcGgtt& memory) : ggtt(memory) {}

  std::vector<Message> handle(const Message& m) {
    std::lock_guard<std::mutex> g(mutex);
    messages.push_back(m.hxg);
    std::vector<Message> out;
    const uint32_t action = m.hxg[0] & 0xFFFF;
    switch (action) {
      case 0x4502: {
        if (m.hxg.size() < 12) {
          errors.push_back("short REGISTER_CONTEXT");
          break;
        }
        const uint32_t id = m.hxg[2];
        if (contexts.count(id)) errors.push_back("registered twice");
        Context c;
        c.guc_class = m.hxg[3];
        c.mask = m.hxg[4];
        c.descriptor = m.hxg[10] | uint64_t{m.hxg[11]} << 32;
        contexts[id] = c;
        break;
      }
      case 0x4601: {
        if (m.hxg.size() < 11 || m.hxg.size() != 11 + 2 * size_t{m.hxg[10]}) {
          errors.push_back("bad REGISTER_CONTEXT_MULTI_LRC length");
          break;
        }
        const uint32_t id = m.hxg[2];
        if (contexts.count(id)) errors.push_back("registered twice");
        Context c;
        c.guc_class = m.hxg[3];
        c.mask = m.hxg[4];
        c.wq_desc = m.hxg[5] | uint64_t{m.hxg[6]} << 32;
        c.wq_base = m.hxg[7] | uint64_t{m.hxg[8]} << 32;
        c.wq_size = m.hxg[9];
        c.width = m.hxg[10];
        for (uint32_t i = 0; i < c.width; ++i) c.lrcs.push_back(m.hxg[11 + 2 * i] | uint64_t{m.hxg[12 + 2 * i]} << 32);
        c.descriptor = c.lrcs.empty() ? 0 : c.lrcs[0];
        if (c.width < 2 || c.wq_size == 0 || (c.wq_size & (c.wq_size - 1)) != 0) errors.push_back("bad parallel registration");
        contexts[id] = c;
        break;
      }
      case 0x4602: {
        if (m.hxg.size() != 8) {
          errors.push_back("bad REGISTER_CONTEXT_MULTI_QUEUE length");
          break;
        }
        const uint32_t id = m.hxg[2];
        if (contexts.count(id)) errors.push_back("registered twice");
        Context c;
        c.guc_class = m.hxg[3];
        c.mask = m.hxg[4];
        c.group = true;
        c.cgp = m.hxg[6] | uint64_t{m.hxg[7]} << 32;
        if (m.hxg[5] != 0) errors.push_back("multi-queue parameter 5 not 0");
        read_cgp(id, c);
        c.descriptor = c.members.count(0) ? c.members[0].descriptor : 0;
        contexts[id] = c;
        if (!hold_cgp_sync) out.push_back(FakeIntelUcCtGuc::event(0x4604, {id}));
        break;
      }
      case 0x4603: {
        auto it = contexts.find(m.hxg[1]);
        if (it == contexts.end() || !it->second.group) {
          errors.push_back("CGP sync for an unknown group");
          break;
        }
        read_cgp(m.hxg[1], it->second);
        ++cgp_syncs;
        if (!hold_cgp_sync) out.push_back(FakeIntelUcCtGuc::event(0x4604, {m.hxg[1]}));
        break;
      }
      case 0x1001: {
        const uint32_t id = m.hxg[1], on = m.hxg[2];
        auto it = contexts.find(id);
        if (it == contexts.end()) {
          errors.push_back("mode set for an unregistered context");
          break;
        }
        if (on) {
          it->second.enabled = true;
          dispatch(id, it->second);
        } else {
          bool hung = it->second.hung;
          for (auto& member : it->second.members) hung = hung || member.second.hung;
          if (hung && !drop_reset_notification) out.push_back(FakeIntelUcCtGuc::event(0x1008, {id}));
          it->second.hung = false;
          for (auto& member : it->second.members) member.second.hung = false;
          it->second.enabled = false;
        }
        if (!hold_mode_done) out.push_back(FakeIntelUcCtGuc::event(0x1002, {id, on}));
        break;
      }
      case 0x1000: {
        auto it = contexts.find(m.hxg[1]);
        if (it == contexts.end() || !it->second.enabled) {
          errors.push_back("SCHED_CONTEXT for a disabled context");
          break;
        }
        dispatch(m.hxg[1], it->second);
        break;
      }
      case 0x4503: {
        auto it = contexts.find(m.hxg[1]);
        if (it == contexts.end()) {
          errors.push_back("deregister of an unknown context");
          break;
        }
        if (it->second.enabled) errors.push_back("deregister while enabled");
        contexts.erase(it);
        if (!hold_dereg) out.push_back(FakeIntelUcCtGuc::event(0x4600, {m.hxg[1]}));
        break;
      }
      default: break;   // policies and the rest
    }
    return out;
  }

  // Runs every enabled context that has work (after `paused` was cleared or a hang fixed).
  void run_all() {
    std::lock_guard<std::mutex> g(mutex);
    for (auto& entry : contexts) {
      if (entry.second.enabled) dispatch(entry.first, entry.second);
    }
  }
  // The GuC lost every context (a GT reset).
  void forget_all() {
    std::lock_guard<std::mutex> g(mutex);
    contexts.clear();
  }
  std::vector<std::vector<uint32_t>> take() {
    std::lock_guard<std::mutex> g(mutex);
    std::vector<std::vector<uint32_t>> out;
    out.swap(messages);
    return out;
  }
  uint32_t context_for_descriptor_page(uint32_t pphwsp) {
    std::lock_guard<std::mutex> g(mutex);
    for (auto& entry : contexts) {
      if ((entry.second.descriptor & 0xFFFFF000u) == pphwsp) return entry.first;
    }
    return 0xFFFFFFFFu;
  }

  uint32_t load(uint64_t address) {
    uint8_t* p = ggtt.at(address, 4);
    if (!p) {
      errors.push_back("read outside GGTT memory");
      return 0;
    }
    if (uint32_t* word = aligned_word(p)) return __atomic_load_n(word, __ATOMIC_RELAXED);
    uint32_t v;
    __builtin_memcpy(&v, p, 4);
    return v;
  }
  void store(uint64_t address, uint32_t value) {
    uint8_t* p = ggtt.at(address, 4);
    if (!p) {
      errors.push_back("write outside GGTT memory");
      return;
    }
    if (uint32_t* word = aligned_word(p)) {
      __atomic_store_n(word, value, __ATOMIC_RELAXED);
      return;
    }
    __builtin_memcpy(p, &value, 4);
  }
  // The driver writes ring tails and status words with relaxed atomics (UcSharedDwords) while the engine runs on another thread;
  // the model's aligned dword accesses are atomic too, as the hardware's are. Safe: the memory is the GGTT model's dword-aligned
  // backing store, so an aligned address is an aligned uint32_t that lives as long as the model.
  static uint32_t* aligned_word(uint8_t* p) {
    return (reinterpret_cast<uintptr_t>(p) & 3u) == 0 ? reinterpret_cast<uint32_t*>(p) : nullptr;
  }

 private:
  struct Cursor {
    uint64_t base = 0;     // the ring's GGTT address, or the batch's
    uint32_t at = 0;       // bytes
    uint32_t size = 0;     // ring bytes (wraps), or 0 for a batch
    uint32_t next() {
      const uint32_t here = at;
      at = size ? (at + 4) % size : at + 4;
      return here;
    }
  };

  enum class Ran { Done, Hung, Blocked };
  // Executes commands until `end` (ring) or MI_BATCH_BUFFER_END (batch). Hung or Blocked leave the cursor on the command that stopped it.
  Ran execute(uint32_t pphwsp, Cursor& c, uint32_t end, int depth) {
    uint32_t guard = 0;
    while (c.size == 0 || c.at != end) {
      if (++guard > 65536) {
        errors.push_back("runaway command stream");
        return Ran::Done;
      }
      const uint32_t start = c.at;
      const uint32_t dw0 = load(c.base + c.next());
      const uint32_t type = dw0 >> 29;
      uint32_t length = 1;
      if (type == 0) {
        const uint32_t opcode = (dw0 >> 23) & 0x3F;
        if (opcode >= 0x10) length = (opcode == 0x20 ? (dw0 & 0x3FF) : opcode == 0x26 ? (dw0 & 0x3F) : (dw0 & 0xFF)) + 2;
      } else if (type == 2 || type == 3) {
        length = (dw0 & 0xFF) + 2;
      } else {
        errors.push_back("unknown command type");
        return Ran::Done;
      }
      std::vector<uint32_t> d{dw0};
      for (uint32_t i = 1; i < length; ++i) d.push_back(load(c.base + c.next()));
      if (type == 0) {
        const uint32_t opcode = (dw0 >> 23) & 0x3F;
        switch (opcode) {
          case 0x0A:   // MI_BATCH_BUFFER_END
            if (c.size == 0) return Ran::Done;
            break;
          case 0x1C: {   // MI_SEMAPHORE_WAIT
            const uint64_t address = (d[2] | uint64_t{d[3]} << 32) & 0xFFFFFFFFFFFCull;
            if (!((dw0 >> 22) & 1)) {
              errors.push_back("semaphore wait on a PPGTT address");
              break;
            }
            const uint32_t value = load(address), data = d[1];
            const uint32_t op = (dw0 >> 12) & 7;
            const bool holds = op == 0 ? value > data : op == 1 ? value >= data : op == 2 ? value < data : op == 3 ? value <= data
                             : op == 4 ? value == data : value != data;
            if (!holds) {
              ++semaphore_waits;
              c.at = start;
              return Ran::Blocked;
            }
            break;
          }
          case 0x02:   // MI_USER_INTERRUPT
            if (on_interrupt) on_interrupt(current_class_);
            break;
          case 0x20: {   // MI_STORE_DATA_IMM
            const uint64_t address = (d[1] | uint64_t{d[2]} << 32) & 0xFFFFFFFFFFFCull;
            const bool qword = (dw0 >> 21) & 1;
            if ((dw0 >> 22) & 1) {
              store(address, d[3]);
              if (qword || length > 4) store(address + 4, d[4]);
            } else {
              ppgtt_writes.push_back({address, d[3] | (length > 4 ? uint64_t{d[4]} << 32 : 0)});
            }
            break;
          }
          case 0x26: {   // MI_FLUSH_DW
            if (((dw0 >> 14) & 3) == 1) {
              uint64_t address = (d[1] | uint64_t{d[2]} << 32) & 0xFFFFFFFFFFF8ull;
              const bool index = (dw0 >> 21) & 1, global = (d[1] >> 2) & 1;
              const uint64_t value = d[3] | (length > 4 ? uint64_t{d[4]} << 32 : 0);
              if (index) address = pphwsp + (address & 0xFFF);
              if (index || global) {
                store(address, d[3]);
                if (length > 4) store(address + 4, d[4]);
              } else {
                ppgtt_writes.push_back({address, value});
              }
            }
            break;
          }
          case 0x22:   // MI_LOAD_REGISTER_IMM
            for (uint32_t i = 1; i + 1 < length; i += 2) lri.push_back({d[i], d[i + 1]});
            break;
          case 0x31: {   // MI_BATCH_BUFFER_START
            const uint64_t address = (d[1] | uint64_t{d[2]} << 32) & 0xFFFFFFFFFFFCull;
            if ((dw0 >> 8) & 1) {
              ppgtt_batches.push_back(address);
              if (on_ppgtt_batch) on_ppgtt_batch(address);
              if (hang_batch && address == hang_batch) {
                c.at = start;
                return Ran::Hung;
              }
            } else if (depth < 3) {
              Cursor batch{address, 0, 0};
              const Ran inner = execute(pphwsp, batch, 0, depth + 1);
              if (inner != Ran::Done) {
                c.at = start;   // (a GGTT batch is run again from its start)
                return inner;
              }
            }
            break;
          }
          default: break;
        }
      } else if (type == 3 && (dw0 >> 16) == 0x7A00) {   // PIPE_CONTROL
        if (((d[1] >> 14) & 3) == 1) {
          uint64_t address = (d[2] | uint64_t{d[3]} << 32) & 0xFFFFFFFFFFF8ull;
          const bool index = (d[1] >> 21) & 1, global = (d[1] >> 24) & 1;
          if (index) address = pphwsp + (address & 0xFFF);
          if (index || global) {
            store(address, d[4]);
            store(address + 4, d[5]);
          } else {
            ppgtt_writes.push_back({address, d[4] | uint64_t{d[5]} << 32});
          }
        }
      }
    }
    return Ran::Done;
  }

  void dispatch(uint32_t id, Context& ctx) {
    if (ctx.width > 1) {
      run_parallel(id, ctx);
    } else if (ctx.group) {
      for (auto& member : ctx.members) {
        member.second.guc_class = ctx.guc_class;
        run(id, member.second);
      }
    } else {
      run(id, ctx);
    }
  }

  void read_cgp(uint32_t id, Context& ctx) {
    const uint32_t version = load(ctx.cgp);
    if (((version >> 8) & 0xFF) != 1) errors.push_back("group page version");
    const uint64_t changed = load(ctx.cgp + 64) | uint64_t{load(ctx.cgp + 68)} << 32;
    for (uint32_t p = 0; p < 64; ++p) {
      if (!((changed >> p) & 1)) continue;
      const uint32_t low = load(ctx.cgp + 4 * (32 + 2 * p)), owner = load(ctx.cgp + 4 * (33 + 2 * p));
      if (owner != id) errors.push_back("group page entry names another primary");
      if (low & 1) {
        ctx.members[p].descriptor = low;
      } else {
        ctx.members.erase(p);
      }
    }
  }

  void run_parallel(uint32_t id, Context& ctx) {
    if (paused || ctx.hung) return;
    if (load(ctx.wq_desc + 12) != 1) {
      errors.push_back("work queue not active");
      return;
    }
    uint32_t head = load(ctx.wq_desc), tail = load(ctx.wq_desc + 4);
    auto item = [&](uint32_t k) { return load(ctx.wq_base + (head + 4 * k) % ctx.wq_size); };
    std::vector<uint32_t> tails(ctx.width, 0);
    bool any = false;
    while (head != tail) {
      const uint32_t dw0 = item(0), type = dw0 & 0xFF, length = (dw0 >> 16) & 0x7FF;
      if (type == 4) {
        head = (head + 4 * (length + 1)) % ctx.wq_size;
        continue;
      }
      if (type != 5 || length != ctx.width + 2 || item(1) != static_cast<uint32_t>(ctx.descriptor) || (item(2) & 0xFFFF) != id ||
          item(3) != 0) {
        errors.push_back("bad work item");
        return;
      }
      tails[0] = ((item(2) >> 18) & 0x7FF) * 8;
      for (uint32_t i = 1; i < ctx.width; ++i) tails[i] = item(3 + i) * 8;
      head = (head + 4 * (length + 1)) % ctx.wq_size;
      ++wq_items;
      any = true;
    }
    store(ctx.wq_desc, head);
    struct Part {
      uint32_t pphwsp;
      uint64_t image;
      Cursor cursor;
      uint32_t tail;
      bool done = false, hung = false;
    };
    std::vector<Part> parts;
    for (uint32_t i = 0; i < ctx.width; ++i) {
      const uint32_t pphwsp = static_cast<uint32_t>(ctx.lrcs[i]) & 0xFFFFF000u;
      const uint64_t image = pphwsp + 4096ull;
      if (any) store(image + 4 * 0x7, tails[i]);
      const uint32_t wa = load(image + 4 * 0x13) & ~0xFFFu;
      if (wa) {
        Cursor batch{wa, 0, 0};
        (void)execute(pphwsp, batch, 0, 1);
      }
      const uint32_t h = load(image + 4 * 0x5), t = load(image + 4 * 0x7);
      const uint32_t ring_bytes = (load(image + 4 * 0xB) & 0x1FF000u) + 4096;
      if ((t & 7) || t >= ring_bytes || h >= ring_bytes) {
        errors.push_back("bad parallel ring head or tail");
        return;
      }
      parts.push_back(Part{pphwsp, image, Cursor{load(image + 4 * 0x9), h, ring_bytes}, t});
    }
    current_class_ = ctx.guc_class;
    ++ctx.runs;
    for (bool moved = true; moved;) {
      moved = false;
      for (Part& part : parts) {
        if (part.done || part.hung) continue;
        const uint32_t before = part.cursor.at;
        const Ran ran = execute(part.pphwsp, part.cursor, part.tail, 0);
        part.done = ran == Ran::Done;
        part.hung = ran == Ran::Hung;
        moved = moved || part.done || part.cursor.at != before;
      }
    }
    bool hung = false, blocked = false;
    for (Part& part : parts) {
      hung = hung || part.hung;
      blocked = blocked || (!part.done && !part.hung);
      store(part.image + 4 * 0x5, part.cursor.at);
      store(part.pphwsp + kMarkerOffset, kSavedMarker | (id & 0xFFFF));
    }
    if (blocked && !hung) errors.push_back("parallel contexts wait for each other");
    ctx.hung = hung || blocked;
  }

  void run(uint32_t id, Context& ctx) {
    if (paused || ctx.hung) return;
    const uint32_t pphwsp = static_cast<uint32_t>(ctx.descriptor) & 0xFFFFF000u;
    const uint64_t image = pphwsp + 4096ull;
    current_class_ = ctx.guc_class;
    ++ctx.loads;
    // The workaround batch at every load (10.4).
    const uint32_t wa = load(image + 4 * 0x13) & ~0xFFFu;
    if (wa) {
      Cursor batch{wa, 0, 0};
      (void)execute(pphwsp, batch, 0, 1);
    }
    const uint32_t head = load(image + 4 * 0x5), tail = load(image + 4 * 0x7);
    const uint32_t start = load(image + 4 * 0x9), ctl = load(image + 4 * 0xB);
    const uint32_t ring_bytes = (ctl & 0x1FF000u) + 4096;
    if ((tail & 7) || tail >= ring_bytes || head >= ring_bytes) {
      errors.push_back("bad ring head or tail");
      return;
    }
    Cursor c{start, head, ring_bytes};
    ++ctx.runs;
    const bool finished = execute(pphwsp, c, tail, 0) == Ran::Done;
    ctx.hung = !finished;
    store(image + 4 * 0x5, c.at);   // switched out (or stuck there): the head is saved
    store(pphwsp + kMarkerOffset, kSavedMarker | (id & 0xFFFF));
  }

  uint32_t current_class_ = 0;
};

}  // namespace drivertest
