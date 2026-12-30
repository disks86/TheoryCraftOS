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

// The host (PFIFO scheduler and PBDMA) of a Maxwell / Pascal board for FakeNvMaxwellBoard, written from docs/Hardware/Nvidia/MaxwellPascal.md
// sections 9.1, 9.2, 10.1-10.4, 14.3 and 14.4, NVE0Kepler.md 10.7-10.8 (the method stream and host methods) and the 1.3 class table, not
// from the unit's code:
//
//   - channel RAM 0x800000 + 8c (bit 31 bound, 29:28 target, 27:0 instance >> 12) and 0x800004 + 8c (bit 10 enable, bit 11 disable, 19:16
//     runlist), read back as the runlist and bit 0 = enabled;
//   - runlist submit (0x002270 target / address >> 12, 0x002274 runlist << 20 | count): the list is read from VRAM at once, 0x002284 + 8r
//     never pending; preempt 0x002634 completes at once (bit 20 clear); TSG headers (bit 13) and channel entries, Pascal channels outside
//     a TSG are violations;
//   - per scheduled, bound and enabled channel: RAMFC from the instance block (0xface signature, USERD 0x08/0x0c, GP_BASE 0x48/0x4c with
//     LIMIT2), the page directory at +0x200 (v1 on Maxwell with the big page of 9.1, v2 on Pascal), GP_PUT read from USERD, every entry
//     between GP_GET and GP_PUT fetched through the channel's page tables and executed, GP_GET written back after each entry;
//   - the GF100 method headers (increasing, non-increasing, immediate, increase-once; END_PB_SEGMENT ends an entry) and the host methods
//     SET_OBJECT (checked against the 1.3 classes of the runlist's engine), NOP, SEMAPHOREA-D (RELEASE 4 or 16 bytes with the time,
//     ACQ_GEQ wrapping), NON_STALL_INTERRUPT (0x002100 bit 31 and PMC_INTR bit 8); engine methods are logged with their subchannel's class;
//   - faults: a translation that fails, or `fault_channel`, raises an MMU fault on fault unit HOST0 (Maxwell 0x07, Pascal 0x06) with the
//     instance, address and info of 14.3 (reason PTE, hub client HOST) and halts the channel; `pbdma_error()` raises INTR_0 on PBDMA 0.
//     0x002100, 0x00259c, 0x0025a0 and the PBDMA INTR_0 are write-one-to-clear; PMC_INTR bit 8 follows 0x002100.
//
// The host runs when run() is called and, after start_clock(), every `period` microseconds of the board's virtual clock (the driver's
// delays move it), as a GPU would beside the CPU. Assumptions: system memory is the DmaArena (bus address = host address); VRAM is only
// what vram() registered (the USERD block seen through the lent BAR1 view); a semaphore acquire that fails stops the channel until the
// next run; engine methods have no effect besides the log, unless an engine model (`engine`, FakeNvMaxwellEngines.hpp) is installed.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellWalk.hpp"
#include "Hardware/Mmio.hpp"
#include "Hardware/RegisterMapper.hpp"

namespace nvmtest {

class FakeNvMaxwellHost {
 public:
  struct Method {
    uint32_t channel = 0, subchannel = 0, method = 0, data = 0, klass = 0;
  };

  explicit FakeNvMaxwellHost(FakeNvMaxwellBoard& board)
      : board_(board),
        bar0_(board.bar0),
        alive_(std::make_shared<bool>(true)),
        walker_(board.bar0, board.chipset >= 0x130,
                [this](bool vram, uint64_t address, uint64_t bytes) { return vram ? vram_at(address, bytes) : sysmem(address, bytes); },
                [this](const std::string& v) { violation(v); }) {
    pascal_ = board.chipset >= 0x130;
    for (uint32_t c = 0; c < kChannels; ++c) {
      bar0_.define(0x800004 + 8 * c).on_write([this, c](uint64_t v) { control(c, static_cast<uint32_t>(v)); });
    }
    bar0_.define(0x002274).on_write([this](uint64_t v) { submit_runlist(static_cast<uint32_t>(v)); });
    bar0_.define(0x002634).on_write([this](uint64_t v) { bar0_.poke(0x002634, v & ~uint64_t{1u << 20}); });
    bar0_.define(0x002100).write_one_to_clear(0xffffffffu).on_write([this](uint64_t) { update_pmc(); });
    bar0_.define(0x00259c).write_one_to_clear(0xffffffffu);
    bar0_.define(0x0025a0).write_one_to_clear(0xffffffffu);
    for (uint32_t p = 0; p < 3; ++p) bar0_.define(0x040108 + 0x2000 * p).write_one_to_clear(0xffffffffu);
  }
  ~FakeNvMaxwellHost() { *alive_ = false; }

  // VRAM [address, address + memory.size()) as the CPU's BAR1 view holds it.
  void vram(uint64_t address, ::ByteView memory) {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    for (Region& r : regions_)
      if (r.address == address) {
        r.memory = memory;   // the block seen through a new view (a restarted device)
        return;
      }
    regions_.push_back({address, memory});
  }
  void start_clock(uint64_t period_us = 50) {
    period_ = period_us;
    arm();
  }

  void run() {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    if (stall) return;
    for (uint32_t r = 0; r < 16; ++r)
      for (uint32_t c : runlists_[r]) run_channel(c, r);
  }

  // 14.4: INTR_0 `intr0` on PBDMA 0 for channel `channel`.
  void pbdma_error(uint32_t channel, uint32_t intr0) {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    bar0_.poke(0x04010c, 0xffffffffu);
    bar0_.poke(0x040108, bar0_.peek(0x040108) | intr0);
    bar0_.poke(0x040120, channel);
    bar0_.poke(0x0025a0, bar0_.peek(0x0025a0) | 1);
    raise(1u << 29);
    halted_[channel] = true;
  }

  bool enabled(uint32_t c) const { return c < kChannels && enabled_[c]; }
  uint32_t object(uint32_t channel, uint32_t subchannel) const {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    auto it = objects_.find(channel * 8 + subchannel);
    return it == objects_.end() ? 0 : it->second;
  }
  std::vector<uint32_t> runlist(uint32_t r) const {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    return runlists_[r & 15];
  }
  uint32_t runlist_submits(uint32_t r) const { return submits_[r & 15]; }
  std::vector<Method> methods() const {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    return methods_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    return violations_;
  }
  // An engine model, called with the host lock held for every engine method after it is logged, with the PDB word of the channel's
  // space; gpu_memory() reads and writes that space (at most one 4 KiB page per call, null where nothing is mapped).
  std::function<void(const Method&, uint64_t pdb)> engine;
  uint8_t* gpu_memory(uint64_t pdb, uint64_t va, uint64_t bytes, bool write) { return translate(pdb, va, bytes, write); }

  uint32_t entries_done = 0, releases = 0, non_stall = 0;
  bool stall = false;                  // the host does nothing (a hung engine)
  uint32_t fault_channel = 0;          // the next entry of this channel faults instead of running
  uint64_t timestamp_ns = 0;

 private:
  static constexpr uint32_t kChannels = 128;
  struct Region {
    uint64_t address;
    ::ByteView memory;
  };

  void arm() {
    std::weak_ptr<bool> alive = alive_;
    board_.time.at(period_, [this, alive] {
      auto a = alive.lock();
      if (!a || !*a) return;
      run();
      arm();
    });
  }
  void violation(const std::string& v) { violations_.push_back(v); }
  void raise(uint32_t pfifo_bits) {
    bar0_.poke(0x002100, bar0_.peek(0x002100) | pfifo_bits);
    update_pmc();
  }
  void update_pmc() {
    const uint64_t pmc = bar0_.peek(0x000100);
    bar0_.poke(0x000100, bar0_.peek(0x002100) != 0 ? pmc | 0x100 : pmc & ~uint64_t{0x100});
  }
  void control(uint32_t c, uint32_t v) {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    // Enabling a channel that was off (a channel id freed by a recovery and given to a new channel) clears what stopped it before.
    if ((v & (1u << 10)) && !enabled_[c]) halted_[c] = false;
    if (v & (1u << 10)) enabled_[c] = true;
    if (v & (1u << 11)) enabled_[c] = false;
    bar0_.poke(0x800004 + 8 * c, (v & 0x000f0000u) | (enabled_[c] ? 1u : 0u));
  }

  // ---- Memory ----
  uint8_t* sysmem(uint64_t address, uint64_t bytes) {
    if (!board_.arena.device_range_ok(address, bytes)) return nullptr;
    return reinterpret_cast<uint8_t*>(address);
  }
  uint8_t* vram_at(uint64_t address, uint64_t bytes) {
    for (const Region& r : regions_)
      if (address >= r.address && address - r.address <= r.memory.size() && r.memory.size() - (address - r.address) >= bytes)
        return r.memory.data() + (address - r.address);
    return nullptr;
  }
  uint8_t* memory(uint32_t aperture, uint64_t address, uint64_t bytes) {
    return aperture == 0 ? vram_at(address, bytes) : aperture >= 2 ? sysmem(address, bytes) : nullptr;
  }
  static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
  static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
  static void wr32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

  // 9.2: one 4 KiB translation (2 MiB PD0 pages on Pascal), FakeNvMaxwellWalk.hpp.
  uint8_t* translate(uint64_t pdb_word, uint64_t va, uint64_t bytes, bool write) { return walker_.translate(pdb_word, va, bytes, write); }

  // ---- Scheduling ----
  void submit_runlist(uint32_t v) {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    const uint32_t r = (v >> 20) & 0xf, count = v & 0xffff;
    const uint32_t base = static_cast<uint32_t>(bar0_.peek(0x002270));
    const uint32_t target = (base >> 28) & 3;
    const uint64_t address = uint64_t{base & 0x0fffffffu} << 12;
    std::vector<uint32_t> list;
    uint32_t tsg_left = 0;
    ++submits_[r];
    uint8_t* m = count ? memory(target == 0 ? 0 : target, address, uint64_t{count} * 8) : nullptr;
    if (count && !m) violation("runlist " + std::to_string(r) + " not in modelled memory");
    for (uint32_t i = 0; m && i < count; ++i) {
      const uint32_t w0 = rd32(m + 8 * i);
      if (w0 & (1u << 13)) {
        const uint32_t n = w0 >> 26;
        if (n == 0 || i + n >= count) violation("TSG header with a bad channel count");
        tsg_left = n;
        continue;
      }
      if (pascal_ && tsg_left == 0) violation("Pascal channel outside a TSG");
      tsg_left -= tsg_left != 0;
      list.push_back(w0 & 0xfff);
      const uint64_t inst = uint64_t{rd32(m + 8 * i + 4)} << 12;
      const uint32_t ram = static_cast<uint32_t>(bar0_.peek(0x800000 + 8 * (w0 & 0xfff)));
      if ((uint64_t{ram & 0x0fffffffu} << 12) != inst) violation("runlist entry's instance differs from channel RAM");
    }
    runlists_[r] = list;
    bar0_.poke(0x002284 + 8 * r, 0);
  }

  void fault(uint32_t c, uint64_t instance, uint64_t va, bool write) {
    const uint32_t unit = pascal_ ? 0x06 : 0x07;   // HOST0 (14.3)
    bar0_.poke(0x002800 + 0x10 * unit, instance >> 12);
    bar0_.poke(0x002804 + 0x10 * unit, static_cast<uint32_t>(va));
    bar0_.poke(0x002808 + 0x10 * unit, static_cast<uint32_t>(va >> 32));
    const uint32_t info = pascal_ ? (2u | (1u << 20) | (uint32_t{write} << 16) | (6u << 8)) : (2u | (1u << 6) | (uint32_t{write} << 7) | (6u << 8));
    bar0_.poke(0x00280c + 0x10 * unit, info);
    bar0_.poke(0x00259c, bar0_.peek(0x00259c) | (1u << unit));
    raise(1u << 28);
    halted_[c] = true;
  }

  bool class_allowed(uint32_t runlist, uint32_t klass) const {
    static const uint32_t gr[] = {0xb097, 0xb197, 0xc097, 0xc197, 0xb0c0, 0xb1c0, 0xc0c0, 0xc1c0, 0x902d, 0xa140};
    static const uint32_t ce[] = {0xa0b5, 0xb0b5, 0xc0b5, 0xc1b5};
    if (runlist == 0) {
      for (uint32_t k : gr) if (k == klass) return true;
      return false;
    }
    for (uint32_t k : ce) if (k == klass) return true;
    return false;
  }

  void run_channel(uint32_t c, uint32_t runlist) {
    if (c >= kChannels || halted_[c] || !enabled_[c]) return;
    const uint32_t ram = static_cast<uint32_t>(bar0_.peek(0x800000 + 8 * c));
    if ((ram & 0x80000000u) == 0) return;
    const uint64_t instance = uint64_t{ram & 0x0fffffffu} << 12;
    uint8_t* inst = memory((ram >> 28) & 3, instance, 0x1000);
    if (!inst) { violation("channel " + std::to_string(c) + ": instance block not in memory"); halted_[c] = true; return; }
    if (rd32(inst + 0x10) != 0xface) { violation("channel " + std::to_string(c) + ": RAMFC signature"); halted_[c] = true; return; }
    if ((rd32(inst + 0xe8) & 0xfff) != c) violation("channel " + std::to_string(c) + ": RAMFC CHID");
    const uint64_t userd_address = (uint64_t{rd32(inst + 0x0c)} << 32) | (rd32(inst + 0x08) & ~0x1ffu);
    uint8_t* userd = vram_at(userd_address, 0x200);
    if (!userd) { violation("channel " + std::to_string(c) + ": USERD not in VRAM"); halted_[c] = true; return; }
    const uint64_t gp_base = (uint64_t{rd32(inst + 0x4c) & 0xff} << 32) | (rd32(inst + 0x48) & ~7u);
    const uint32_t entries = 1u << ((rd32(inst + 0x4c) >> 16) & 0x1f);
    const uint64_t pdb = (uint64_t{rd32(inst + 0x204)} << 32) | rd32(inst + 0x200);
    uint32_t get = rd32(userd + 0x88);
    const uint32_t put = rd32(userd + 0x8c);
    if (put >= entries) { violation("GP_PUT past the ring"); halted_[c] = true; return; }
    while (get != put) {
      if (fault_channel == c) {
        fault_channel = 0;
        fault(c, instance, gp_base + 8ull * get, false);
        return;
      }
      uint8_t* e = translate(pdb, gp_base + 8ull * get, 8, false);
      if (!e) { fault(c, instance, gp_base + 8ull * get, false); return; }
      const uint32_t w0 = rd32(e), w1 = rd32(e + 4);
      const uint64_t address = (uint64_t{w1 & 0xff} << 32) | (w0 & ~3u);
      const uint32_t length = (w1 >> 10) & 0x1fffff;
      if (!execute(c, runlist, instance, pdb, address, length)) return;   // stopped (fault or an acquire that failed)
      get = (get + 1) & (entries - 1);
      wr32(userd + 0x88, get);
      ++entries_done;
    }
  }

  bool fetch(uint64_t pdb, uint64_t va, uint32_t* out) {
    uint8_t* p = translate(pdb, va, 4, false);
    if (!p) return false;
    *out = rd32(p);
    return true;
  }

  bool execute(uint32_t c, uint32_t runlist, uint64_t instance, uint64_t pdb, uint64_t address, uint32_t length) {
    uint32_t i = 0;
    while (i < length) {
      uint32_t h = 0;
      if (!fetch(pdb, address + 4ull * i, &h)) { fault(c, instance, address + 4ull * i, false); return false; }
      ++i;
      const uint32_t op = h >> 29, subc = (h >> 13) & 7, method = (h & 0x1fff) << 2, count = (h >> 16) & 0x1fff;
      if (h == 0) continue;
      if (op == 7) return true;   // END_PB_SEGMENT
      if (op == 0) continue;      // subdevice-mask forms
      if (op == 4) {
        if (!method_call(c, runlist, instance, pdb, subc, method, count)) return false;
        continue;
      }
      if (op != 1 && op != 3 && op != 5) { violation("reserved header opcode"); halted_[c] = true; return false; }
      for (uint32_t n = 0; n < count; ++n, ++i) {
        uint32_t data = 0;
        if (i >= length) {
          violation("channel " + std::to_string(c) + ": method data past the segment (header " + std::to_string(h) + " at word " +
                    std::to_string(i - n - 1) + " of " + std::to_string(length) + ")");
          halted_[c] = true;
          return false;
        }
        if (!fetch(pdb, address + 4ull * i, &data)) { fault(c, instance, address + 4ull * i, false); return false; }
        const uint32_t m = op == 1 ? method + 4 * n : op == 5 && n > 0 ? method + 4 : method;
        if (!method_call(c, runlist, instance, pdb, subc, m, data)) return false;
      }
    }
    return true;
  }

  bool method_call(uint32_t c, uint32_t runlist, uint64_t instance, uint64_t pdb, uint32_t subc, uint32_t method, uint32_t data) {
    uint32_t* sem = semaphore_[c];
    switch (method) {
      case 0x0000:
        if (!class_allowed(runlist, data & 0xffff)) violation("SET_OBJECT of class " + std::to_string(data) + " on runlist " + std::to_string(runlist));
        objects_[c * 8 + subc] = data & 0xffff;
        return true;
      case 0x0008: return true;   // NOP
      case 0x0010: sem[0] = data; return true;
      case 0x0014: sem[1] = data; return true;
      case 0x0018: sem[2] = data; return true;
      case 0x001c: {
        const uint64_t va = (uint64_t{sem[0] & 0xff} << 32) | (sem[1] & ~3u);
        const uint32_t operation = data & 0xf;
        const bool four = (data >> 24) & 1;
        if (operation == 2) {
          uint8_t* p = translate(pdb, va, four ? 4 : 16, true);
          if (!p) { fault(c, instance, va, true); return false; }
          wr32(p, sem[2]);
          if (!four) {
            wr32(p + 4, 0);
            const uint64_t t = timestamp_ns ? timestamp_ns : board_.time.now_us() * 1000;
            wr32(p + 8, static_cast<uint32_t>(t));
            wr32(p + 12, static_cast<uint32_t>(t >> 32));
          }
          ++releases;
          return true;
        }
        if (operation == 4 || operation == 1) {
          uint8_t* p = translate(pdb, va, 4, false);
          if (!p) { fault(c, instance, va, false); return false; }
          const uint32_t value = rd32(p);
          const bool ok = operation == 1 ? value == sem[2] : static_cast<int32_t>(value - sem[2]) >= 0;
          return ok;   // not satisfied: the channel waits (retried at the next run, from this entry)
        }
        violation("semaphore operation " + std::to_string(operation));
        return true;
      }
      case 0x0020:
        ++non_stall;
        raise(1u << 31);
        return true;
      default: break;
    }
    if (method < 0x100) return true;   // the other host methods (FB_FLUSH, MEM_OP, ...) have no effect here
    auto it = objects_.find(c * 8 + subc);
    if (it == objects_.end()) violation("engine method " + std::to_string(method) + " on subchannel " + std::to_string(subc) + " without an object");
    methods_.push_back({c, subc, method, data, it == objects_.end() ? 0 : it->second});
    if (engine) engine(methods_.back(), pdb);
    return true;
  }

  FakeNvMaxwellBoard& board_;
  drivertest::RegisterModel& bar0_;
  std::shared_ptr<bool> alive_;
  FakeNvMaxwellWalker walker_;
  uint64_t period_ = 50;
  bool pascal_ = false;
  mutable std::recursive_mutex mutex_;
  std::vector<Region> regions_;
  std::vector<uint32_t> runlists_[16];
  uint32_t submits_[16] = {};
  bool enabled_[kChannels] = {};
  bool halted_[kChannels] = {};
  uint32_t semaphore_[kChannels][3] = {};
  std::map<uint32_t, uint32_t> objects_;
  std::vector<Method> methods_;
  std::vector<std::string> violations_;
};

// BAR1 as the CPU sees it through the kernel's register mapper (DriverServices::registers), for the tests that bind the unit through
// DriverHost. Each map_registers() of a BAR1 range gets host memory of its own; the VRAM behind the range is found through BAR1's instance
// block (5.5: 0x001704 bit 31 valid, bits 27:0 address >> 12, in VRAM as PRAMIN wrote it, FakeNvMaxwellBoard::pramin_vram()), its PDB at
// +0x200 and the walk of 9.2, and when the range maps one contiguous run of VRAM the memory is given to the host model as that VRAM
// (FakeNvMaxwellHost::vram), so that USERD and the runlists the driver writes through BAR1 are what the host reads. Ranges outside BAR1
// are refused; a BAR1 range that maps nothing contiguous is still mapped (plain memory) and counted in `unbacked`.
class FakeNvMaxwellBar1Mapper final : public hardware::IRegisterMapper {
 public:
  FakeNvMaxwellBar1Mapper(FakeNvMaxwellBoard& board, FakeNvMaxwellHost& host) : board_(board), host_(host) {}

  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    if (length == 0 || physical < kBar1Physical || physical - kBar1Physical >= kBoardBar1Bytes ||
        length > kBoardBar1Bytes - (physical - kBar1Physical))
      return false;
    const uint64_t offset = physical - kBar1Physical;
    buffers_.push_back(std::make_unique<std::vector<uint64_t>>((length + 7) / 8, 0));
    uint8_t* p = reinterpret_cast<uint8_t*>(buffers_.back()->data());
    uint64_t vram = 0;
    if (contiguous(offset, length, &vram)) host_.vram(vram, ::ByteView(p, length));
    else ++unbacked;
    *region = hardware::MmioRegion(reinterpret_cast<uintptr_t>(p), length);
    ++maps;
    return true;
  }

  uint32_t maps = 0, unbacked = 0;

 private:
  bool contiguous(uint64_t offset, uint64_t length, uint64_t* vram) const {
    const uint32_t block = static_cast<uint32_t>(board_.bar0.peek(0x001704));
    if ((block & 0x80000000u) == 0) return false;
    std::map<uint64_t, std::vector<uint8_t>> pages = board_.pramin_vram();
    const auto inst = pages.find(uint64_t{block & 0x0fffffffu} << 12);
    if (inst == pages.end()) return false;
    uint64_t pdb = 0;
    memcpy(&pdb, inst->second.data() + 0x200, 8);
    const FakeNvMaxwellWalker walker(board_.bar0, board_.pascal(), [this, &pages](bool is_vram, uint64_t address, uint64_t bytes) -> uint8_t* {
      if (!is_vram) return board_.sysmem(address, bytes);
      const auto it = pages.find(address & ~uint64_t{0xfff});
      return it == pages.end() || (address & 0xfff) + bytes > 0x1000 ? nullptr : it->second.data() + (address & 0xfff);
    });
    FakeNvMaxwellWalker::Physical first;
    if (!walker.resolve(pdb, offset, &first) || !first.vram) return false;
    for (uint64_t at = 0x1000 - (offset & 0xfff); at < length; at += 0x1000) {
      FakeNvMaxwellWalker::Physical p;
      if (!walker.resolve(pdb, offset + at, &p) || !p.vram || p.address != first.address + at) return false;
    }
    *vram = first.address;
    return true;
  }

  FakeNvMaxwellBoard& board_;
  FakeNvMaxwellHost& host_;
  std::vector<std::unique_ptr<std::vector<uint64_t>>> buffers_;
};

}  // namespace nvmtest
