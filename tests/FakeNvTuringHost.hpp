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

// Host tests only: a device model of the host side of a TU104 or GA104 without GSP-RM, from docs/Hardware/Nvidia/TuringAndLater.md, for
// the tests of NvTuringHost (the bring-up of 7.2 and kernel channels end to end). It models:
//
//   - VRAM (sparse 4 KiB pages, 8 GiB as 5.5 reports it) behind the PRAMIN window of 4.3 (0x001700 BASE << 16 | 1 MiB at 0x700000);
//   - the MMU of 9.1/9.2: a version 2 walker (PDE3, PDE2, PDE1, the dual PDE0, big and small page tables, 2 MiB PTEs) over VRAM and
//     system memory (a DmaArena: the bus address is the host pointer, as identity-mapped RAM is on the machine);
//   - BAR2 (9.6): the window resolves through the instance block bound at 0xb80f48, so a write through BAR2 lands where the BAR2 page
//     tables in VRAM say; BAR1 binding at 0xb80f40 is recorded only;
//   - the FIFO registers of tests/FakeNvTuringFifo.hpp, the runlist submits of 10.6 (Turing 0x002b00 + 0x10 r, Ampere block + 0x080),
//     the fault buffer registers of 9.7 with the vector of buffer 0 at 129, and the vector tree of 14.1;
//   - a GPFIFO consumer (checklist M5): a write of a channel's token to the doorbell (0xbb0090) finds the channel in the last submitted
//     runlist that holds it (10.6 entries carry the instance block and USERD), reads GP_BASE and LIMIT2 from RAMFC (10.2), GPPut from USERD
//     (10.3), fetches every GPFIFO entry (10.4) and push buffer through the channel's page tables, decodes the method headers (10.5) into a
//     method log, executes the host semaphore release (SEM_ADDR_LO/HI, SEM_PAYLOAD_LO, SEM_EXECUTE RELEASE: 10.10), and writes GPGet back;
//     on the GSP-RM path the channel is found in what the test's RM model registered with rm_channel() instead of a runlist;
//   - the copy engine's pitch-linear LAUNCH_DMA on subchannel 4 (11.8): OFFSET_IN/OUT, PITCH_IN/OUT, LINE_LENGTH_IN, LINE_COUNT with
//     MULTI_LINE_ENABLE, and REMAP_ENABLE with CONST_A/CONST_B sources of 4-byte components (the VRAM clear) or a plain byte copy, both
//     through the channel's page tables.
//
// Assumptions of this model (the document leaves them open): a doorbell is consumed at once, as if the PBDMA ran instantly; a channel
// whose RAMFC signature (0x010) is not 0x0000face is not run and counted as a bad channel; BAR bind and TLB flush registers complete at
// once (their pending bits read 0); a fault is written to the buffer through BAR2 at PUT (the GET/PUT registers of 9.7).
#pragma once
#include <stdint.h>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTuringFifo.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace nvturingtest {

class FakeNvTuringHost {
 public:
  static constexpr uint32_t kFaultVector = 129;
  static constexpr uint32_t kFaultEntries = 64;
  static constexpr uint64_t kBar1Bytes = 256ull << 20;
  static constexpr uint64_t kBar2Bytes = 32ull << 20;

  struct Method {
    uint32_t channel, subchannel, method, value;
  };

  explicit FakeNvTuringHost(uint16_t chipset) : regs("bar0", 0x1000000), bar0(*this), bar2(*this) {
    const bool ampere = chipset >= 0x170;
    if (ampere) ga104_fifo(regs);
    else tu104_fifo(regs);
    // 1.2 identification, 7.1 GFW done, GspRm.md 7.2 WPR2 clear, 5.6 display fuses: what NvTuringInstance reads before the host.
    const uint32_t arch = chipset >> 4;
    regs.define(0x000000).reset_value(((arch & 0x1f) << 24) | (((arch >> 5) & 1) << 8) | ((chipset & 0xfu) << 20) | 0xa1).read_only();
    regs.define(0x000004).reset_value(0).read_only();
    regs.define(0x000a00).reset_value((uint32_t{chipset} << 20) | (0xa << 16) | (0x1 << 12)).read_only();
    regs.define(0x118128).reset_value(1);
    regs.define(0x118234).reset_value(0xff);
    regs.define(0x1fa824).reset_value(0);
    regs.define(0x1fa828).reset_value(0);
    regs.define(0x021c04).reset_value(0);
    regs.define(0x820c04).reset_value(0);
    regs.define(0x100ce0).reset_value((8u << 4) | 10u);   // 5.5: 8 GiB
    regs.define(0x1183a4).reset_value(8 * 1024);
    regs.define(0x1fa80c).reset_value(0);                 // VPR unlocked
    regs.define(0x001700).reset_value(0);                 // PRAMIN window
    regs.define(0xb830b0).self_clearing(0x80000000u).on_write([this](uint64_t) { ++tlb_invalidates; });   // 9.5: done at once
    regs.define(0xb80f50).reset_value(0);                 // 9.6: bind status, never pending
    // 9.7: buffer 0's registers; SET_DEFAULT loads 64 entries.
    regs.define(0xb83010).on_write([this](uint64_t v) {
      if (v & 0x40000000u) regs.poke(0xb83010, (v & 0x80000000u) | kFaultEntries);
    });
    regs.define(0x100ee0).reset_value(130);
    regs.define(0x100ee4).reset_value(uint32_t{kFaultVector} << 16);
    regs.define(0x100ee8).reset_value(131u << 16);
    // 10.6 runlist submits.
    for (uint32_t r = 0; r < 11; ++r) {
      const uint32_t base = 0x002b00 + 0x10 * r;
      regs.define(base + 8).on_write([this, base](uint64_t count) { submitted(base, base + 4, uint32_t(count)); });
    }
    for (uint32_t block : {0x002000u, 0x002400u}) {
      regs.define(block + 0x088).on_write([this, block](uint64_t count) { submitted(block + 0x080, block + 0x084, uint32_t(count)); });
    }
    // 14.1 vector tree.
    for (uint32_t leaf = 0; leaf < 8; ++leaf) {
      regs.define(0xb81000 + 4 * leaf).write_one_to_clear().on_write([this](uint64_t) { update_top(); });
      regs.define(0xb81200 + 4 * leaf).on_write([this, leaf](uint64_t value) {
        enables_[leaf].fetch_or(uint32_t(value));
        update_top();
      });
      regs.define(0xb81400 + 4 * leaf).on_write([this, leaf](uint64_t value) {
        enables_[leaf].fetch_and(~uint32_t(value));
        update_top();
      });
    }
    regs.define(0xb81600).reset_value(0);
  }

  // ---- VRAM and system memory ----
  uint32_t vram32(uint64_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    return vram_load(address);
  }
  void set_vram32(uint64_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    vram_store(address, value);
  }
  uint64_t vram_pages() const { return vram_.size(); }

  // The VER2 walk of 9.1/9.2 from a PDB word pair (instance block 0x200/0x204). False when an entry on the way is invalid.
  struct Physical {
    bool system = false;
    uint64_t address = 0;
  };
  bool translate(uint32_t pdb_lo, uint32_t pdb_hi, uint64_t va, Physical* out) {
    std::lock_guard<std::mutex> guard(mutex_);
    return walk(pdb_lo, pdb_hi, va, out);
  }
  // Through the bound BAR2 block.
  bool bar2_translate(uint64_t va, Physical* out) {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t lo = 0, hi = 0;
    if (!bar2_pdb(&lo, &hi)) return false;
    return walk(lo, hi, va, out);
  }

  // ---- Faults (9.7) ----
  // Writes a fault-buffer entry at PUT through BAR2 and raises the buffer's vector.
  bool inject_fault(uint64_t instance, uint8_t instance_aperture, uint32_t engine, uint32_t fault_type) {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint64_t base = (uint64_t(regs.peek(0xb83004)) << 32) | (regs.peek(0xb83000) & ~0xfffull);
    const uint32_t put = uint32_t(regs.peek(0xb8300c)) & 0xfffff;
    uint32_t lo = 0, hi = 0;
    Physical p;
    if (!bar2_pdb(&lo, &hi) || !walk(lo, hi, base + 32ull * put, &p)) return false;
    const uint32_t words[8] = {uint32_t(instance & 0xfffff000u) | (uint32_t(instance_aperture) << 8), uint32_t(instance >> 32), 0x1000, 0, 7, 0,
                               engine, 0x80000000u | fault_type};
    for (uint32_t i = 0; i < 8; ++i) store(p, 4 * i, words[i]);
    regs.poke(0xb8300c, (put + 1) % kFaultEntries);
    raise_locked(kFaultVector);
    return true;
  }
  // A GPU that fell off the bus: BAR0, PRAMIN included, answers all-ones.
  void set_dead(bool dead) {
    dead_ = dead;
    regs.set_dead(dead);
  }
  void raise(uint32_t vector) {
    std::lock_guard<std::mutex> guard(mutex_);
    raise_locked(vector);
  }

  // ---- The GPFIFO consumer's results ----
  std::vector<Method> methods() {
    std::lock_guard<std::mutex> guard(mutex_);
    return methods_;
  }
  uint32_t doorbells() const { return doorbells_.load(); }
  uint32_t bad_channels() const { return bad_channels_.load(); }
  uint32_t entries_run() const { return entries_run_.load(); }
  uint32_t ce_launches() const { return ce_launches_.load(); }
  uint32_t ce_faults() const { return ce_faults_.load(); }
  // A doorbell does nothing while held (a stuck engine).
  std::atomic<bool> hold{false};

  // ---- The GSP-RM path ----
  // Under GSP-RM the host never writes a runlist: RM writes the channel's RAMFC and page directory pointer and schedules it (GspRm.md
  // 10.6). The test's RM model does what RM would and then names the channel here; a doorbell for `chid` then runs it as above.
  void rm_channel(uint32_t chid, uint64_t instance, uint64_t userd) {
    std::lock_guard<std::mutex> guard(mutex_);
    rm_channels_[chid] = RmChannel{instance, userd};
  }
  void rm_channel_gone(uint32_t chid) {
    std::lock_guard<std::mutex> guard(mutex_);
    rm_channels_.erase(chid);
  }
  uint32_t last_token() const { return last_token_.load(); }

  // BAR0 as the driver sees it: PRAMIN and the doorbell, the rest of the register model.
  class Bar0 final : public hardware::driver::IRegisterSpace {
   public:
    explicit Bar0(FakeNvTuringHost& host) : host_(host) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      if (offset >= 0x700000 && offset < 0x800000 && bytes == 4) {
        std::lock_guard<std::mutex> guard(host_.mutex_);
        if (host_.dead_) return 0xffffffffu;
        return host_.vram_load(host_.pramin_base() + (offset - 0x700000));
      }
      return host_.regs.read(offset, bytes);
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      if (offset >= 0x700000 && offset < 0x800000 && bytes == 4) {
        std::lock_guard<std::mutex> guard(host_.mutex_);
        if (host_.dead_) return;
        host_.vram_store(host_.pramin_base() + (offset - 0x700000), uint32_t(value));
        ++host_.pramin_writes;
        return;
      }
      host_.regs.write(offset, bytes, value);
      if (offset == 0xbb0090) host_.doorbell(uint32_t(value));
    }
    uint64_t length() const override { return 0x1000000; }

   private:
    FakeNvTuringHost& host_;
  };
  class Bar2 final : public hardware::driver::IRegisterSpace {
   public:
    explicit Bar2(FakeNvTuringHost& host) : host_(host) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      std::lock_guard<std::mutex> guard(host_.mutex_);
      Physical p;
      uint32_t lo = 0, hi = 0;
      if (bytes != 4 || !host_.bar2_pdb(&lo, &hi) || !host_.walk(lo, hi, offset, &p)) {
        ++host_.bar2_faults;
        return 0xffffffffu;
      }
      return host_.load(p, 0);
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      std::lock_guard<std::mutex> guard(host_.mutex_);
      Physical p;
      uint32_t lo = 0, hi = 0;
      if (bytes != 4 || !host_.bar2_pdb(&lo, &hi) || !host_.walk(lo, hi, offset, &p)) {
        ++host_.bar2_faults;
        return;
      }
      host_.store(p, 0, uint32_t(value));
    }
    uint64_t length() const override { return kBar2Bytes; }

   private:
    FakeNvTuringHost& host_;
  };

  drivertest::RegisterModel regs;
  Bar0 bar0;
  Bar2 bar2;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  uint64_t pramin_writes = 0;
  uint64_t bar2_faults = 0;
  std::atomic<uint32_t> tlb_invalidates{0};

 private:
  using Page = std::vector<uint8_t>;

  uint64_t pramin_base() const { return (regs.peek(0x001700) & 0xffffffull) << 16; }

  uint32_t vram_load(uint64_t address) {
    auto found = vram_.find(address >> 12);
    if (found == vram_.end()) return 0;
    uint32_t v = 0;
    std::memcpy(&v, found->second.data() + (address & 0xfff), 4);
    return v;
  }
  void vram_store(uint64_t address, uint32_t value) {
    Page& page = vram_[address >> 12];
    if (page.empty()) page.assign(4096, 0);
    std::memcpy(page.data() + (address & 0xfff), &value, 4);
  }
  uint32_t load(const Physical& p, uint64_t offset) {
    if (!p.system) return vram_load(p.address + offset);
    uint32_t v = 0;
    std::memcpy(&v, hardware::driver::dma_pointer(p.address + offset), 4);
    return v;
  }
  void store(const Physical& p, uint64_t offset, uint32_t value) {
    if (!p.system) return vram_store(p.address + offset, value);
    std::memcpy(hardware::driver::dma_pointer(p.address + offset), &value, 4);
  }
  uint64_t load64(bool system, uint64_t address) {
    Physical p{system, address};
    return uint64_t(load(p, 0)) | (uint64_t(load(p, 4)) << 32);
  }

  bool bar2_pdb(uint32_t* lo, uint32_t* hi) {
    const uint32_t binding = uint32_t(regs.peek(0xb80f48));
    if ((binding & 0x80000000u) == 0) return false;
    const uint64_t block = uint64_t(binding & 0x0fffffffu) << 12;
    *lo = vram_load(block + 0x200);
    *hi = vram_load(block + 0x204);
    return true;
  }

  // 9.2: PDE aperture 1 VRAM, 2 and 3 system memory; PTE aperture 0 VRAM, 2 and 3 system memory.
  bool walk(uint32_t pdb_lo, uint32_t pdb_hi, uint64_t va, Physical* out) {
    if ((pdb_lo & 3) == 1 || (pdb_lo & (1u << 10)) == 0) return false;   // INVALID target, or not VER2
    bool system = (pdb_lo & 3) >= 2;
    uint64_t table = (uint64_t(pdb_hi) << 32) | (pdb_lo & 0xfffff000u);
    const uint32_t shifts[3] = {47, 38, 29};
    const uint32_t masks[3] = {3, 0x1ff, 0x1ff};
    for (uint32_t level = 0; level < 3; ++level) {
      const uint64_t e = load64(system, table + 8 * ((va >> shifts[level]) & masks[level]));
      const uint32_t ap = (e >> 1) & 3;
      if ((e & 1) != 0 || ap == 0) return false;
      system = ap >= 2;
      table = ((e >> 8) & ((1ull << 46) - 1)) << 12;
    }
    const uint64_t pde0 = table + 16 * ((va >> 21) & 0xff);
    const uint64_t low = load64(system, pde0), high = load64(system, pde0 + 8);
    uint64_t pte = 0, page = 0;
    if (low & 1) {
      pte = low;
      page = 2ull << 20;
    } else {
      if (((low >> 1) & 3) != 0) {
        const uint64_t big = ((low >> 4) & ((1ull << 50) - 1)) << 8;
        const uint64_t e = load64(((low >> 1) & 3) >= 2, big + 8 * ((va >> 16) & 0x1f));
        if (e & 1) pte = e, page = 64ull << 10;
      }
      if (page == 0 && ((high >> 1) & 3) != 0) {
        const uint64_t small = ((high >> 8) & ((1ull << 46) - 1)) << 12;
        const uint64_t e = load64(((high >> 1) & 3) >= 2, small + 8 * ((va >> 12) & 0x1ff));
        if (e & 1) pte = e, page = 4096;
      }
    }
    if (page == 0) return false;
    const uint32_t ap = (pte >> 1) & 3;
    if (ap == 1) return false;   // peer
    out->system = ap >= 2;
    const uint64_t frame = ((pte >> 8) & (out->system ? ((1ull << 46) - 1) : ((1ull << 25) - 1))) << 12;
    out->address = frame + (va & (page - 1));
    return true;
  }

  void submitted(uint32_t lo_reg, uint32_t hi_reg, uint32_t count) {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint32_t lo = uint32_t(regs.peek(lo_reg));
    Runlist r;
    r.address = (uint64_t(regs.peek(hi_reg) & 0xff) << 32) | (lo & 0xfffff000u);
    r.vram = (lo & 3) == 0;
    r.count = count;
    runlists_[lo_reg] = r;
  }

  void update_top() {
    uint32_t top = 0;
    for (uint32_t leaf = 0; leaf < 8; ++leaf) {
      if ((regs.peek(0xb81000 + 4 * leaf) & enables_[leaf].load()) != 0) top |= 1u << (leaf / 2);
    }
    regs.poke(0xb81600, top);
  }
  void raise_locked(uint32_t v) {
    const uint64_t leaf = 0xb81000 + 4 * (v / 32);
    regs.poke(leaf, regs.peek(leaf) | (1u << (v % 32)));
    update_top();
  }

  // 10.3, 10.4, 10.5, 10.10.
  void doorbell(uint32_t token) {
    ++doorbells_;
    last_token_ = token;
    if (hold.load()) return;
    std::lock_guard<std::mutex> guard(mutex_);
    const uint32_t chid = token & 0xfff;
    uint64_t instance = 0, userd = 0;
    bool found = false;
    if (auto rm = rm_channels_.find(chid); rm != rm_channels_.end()) {
      instance = rm->second.instance;
      userd = rm->second.userd;
      found = true;
    }
    for (const auto& [reg, r] : runlists_) {
      for (uint32_t i = 0; i < r.count && !found; ++i) {
        const uint64_t e = r.address + 16ull * i;
        Physical p{!r.vram, e};
        const uint32_t w0 = load(p, 0), w1 = load(p, 4), w2 = load(p, 8), w3 = load(p, 12);
        if ((w0 & 1) != 0 || (w2 & 0xfff) != chid) continue;
        instance = (uint64_t(w3) << 32) | (w2 & 0xfffff000u);
        userd = (uint64_t(w1) << 32) | (w0 & 0xffffff00u);
        found = true;
      }
    }
    if (!found) return;
    if (vram_load(instance + 0x010) != 0x0000faceu) {
      ++bad_channels_;
      return;
    }
    const uint32_t pdb_lo = vram_load(instance + 0x200), pdb_hi = vram_load(instance + 0x204);
    const uint32_t gp_lo = vram_load(instance + 0x048), gp_hi = vram_load(instance + 0x04c);
    const uint64_t gp_base = (uint64_t(gp_hi & 0xff) << 32) | (gp_lo & ~7u);
    const uint32_t entries = 1u << ((gp_hi >> 16) & 0x1f);
    uint32_t get = vram_load(userd + 0x88);
    const uint32_t put = vram_load(userd + 0x8c);
    uint64_t sem = 0;
    uint32_t payload = 0;
    while (get != put && get < entries) {
      Physical slot;
      if (!walk(pdb_lo, pdb_hi, gp_base + 8ull * get, &slot)) return;
      const uint32_t w0 = load(slot, 0), w1 = load(slot, 4);
      const uint64_t pb = (uint64_t(w1 & 0xff) << 32) | (w0 & ~3u);
      const uint32_t length = (w1 >> 10) & 0x1fffff;
      std::vector<uint32_t> words(length);
      for (uint32_t i = 0; i < length; ++i) {
        Physical w;
        if (!walk(pdb_lo, pdb_hi, pb + 4ull * i, &w)) return;
        words[i] = load(w, 0);
      }
      for (uint32_t i = 0; i < length;) {
        const uint32_t h = words[i++];
        const uint32_t op = h >> 29, subc = (h >> 13) & 7, method = (h & 0xfff) << 2, count = (h >> 16) & 0x1fff;
        auto deliver = [&](uint32_t m, uint32_t v) {
          methods_.push_back(Method{chid, subc, m, v});
          if (subc == 4) {
            ce_[chid][m] = v;
            if (m == 0x300) launch_dma(pdb_lo, pdb_hi, ce_[chid], v);
          }
          if (m == 0x05c) sem = (sem & ~0xffffffffull) | (v & ~3u);
          if (m == 0x060) sem = (sem & 0xffffffffull) | (uint64_t(v & 0xff) << 32);
          if (m == 0x064) payload = v;
          if (m == 0x06c && (v & 7) == 1) {   // RELEASE
            Physical target;
            if (walk(pdb_lo, pdb_hi, sem, &target)) store(target, 0, payload);
          }
        };
        if (op == 4) {
          deliver(method, count);
        } else if (op == 1 || op == 3 || op == 5) {
          for (uint32_t k = 0; k < count && i < length; ++k, ++i) {
            const uint32_t m = op == 1 ? method + 4 * k : op == 3 ? method : (k == 0 ? method : method + 4);
            deliver(m, words[i]);
          }
        } else {
          break;   // not used by this unit's writers
        }
      }
      get = (get + 1) % entries;
      ++entries_run_;
    }
    vram_store(userd + 0x88, get);
  }

  // 11.8: a pitch-linear copy or remapped constant fill (the methods of the Commands companion, copy classes 0x300-0x708).
  void launch_dma(uint32_t pdb_lo, uint32_t pdb_hi, std::map<uint32_t, uint32_t>& st, uint32_t launch) {
    if ((launch & 3) == 0) return;   // DATA_TRANSFER_TYPE NONE (a semaphore-only launch)
    ++ce_launches_;
    const uint64_t in = (uint64_t(st[0x400] & 0x1ffff) << 32) | st[0x404];
    const uint64_t out = (uint64_t(st[0x408] & 0x1ffff) << 32) | st[0x40c];
    const uint32_t pitch_in = st[0x410], pitch_out = st[0x414], length = st[0x418];
    const uint32_t lines = (launch & (1u << 9)) ? st[0x41c] : 1;
    const bool remap = (launch & (1u << 10)) != 0;
    const uint32_t comp = remap ? ((st[0x708] >> 16) & 3) + 1 : 1;
    const uint32_t dst_x = st[0x708] & 7;
    for (uint32_t l = 0; l < lines; ++l) {
      for (uint64_t c = 0; c < length; ++c) {
        Physical d;
        if (!walk(pdb_lo, pdb_hi, out + uint64_t(l) * pitch_out + c * comp, &d)) {
          ++ce_faults_;
          return;
        }
        if (remap) {
          if (comp != 4 || (dst_x != 4 && dst_x != 5)) return;   // only the constant fill of 4-byte components is modelled
          store(d, 0, dst_x == 4 ? st[0x700] : st[0x704]);
          continue;
        }
        Physical src;
        if (!walk(pdb_lo, pdb_hi, in + uint64_t(l) * pitch_in + c, &src)) {
          ++ce_faults_;
          return;
        }
        const uint32_t sw = load(Physical{src.system, src.address & ~3ull}, 0);
        const uint8_t byte = uint8_t(sw >> (8 * (src.address & 3)));
        const Physical da{d.system, d.address & ~3ull};
        uint32_t dw = load(da, 0);
        const uint32_t shift = 8 * (d.address & 3);
        dw = (dw & ~(0xffu << shift)) | (uint32_t(byte) << shift);
        store(da, 0, dw);
      }
    }
  }

  struct Runlist {
    uint64_t address = 0;
    bool vram = true;
    uint32_t count = 0;
  };
  struct RmChannel {
    uint64_t instance = 0, userd = 0;
  };
  std::map<uint32_t, RmChannel> rm_channels_;
  std::atomic<uint32_t> last_token_{0};

  std::mutex mutex_;
  std::atomic<bool> dead_{false};
  std::map<uint64_t, Page> vram_;
  std::map<uint32_t, Runlist> runlists_;
  std::vector<Method> methods_;
  std::atomic<uint32_t> enables_[8] = {};
  std::atomic<uint32_t> doorbells_{0}, bad_channels_{0}, entries_run_{0}, ce_launches_{0}, ce_faults_{0};
  std::map<uint32_t, std::map<uint32_t, uint32_t>> ce_;
};

}  // namespace nvturingtest
